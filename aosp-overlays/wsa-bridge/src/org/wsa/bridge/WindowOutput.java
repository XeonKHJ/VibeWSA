package org.wsa.bridge;

import android.content.Context;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaFormat;
import android.os.Bundle;
import android.util.Log;
import android.view.Surface;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** Owns a virtual display and the replaceable H.264 encoder backing its surface. */
final class WindowOutput implements AutoCloseable {
    private static final String TAG = "WsaBridge";
    private static final String MIME_TYPE = MediaFormat.MIMETYPE_VIDEO_AVC;
    private static final byte[] ANNEX_B_START = {0, 0, 0, 1};
    private static final int CONFIG_FRAME_HEADER_SIZE = 16;

    static final class DisplaySpec {
        final int width;
        final int height;
        final int densityDpi;
        final int frameRate;
        final boolean lowLatency;

        DisplaySpec(
                int width,
                int height,
                int densityDpi,
                int frameRate,
                boolean lowLatency) {
            this.width = width;
            this.height = height;
            this.densityDpi = densityDpi;
            this.frameRate = frameRate;
            this.lowLatency = lowLatency;
        }

        boolean matchesGeometry(DisplaySpec other) {
            return width == other.width
                    && height == other.height
                    && densityDpi == other.densityDpi
                    && lowLatency == other.lowLatency;
        }
    }

    static final class GeometryState {
        final DisplaySpec spec;
        final int geometryVersion;
        final boolean streamReset;

        GeometryState(DisplaySpec spec, int geometryVersion, boolean streamReset) {
            this.spec = spec;
            this.geometryVersion = geometryVersion;
            this.streamReset = streamReset;
        }
    }

    private static final class EncoderGeneration {
        final DisplaySpec spec;
        final int geometryVersion;
        final MediaCodec codec;
        final Surface surface;
        volatile Thread thread;
        volatile boolean active = true;

        EncoderGeneration(
                DisplaySpec spec, int geometryVersion, MediaCodec codec, Surface surface) {
            this.spec = spec;
            this.geometryVersion = geometryVersion;
            this.codec = codec;
            this.surface = surface;
        }
    }

    private final int windowId;
    private final VirtualDisplay display;
    private final int displayId;
    private final Object stateLock = new Object();

    private EncoderGeneration generation;
    private boolean geometryUpdateInProgress;
    private volatile boolean released;
    private MediaStream stream;
    private byte[] codecConfig;
    private byte[] lastKeyFrame;
    private long lastKeyPresentationTimeUs;
    private int lastKeyFlags;
    private boolean streamNeedsConfig = true;
    private boolean streamAwaitingKey = true;
    private boolean streamReady;
    private int sequence;

    WindowOutput(Context context, int windowId, DisplaySpec spec) throws BridgeError {
        this.windowId = windowId;
        EncoderGeneration createdGeneration = null;
        VirtualDisplay createdDisplay = null;
        try {
            createdGeneration = createEncoder(spec, 1);
            int flags = DisplayManager.VIRTUAL_DISPLAY_FLAG_OWN_CONTENT_ONLY
                    | DisplayManager.VIRTUAL_DISPLAY_FLAG_TRUSTED
                    | DisplayManager.VIRTUAL_DISPLAY_FLAG_OWN_DISPLAY_GROUP
                    | DisplayManager.VIRTUAL_DISPLAY_FLAG_ALWAYS_UNLOCKED
                    | DisplayManager.VIRTUAL_DISPLAY_FLAG_SUPPORTS_TOUCH
                    | DisplayManager.VIRTUAL_DISPLAY_FLAG_TOUCH_FEEDBACK_DISABLED
                    | DisplayManager.VIRTUAL_DISPLAY_FLAG_OWN_FOCUS
                    | DisplayManager.VIRTUAL_DISPLAY_FLAG_STEAL_TOP_FOCUS_DISABLED;
            createdDisplay = context.getSystemService(DisplayManager.class).createVirtualDisplay(
                    "wsa-window-" + windowId,
                    spec.width,
                    spec.height,
                    spec.densityDpi,
                    createdGeneration.surface,
                    flags);
            if (createdDisplay == null || createdDisplay.getDisplay() == null) {
                throw new IOException("DisplayManager did not create a virtual display");
            }
            display = createdDisplay;
            displayId = createdDisplay.getDisplay().getDisplayId();
            generation = createdGeneration;
            startEncoder(generation);
        } catch (IOException | RuntimeException e) {
            String detail = codecErrorDetail(e);
            Log.e(TAG, "cannot configure H.264 encoder for " + spec.width + "x"
                    + spec.height + "@" + spec.frameRate, e);
            if (createdDisplay != null) {
                createdDisplay.release();
            }
            if (createdGeneration != null) {
                releaseEncoder(createdGeneration);
            }
            throw new BridgeError("LAUNCH_FAILED",
                    "cannot create virtual display or H.264 encoder: " + detail, false);
        }
    }

    int displayId() {
        return displayId;
    }

    int geometryVersion() {
        synchronized (stateLock) {
            return generation.geometryVersion;
        }
    }

    GeometryState updateGeometry(DisplaySpec requested) throws BridgeError {
        EncoderGeneration current;
        synchronized (stateLock) {
            if (released) {
                throw BridgeError.invalidWindow("window output has been released");
            }
            if (geometryUpdateInProgress) {
                throw BridgeError.invalidWindow("window geometry is already updating");
            }
            current = generation;
            if (current.spec.matchesGeometry(requested)) {
                return new GeometryState(current.spec, current.geometryVersion, false);
            }
            geometryUpdateInProgress = true;
        }

        EncoderGeneration next;
        try {
            next = createEncoder(
                    new DisplaySpec(
                            requested.width,
                            requested.height,
                            requested.densityDpi,
                            current.spec.frameRate,
                            requested.lowLatency),
                    current.geometryVersion + 1);
        } catch (IOException | RuntimeException e) {
            synchronized (stateLock) {
                geometryUpdateInProgress = false;
            }
            throw geometryError(requested, e);
        }

        MediaStream previousStream;
        boolean releaseCurrentAfterFailure = false;
        try {
            synchronized (stateLock) {
                if (released || generation != current) {
                    throw BridgeError.invalidWindow("window output changed while resizing");
                }
                try {
                    display.setSurface(null);
                    display.resize(next.spec.width, next.spec.height, next.spec.densityDpi);
                    display.setSurface(next.surface);
                } catch (RuntimeException e) {
                    boolean rolledBack = rollbackSurface(current);
                    geometryUpdateInProgress = false;
                    if (!rolledBack) {
                        released = true;
                        current.active = false;
                        releaseCurrentAfterFailure = true;
                    }
                    throw geometryError(
                            requested,
                            new IOException(
                                    e.getMessage()
                                            + (rolledBack
                                                    ? " (old geometry restored)"
                                                    : " (rollback failed)"),
                                    e));
                }
                previousStream = stream;
                current.active = false;
                generation = next;
                stream = null;
                resetStreamState();
                geometryUpdateInProgress = false;
            }
        } catch (BridgeError e) {
            synchronized (stateLock) {
                geometryUpdateInProgress = false;
            }
            releaseEncoder(next);
            if (releaseCurrentAfterFailure) {
                display.release();
                releaseEncoder(current);
            }
            throw e;
        }

        if (previousStream != null) {
            previousStream.close();
        }
        releaseEncoder(current);
        startEncoder(next);
        Log.i(TAG, "window " + windowId + " resized to " + next.spec.width + "x"
                + next.spec.height + "@" + next.spec.densityDpi
                + " displayId=" + displayId + " geometryVersion="
                + next.geometryVersion);
        return new GeometryState(next.spec, next.geometryVersion, true);
    }

    void attachStream(MediaStream next, int requestId, Integer expectedGeometryVersion)
            throws BridgeError, IOException, JSONException {
        synchronized (stateLock) {
            if (released || generation == null) {
                throw BridgeError.invalidWindow("window output is not active");
            }
            if (geometryUpdateInProgress) {
                throw BridgeError.badRequest("window geometry update is in progress");
            }
            if (expectedGeometryVersion != null
                    && expectedGeometryVersion != generation.geometryVersion) {
                throw BridgeError.badRequest(
                        "expectedGeometryVersion "
                                + expectedGeometryVersion
                                + " does not match current "
                                + generation.geometryVersion);
            }

            MediaStream previous = stream;
            try {
                next.connection.writeResponse(
                        Protocol.STREAM_HELLO,
                        requestId,
                        streamMetadataLocked().toString().getBytes(
                                java.nio.charset.StandardCharsets.UTF_8));
                if (codecConfig != null) {
                    next.writeFrame(++sequence, videoPayload(
                            lastKeyPresentationTimeUs,
                            MediaCodec.BUFFER_FLAG_CODEC_CONFIG,
                            generation.geometryVersion,
                            codecConfig));
                }
                if (codecConfig != null && lastKeyFrame != null) {
                    next.writeFrame(++sequence, videoPayload(
                            lastKeyPresentationTimeUs,
                            lastKeyFlags,
                            generation.geometryVersion,
                            lastKeyFrame));
                }
                stream = next;
                streamReady = true;
                streamNeedsConfig = codecConfig == null;
                streamAwaitingKey = lastKeyFrame == null;
                requestSyncFrame(generation);
            } catch (IOException | RuntimeException e) {
                next.close();
                throw e instanceof IOException
                        ? (IOException) e
                        : new IOException("cannot initialize video stream", e);
            }
            if (previous != null && previous != next) {
                previous.close();
            }
        }
        Log.i(TAG, "video stream attached for display " + displayId
                + " geometryVersion=" + geometryVersion());
    }

    private JSONObject streamMetadataLocked() throws JSONException {
        DisplaySpec spec = generation.spec;
        return new JSONObject()
                .put("codec", MIME_TYPE)
                .put("width", spec.width)
                .put("height", spec.height)
                .put("densityDpi", spec.densityDpi)
                .put("fps", spec.frameRate)
                .put("displayId", displayId)
                .put("annexB", true)
                .put("geometryVersion", generation.geometryVersion)
                .put("guestMonotonicUs", System.nanoTime() / 1000);
    }

    private EncoderGeneration createEncoder(DisplaySpec spec, int geometryVersion)
            throws IOException {
        MediaCodec codec = null;
        Surface surface = null;
        try {
            MediaFormat format = MediaFormat.createVideoFormat(MIME_TYPE, spec.width, spec.height);
            int bitRate = Math.max(500_000,
                    Math.min(4_000_000, spec.width * spec.height * spec.frameRate / 30));
            format.setInteger(MediaFormat.KEY_COLOR_FORMAT,
                    MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
            format.setInteger(MediaFormat.KEY_BIT_RATE, bitRate);
            format.setInteger(MediaFormat.KEY_FRAME_RATE, spec.frameRate);
            format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 5);
            if (spec.lowLatency) {
                format.setInteger(MediaFormat.KEY_LATENCY, 0);
                format.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
            }
            codec = MediaCodec.createEncoderByType(MIME_TYPE);
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            surface = codec.createInputSurface();
            codec.start();
            return new EncoderGeneration(spec, geometryVersion, codec, surface);
        } catch (IOException | RuntimeException e) {
            if (surface != null) {
                surface.release();
            }
            if (codec != null) {
                try {
                    codec.stop();
                } catch (RuntimeException ignored) {
                    // Codec may not have started.
                }
                codec.release();
            }
            throw e;
        }
    }

    private void startEncoder(EncoderGeneration encoder) {
        Thread thread = new Thread(
                () -> encodeLoop(encoder), "wsa-video-" + windowId + "-" + encoder.geometryVersion);
        encoder.thread = thread;
        thread.start();
    }

    private void encodeLoop(EncoderGeneration encoder) {
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        while (encoder.active && !released && !Thread.currentThread().isInterrupted()) {
            int index;
            try {
                index = encoder.codec.dequeueOutputBuffer(info, 100_000);
            } catch (RuntimeException e) {
                if (encoder.active && !released) {
                    Log.e(TAG, "encoder dequeue failed for display " + displayId
                            + " geometryVersion=" + encoder.geometryVersion, e);
                }
                break;
            }
            if (index >= 0) {
                try {
                    ByteBuffer output = encoder.codec.getOutputBuffer(index);
                    if (output == null) {
                        continue;
                    }
                    output.position(info.offset);
                    output.limit(info.offset + info.size);
                    byte[] bytes = new byte[info.size];
                    output.get(bytes);
                    byte[] annexB = toAnnexB(bytes);
                    if ((info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                        synchronized (stateLock) {
                            if (encoder == generation) {
                                codecConfig = annexB;
                                streamNeedsConfig = true;
                                streamAwaitingKey = true;
                            }
                        }
                        sendAttached(encoder, info, annexB, true);
                    } else {
                        sendAttached(encoder, info, annexB, false);
                    }
                } catch (IOException e) {
                    Log.w(TAG, "video stream write failed: " + e.getMessage());
                } catch (RuntimeException e) {
                    Log.w(TAG, "video encoder output failed: " + e.getMessage());
                } finally {
                    try {
                        encoder.codec.releaseOutputBuffer(index, false);
                    } catch (RuntimeException ignored) {
                        // The codec can be released concurrently during resize or close.
                    }
                }
            } else if (index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                cacheFormatConfig(encoder);
            } else if (index == MediaCodec.INFO_OUTPUT_BUFFERS_CHANGED) {
                Log.i(TAG, "video encoder output buffers changed for display " + displayId
                        + " geometryVersion=" + encoder.geometryVersion);
            }
        }
    }

    private void cacheFormatConfig(EncoderGeneration encoder) {
        try {
            MediaFormat format = encoder.codec.getOutputFormat();
            ByteBuffer first = format.getByteBuffer("csd-0");
            ByteBuffer second = format.getByteBuffer("csd-1");
            byte[] combined = concatAnnexB(first, second);
            if (combined != null) {
                synchronized (stateLock) {
                    if (encoder == generation) {
                        codecConfig = combined;
                        streamNeedsConfig = true;
                    }
                }
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "cannot cache H.264 output format for geometry "
                    + encoder.geometryVersion, e);
        }
    }

    private void sendAttached(
            EncoderGeneration encoder,
            MediaCodec.BufferInfo info,
            byte[] bytes,
            boolean config)
            throws IOException {
        MediaStream current;
        byte[] configBytes;
        boolean sendConfig;
        synchronized (stateLock) {
            if (encoder != generation || !encoder.active) {
                return;
            }
            if (!config && (info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0) {
                lastKeyFrame = bytes;
                lastKeyPresentationTimeUs = info.presentationTimeUs;
                lastKeyFlags = info.flags;
            }
            current = stream;
            if (current == null || current.isClosed() || !streamReady
                    || bytes.length > Protocol.MAX_VIDEO_FRAME) {
                return;
            }
            configBytes = codecConfig;
            if (!config && configBytes == null) {
                return;
            }
            if (!config && streamAwaitingKey
                    && (info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) == 0) {
                return;
            }
            sendConfig = streamNeedsConfig && !config && configBytes != null;
            if (config) {
                streamNeedsConfig = false;
            }
        }
        try {
            if (sendConfig) {
                current.writeFrame(++sequence, videoPayload(
                        info.presentationTimeUs,
                        MediaCodec.BUFFER_FLAG_CODEC_CONFIG,
                        encoder.geometryVersion,
                        configBytes));
                synchronized (stateLock) {
                    if (current == stream && encoder == generation) {
                        streamNeedsConfig = false;
                    }
                }
            }
            current.writeFrame(++sequence, videoPayload(
                    info.presentationTimeUs,
                    info.flags,
                    encoder.geometryVersion,
                    bytes));
            synchronized (stateLock) {
                if (current == stream
                        && encoder == generation
                        && (info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0) {
                    streamAwaitingKey = false;
                }
            }
        } catch (IOException e) {
            detachFailedStream(current);
            throw e;
        }
    }

    private byte[] videoPayload(
            long presentationTimeUs, int codecFlags, int geometryVersion, byte[] bytes) {
        ByteBuffer payload = ByteBuffer.allocate(CONFIG_FRAME_HEADER_SIZE + bytes.length)
                .order(ByteOrder.LITTLE_ENDIAN);
        payload.putLong(presentationTimeUs);
        payload.putInt(codecFlags);
        payload.putInt(geometryVersion);
        payload.put(bytes);
        return payload.array();
    }

    private void detachFailedStream(MediaStream failed) {
        synchronized (stateLock) {
            if (stream != failed) {
                return;
            }
            stream = null;
            resetStreamState();
        }
        failed.close();
    }

    private boolean rollbackSurface(EncoderGeneration current) {
        try {
            display.resize(
                    current.spec.width, current.spec.height, current.spec.densityDpi);
            display.setSurface(current.surface);
            return true;
        } catch (RuntimeException e) {
            Log.e(TAG, "cannot restore virtual display after resize failure", e);
            return false;
        }
    }

    private void requestSyncFrame(EncoderGeneration encoder) {
        Bundle parameters = new Bundle();
        parameters.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
        try {
            encoder.codec.setParameters(parameters);
        } catch (RuntimeException e) {
            Log.w(TAG, "cannot request H.264 sync frame for display " + displayId
                    + " geometryVersion=" + encoder.geometryVersion, e);
        }
    }

    private void resetStreamState() {
        codecConfig = null;
        lastKeyFrame = null;
        lastKeyPresentationTimeUs = 0;
        lastKeyFlags = 0;
        streamNeedsConfig = true;
        streamAwaitingKey = true;
        streamReady = false;
    }

    private BridgeError geometryError(DisplaySpec spec, Exception cause) {
        return new BridgeError(
                "INTERNAL",
                "cannot apply geometry "
                        + spec.width + "x" + spec.height + "@" + spec.densityDpi
                        + ": " + codecErrorDetail(cause),
                false);
    }

    private static String codecErrorDetail(Exception exception) {
        String detail = exception.getClass().getSimpleName() + ": " + exception.getMessage();
        if (exception instanceof MediaCodec.CodecException) {
            MediaCodec.CodecException codecException =
                    (MediaCodec.CodecException) exception;
            detail += " errorCode=" + codecException.getErrorCode()
                    + " transient=" + codecException.isTransient()
                    + " recoverable=" + codecException.isRecoverable()
                    + " diagnostic=" + codecException.getDiagnosticInfo();
        }
        return detail;
    }

    private static byte[] concatAnnexB(ByteBuffer first, ByteBuffer second) {
        if (first == null) {
            return null;
        }
        try {
            ByteArrayOutputStream output = new ByteArrayOutputStream();
            appendAnnexB(output, first);
            if (second != null) {
                appendAnnexB(output, second);
            }
            return output.toByteArray();
        } catch (IOException e) {
            throw new IllegalStateException(e);
        }
    }

    private static void appendAnnexB(ByteArrayOutputStream output, ByteBuffer buffer)
            throws IOException {
        ByteBuffer duplicate = buffer.duplicate();
        byte[] bytes = new byte[duplicate.remaining()];
        duplicate.get(bytes);
        output.write(toAnnexB(bytes));
    }

    private static byte[] toAnnexB(byte[] input) {
        if (input.length >= 3 && input[0] == 0 && input[1] == 0
                && (input[2] == 1 || (input.length >= 4 && input[2] == 0 && input[3] == 1))) {
            return input;
        }
        ByteArrayOutputStream output = new ByteArrayOutputStream();
        int offset = 0;
        while (offset + 4 <= input.length) {
            int length = ((input[offset] & 0xff) << 24)
                    | ((input[offset + 1] & 0xff) << 16)
                    | ((input[offset + 2] & 0xff) << 8)
                    | (input[offset + 3] & 0xff);
            offset += 4;
            if (length <= 0 || length > input.length - offset) {
                Log.w(TAG, "invalid AVC length-prefixed buffer of " + input.length + " bytes");
                return input;
            }
            output.write(ANNEX_B_START, 0, ANNEX_B_START.length);
            output.write(input, offset, length);
            offset += length;
        }
        return offset == input.length ? output.toByteArray() : input;
    }

    private static void releaseEncoder(EncoderGeneration encoder) {
        encoder.active = false;
        Thread thread = encoder.thread;
        if (thread != null) {
            thread.interrupt();
            try {
                thread.join(1000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        try {
            encoder.codec.stop();
        } catch (RuntimeException ignored) {
            // A failed encoder must still release its resources.
        }
        encoder.codec.release();
        encoder.surface.release();
    }

    @Override
    public void close() {
        EncoderGeneration current;
        MediaStream currentStream;
        synchronized (stateLock) {
            if (released) {
                return;
            }
            released = true;
            current = generation;
            current.active = false;
            currentStream = stream;
            stream = null;
            resetStreamState();
        }
        if (currentStream != null) {
            currentStream.close();
        }
        display.release();
        releaseEncoder(current);
    }
}
