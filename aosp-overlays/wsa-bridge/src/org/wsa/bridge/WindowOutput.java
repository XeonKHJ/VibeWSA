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

/**
 * Owns a private virtual display, its H.264 encoder and the optional host video connection.
 */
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

        DisplaySpec(int width, int height, int densityDpi, int frameRate) {
            this.width = width;
            this.height = height;
            this.densityDpi = densityDpi;
            this.frameRate = frameRate;
        }
    }

    private final DisplaySpec spec;
    private final MediaCodec codec;
    private final Surface encoderSurface;
    private final VirtualDisplay display;
    private final Thread encoderThread;
    private final Object streamLock = new Object();

    private volatile boolean released;
    private volatile MediaStream stream;
    private byte[] codecConfig;
    private byte[] lastKeyFrame;
    private long lastKeyPresentationTimeUs;
    private int lastKeyFlags;
    private boolean streamNeedsConfig = true;
    private boolean streamAwaitingKey = true;
    private boolean streamReady;
    private int sequence;

    WindowOutput(Context context, int windowId, DisplaySpec spec) throws BridgeError {
        this.spec = spec;
        MediaCodec createdCodec = null;
        Surface createdSurface = null;
        VirtualDisplay createdDisplay = null;
        try {
            MediaFormat format = MediaFormat.createVideoFormat(MIME_TYPE, spec.width, spec.height);
            int bitRate = Math.max(500_000,
                    Math.min(4_000_000, spec.width * spec.height * spec.frameRate / 30));
            format.setInteger(MediaFormat.KEY_COLOR_FORMAT,
                    MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
            format.setInteger(MediaFormat.KEY_BIT_RATE, bitRate);
            format.setInteger(MediaFormat.KEY_FRAME_RATE, spec.frameRate);
            format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 5);

            createdCodec = MediaCodec.createEncoderByType(MIME_TYPE);
            createdCodec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            createdSurface = createdCodec.createInputSurface();
            createdCodec.start();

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
                    createdSurface,
                    flags);
            if (createdDisplay == null || createdDisplay.getDisplay() == null) {
                throw new IOException("DisplayManager did not create a virtual display");
            }
            codec = createdCodec;
            encoderSurface = createdSurface;
            display = createdDisplay;
            encoderThread = new Thread(this::encodeLoop, "wsa-video-" + windowId);
            encoderThread.start();
        } catch (IOException | RuntimeException e) {
            String detail = e.getClass().getSimpleName() + ": " + e.getMessage();
            if (e instanceof MediaCodec.CodecException) {
                MediaCodec.CodecException codecException = (MediaCodec.CodecException) e;
                detail += " errorCode=" + codecException.getErrorCode()
                        + " transient=" + codecException.isTransient()
                        + " recoverable=" + codecException.isRecoverable()
                        + " diagnostic=" + codecException.getDiagnosticInfo();
            }
            Log.e(TAG, "cannot configure H.264 encoder for " + spec.width + "x"
                    + spec.height + "@" + spec.frameRate, e);
            if (createdDisplay != null) {
                createdDisplay.release();
            }
            if (createdSurface != null) {
                createdSurface.release();
            }
            if (createdCodec != null) {
                try {
                    createdCodec.stop();
                } catch (RuntimeException ignored) {
                    // Codec may not have started.
                }
                createdCodec.release();
            }
            throw new BridgeError("LAUNCH_FAILED",
                    "cannot create virtual display or H.264 encoder: " + detail, false);
        }
    }

    int displayId() {
        return display.getDisplay().getDisplayId();
    }

    JSONObject streamMetadata() throws JSONException {
        return new JSONObject()
                .put("codec", MIME_TYPE)
                .put("width", spec.width)
                .put("height", spec.height)
                .put("densityDpi", spec.densityDpi)
                .put("fps", spec.frameRate)
                .put("displayId", displayId())
                .put("annexB", true)
                .put("geometryVersion", 1)
                .put("guestMonotonicUs", System.nanoTime() / 1000);
    }

    void attachStream(MediaStream next) {
        MediaStream previous = null;
        boolean reject;
        synchronized (streamLock) {
            reject = released;
            if (!reject) {
                previous = stream;
                stream = next;
                streamNeedsConfig = true;
                streamAwaitingKey = true;
                streamReady = false;
            }
        }
        if (reject) {
            next.close();
            return;
        }
        if (previous != null && previous != next) {
            previous.close();
        }
        byte[] config;
        byte[] keyFrame;
        long keyTime;
        int keyFlags;
        synchronized (streamLock) {
            config = codecConfig;
            keyFrame = lastKeyFrame;
            keyTime = lastKeyPresentationTimeUs;
            keyFlags = lastKeyFlags;
        }
        try {
            if (config != null) {
                next.writeFrame(++sequence, videoPayload(
                        keyTime, MediaCodec.BUFFER_FLAG_CODEC_CONFIG, config));
            }
            if (config != null && keyFrame != null) {
                next.writeFrame(++sequence, videoPayload(keyTime, keyFlags, keyFrame));
            }
        } catch (IOException e) {
            Log.w(TAG, "cannot send cached video prefix for display " + displayId(), e);
            detachFailedStream(next);
            return;
        }
        synchronized (streamLock) {
            if (released || stream != next) {
                return;
            }
            streamReady = true;
            streamNeedsConfig = config == null;
            streamAwaitingKey = keyFrame == null;
            Bundle parameters = new Bundle();
            parameters.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
            try {
                codec.setParameters(parameters);
            } catch (RuntimeException e) {
                Log.w(TAG, "cannot request H.264 sync frame for display " + displayId(), e);
            }
        }
        Log.i(TAG, "video stream attached for display " + displayId());
    }

    private void encodeLoop() {
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        while (!released && !Thread.currentThread().isInterrupted()) {
            int index;
            try {
                index = codec.dequeueOutputBuffer(info, 100_000);
            } catch (RuntimeException e) {
                if (!released) {
                    Log.e(TAG, "encoder dequeue failed for display " + displayId(), e);
                }
                break;
            }
            if (index >= 0) {
                try {
                    ByteBuffer output = codec.getOutputBuffer(index);
                    if (output == null) {
                        continue;
                    }
                    output.position(info.offset);
                    output.limit(info.offset + info.size);
                    byte[] bytes = new byte[info.size];
                    output.get(bytes);
                    byte[] annexB = toAnnexB(bytes);
                    if ((info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                        synchronized (streamLock) {
                            codecConfig = annexB;
                            streamNeedsConfig = true;
                            streamAwaitingKey = true;
                        }
                        sendAttached(info, annexB, true);
                    } else {
                        sendAttached(info, annexB, false);
                    }
                } catch (IOException e) {
                    Log.w(TAG, "video stream write failed: " + e.getMessage());
                } catch (RuntimeException e) {
                    Log.w(TAG, "video encoder output failed: " + e.getMessage());
                } finally {
                    try {
                        codec.releaseOutputBuffer(index, false);
                    } catch (RuntimeException ignored) {
                        // The codec can be released concurrently during close.
                    }
                }
            } else if (index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                cacheFormatConfig();
            } else if (index == MediaCodec.INFO_OUTPUT_BUFFERS_CHANGED) {
                Log.i(TAG, "video encoder output buffers changed for display " + displayId());
            }
        }
    }

    private void cacheFormatConfig() {
        try {
            MediaFormat format = codec.getOutputFormat();
            ByteBuffer first = format.getByteBuffer("csd-0");
            ByteBuffer second = format.getByteBuffer("csd-1");
            byte[] combined = concatAnnexB(first, second);
            if (combined != null) {
                synchronized (streamLock) {
                    codecConfig = combined;
                    streamNeedsConfig = true;
                }
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "cannot cache H.264 output format", e);
        }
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

    private void sendAttached(MediaCodec.BufferInfo info, byte[] bytes, boolean config)
            throws IOException {
        MediaStream current;
        byte[] configBytes;
        boolean sendConfig;
        synchronized (streamLock) {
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
                        info.presentationTimeUs, MediaCodec.BUFFER_FLAG_CODEC_CONFIG, configBytes));
                synchronized (streamLock) {
                    if (current == stream) {
                        streamNeedsConfig = false;
                    }
                }
            }
            current.writeFrame(++sequence, videoPayload(
                    info.presentationTimeUs, info.flags, bytes));
            synchronized (streamLock) {
                if (current == stream && (info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0) {
                    streamAwaitingKey = false;
                }
            }
        } catch (IOException e) {
            detachFailedStream(current);
            throw e;
        }
    }

    private byte[] videoPayload(long presentationTimeUs, int codecFlags, byte[] bytes) {
        ByteBuffer payload = ByteBuffer.allocate(CONFIG_FRAME_HEADER_SIZE + bytes.length)
                .order(ByteOrder.LITTLE_ENDIAN);
        payload.putLong(presentationTimeUs);
        payload.putInt(codecFlags);
        payload.putInt(1);
        payload.put(bytes);
        return payload.array();
    }

    private void detachFailedStream(MediaStream failed) {
        synchronized (streamLock) {
            if (stream != failed) {
                return;
            }
            stream = null;
            streamReady = false;
            streamNeedsConfig = true;
            streamAwaitingKey = true;
        }
        failed.close();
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

    @Override
    public void close() {
        MediaStream current;
        synchronized (streamLock) {
            if (released) {
                return;
            }
            released = true;
            current = stream;
            stream = null;
            streamReady = false;
        }
        if (current != null) {
            current.close();
        }
        display.release();
        encoderThread.interrupt();
        encoderSurface.release();
        try {
            encoderThread.join(1000);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        try {
            codec.stop();
        } catch (RuntimeException ignored) {
            // A failed encoder must still release its resources.
        }
        codec.release();
    }
}
