package org.wsa.probe.mediainput;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ImageFormat;
import android.graphics.Paint;
import android.graphics.SurfaceTexture;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.media.Image;
import android.media.ImageReader;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.TextureView;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.BufferedReader;
import java.io.DataInputStream;
import java.io.FileReader;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.Proxy;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

public class MainActivity extends Activity {
    private static final String TAG = "WsaMediaInputProbe";
    private static final int REQ_CAMERA = 2001;

    private TextView headerView;
    private TextView statusView;
    private FrameLayout stageContainer;
    private SurfaceView videoSurfaceView;
    private TextureView cameraTextureView;
    private GamepadHudView gamepadHudView;

    private volatile String mode = "video";
    private volatile String reportUrl = "";
    private volatile String videoUrl = "";
    private volatile String videoMime = "video/avc";
    private volatile int videoWidth = 1920;
    private volatile int videoHeight = 1080;
    private volatile int videoTargetFps = 60;
    private volatile String windowTag = "WIN1";

    private final AtomicBoolean surfaceReady = new AtomicBoolean(false);
    private final AtomicBoolean videoBenchStarted = new AtomicBoolean(false);
    private volatile Surface activeVideoSurface;

    // Camera2 state
    private HandlerThread cameraThread;
    private Handler cameraHandler;
    private CameraDevice cameraDevice;
    private CameraCaptureSession captureSession;
    private ImageReader yuvReader;
    private ImageReader jpegReader;
    private final AtomicInteger yuvFrameCount = new AtomicInteger(0);
    private final AtomicInteger jpegCount = new AtomicInteger(0);
    private final AtomicBoolean jpegTriggered = new AtomicBoolean(false);
    private final AtomicBoolean cameraReported = new AtomicBoolean(false);
    private volatile double lastAvgLuma = 0.0;
    private volatile double lastChromaSpread = 0.0;
    private volatile double maxMotionDelta = 0.0;
    private volatile int lastJpegBytes = 0;
    private volatile int lastJpegWidth = 0;
    private volatile int lastJpegHeight = 0;
    private volatile boolean lastJpegValid = false;
    private byte[] prevYRow = null;
    private volatile int camLensFacing = -1;
    private volatile int camHwLevel = -1;
    private volatile String openedCameraId = "";

    // Gamepad state
    private final Object gpLock = new Object();
    private int gpButtonDownCount = 0;
    private int gpButtonUpCount = 0;
    private int gpMotionCount = 0;
    private final List<String> gpButtonLog = new ArrayList<>();
    private final Map<Integer, Boolean> gpHeldButtons = new HashMap<>();
    private float gpLx, gpLy, gpRx, gpRy, gpLt, gpRt, gpHatX, gpHatY;
    private String gpLastSummary = "waiting for gamepad input...";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        parseIntent(getIntent());

        float d = getResources().getDisplayMetrics().density;
        int pad = (int) (10 * d);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.rgb(16, 20, 28));
        root.setPadding(pad, pad, pad, pad);

        headerView = new TextView(this);
        headerView.setTextColor(Color.rgb(235, 242, 255));
        headerView.setTextSize(16f);
        headerView.setText("WSA H5 Media & Input Probe — mode=" + mode + " (" + windowTag + ")");
        root.addView(headerView);

        LinearLayout tabRow = new LinearLayout(this);
        tabRow.setOrientation(LinearLayout.HORIZONTAL);
        addModeButton(tabRow, "Video HW/SW", () -> switchMode("video"));
        addModeButton(tabRow, "Camera2", () -> switchMode("camera"));
        addModeButton(tabRow, "Gamepad HUD", () -> switchMode("gamepad"));
        LinearLayout.LayoutParams trLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        trLp.topMargin = (int) (6 * d);
        root.addView(tabRow, trLp);

        statusView = new TextView(this);
        statusView.setTextColor(Color.rgb(190, 215, 245));
        statusView.setTextSize(12f);
        statusView.setBackgroundColor(Color.rgb(24, 30, 42));
        statusView.setPadding(pad, (int) (6 * d), pad, (int) (6 * d));
        statusView.setText("Initializing...");
        LinearLayout.LayoutParams stLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        stLp.topMargin = (int) (6 * d);
        root.addView(statusView, stLp);

        stageContainer = new FrameLayout(this);
        stageContainer.setBackgroundColor(Color.rgb(10, 12, 18));
        LinearLayout.LayoutParams stageLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f);
        stageLp.topMargin = (int) (6 * d);
        root.addView(stageContainer, stageLp);

        setContentView(root);
        activateCurrentMode();
    }

    private void addModeButton(LinearLayout row, String label, Runnable action) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextSize(12f);
        b.setOnClickListener(v -> action.run());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f);
        lp.rightMargin = 6;
        row.addView(b, lp);
    }

    private void parseIntent(Intent intent) {
        if (intent == null) return;
        String m = intent.getStringExtra("mode");
        if (m != null && !m.isEmpty()) mode = m.toLowerCase(Locale.US);
        String r = intent.getStringExtra("reportUrl");
        if (r != null) reportUrl = r;
        String v = intent.getStringExtra("videoUrl");
        if (v != null) videoUrl = v;
        String mime = intent.getStringExtra("videoMime");
        if (mime != null && !mime.isEmpty()) videoMime = mime;
        String w = intent.getStringExtra("videoWidth");
        if (w != null && !w.isEmpty()) videoWidth = Integer.parseInt(w);
        String h = intent.getStringExtra("videoHeight");
        if (h != null && !h.isEmpty()) videoHeight = Integer.parseInt(h);
        String fps = intent.getStringExtra("videoTargetFps");
        if (fps != null && !fps.isEmpty()) videoTargetFps = Integer.parseInt(fps);
        String tag = intent.getStringExtra("tag");
        if (tag != null && !tag.isEmpty()) windowTag = tag;
    }

    private void switchMode(String next) {
        closeCamera();
        mode = next;
        videoBenchStarted.set(false);
        cameraReported.set(false);
        headerView.setText("WSA H5 Media & Input Probe — mode=" + mode + " (" + windowTag + ")");
        activateCurrentMode();
    }

    private void activateCurrentMode() {
        stageContainer.removeAllViews();
        if ("camera".equals(mode)) {
            setupCameraUi();
        } else if ("gamepad".equals(mode)) {
            setupGamepadUi();
        } else {
            setupVideoUi();
        }
    }

    private void setStatus(String text) {
        runOnUiThread(() -> statusView.setText(text));
    }

    private void postReportAsync(JSONObject obj) {
        final String urlStr = reportUrl;
        if (urlStr == null || urlStr.isEmpty()) return;
        final String body = obj.toString();
        new Thread(() -> {
            HttpURLConnection conn = null;
            try {
                conn = (HttpURLConnection) new URL(urlStr).openConnection(Proxy.NO_PROXY);
                conn.setRequestMethod("POST");
                conn.setConnectTimeout(5000);
                conn.setReadTimeout(5000);
                conn.setDoOutput(true);
                conn.setRequestProperty("Content-Type", "application/json; charset=utf-8");
                byte[] bytes = body.getBytes(StandardCharsets.UTF_8);
                try (OutputStream os = conn.getOutputStream()) {
                    os.write(bytes);
                }
                int code = conn.getResponseCode();
                Log.i(TAG, "Posted report to " + urlStr + " rc=" + code);
            } catch (Exception e) {
                Log.w(TAG, "postReport failed: " + e.getMessage());
            } finally {
                if (conn != null) conn.disconnect();
            }
        }, "wsa-report").start();
    }

    // =========================================================================
    // MODE 1: HARDWARE VIDEO DECODE BENCHMARK & LIVE SURFACE PLAYBACK
    // =========================================================================

    private void setupVideoUi() {
        videoSurfaceView = new SurfaceView(this);
        videoSurfaceView.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override
            public void surfaceCreated(SurfaceHolder holder) {
                activeVideoSurface = holder.getSurface();
                surfaceReady.set(true);
                if (videoBenchStarted.compareAndSet(false, true)) {
                    new Thread(MainActivity.this::runVideoBenchmark, "wsa-video-bench").start();
                }
            }
            @Override
            public void surfaceChanged(SurfaceHolder holder, int fmt, int w, int h) {}
            @Override
            public void surfaceDestroyed(SurfaceHolder holder) {
                surfaceReady.set(false);
                activeVideoSurface = null;
            }
        });
        stageContainer.addView(videoSurfaceView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        setStatus("Waiting for SurfaceView to launch D3D11VA HW vs SW decode benchmark...");
    }

    private static final class EncodedAu {
        final byte[] data;
        final long ptsUs;
        final int flags;
        EncodedAu(byte[] data, long ptsUs, int flags) {
            this.data = data;
            this.ptsUs = ptsUs;
            this.flags = flags;
        }
    }

    private void postMarkerSync(String stage) {
        final String urlStr = reportUrl;
        if (urlStr == null || urlStr.isEmpty()) return;
        HttpURLConnection conn = null;
        try {
            conn = (HttpURLConnection) new URL(urlStr + "_mark_" + stage).openConnection(Proxy.NO_PROXY);
            conn.setRequestMethod("POST");
            conn.setConnectTimeout(3000);
            conn.setReadTimeout(3000);
            conn.setDoOutput(true);
            conn.setRequestProperty("Content-Type", "application/json; charset=utf-8");
            byte[] bytes = ("{\"stage\":\"" + stage + "\"}").getBytes(StandardCharsets.UTF_8);
            try (OutputStream os = conn.getOutputStream()) {
                os.write(bytes);
            }
            conn.getResponseCode();
        } catch (Exception ignored) {
        } finally {
            if (conn != null) conn.disconnect();
        }
    }

    private List<EncodedAu> loadStreamFromUrl(String urlStr) throws Exception {
        List<EncodedAu> aus = new ArrayList<>();
        HttpURLConnection conn = (HttpURLConnection) new URL(urlStr).openConnection(Proxy.NO_PROXY);
        conn.setConnectTimeout(10000);
        conn.setReadTimeout(30000);
        try (InputStream raw = conn.getInputStream();
             DataInputStream in = new DataInputStream(new BufferedInputStream(raw, 65536))) {
            int magic = in.readInt();
            if (magic != 0x57534155) { // 'WSAU' big-endian
                throw new IllegalStateException("bad WSAU magic: 0x" + Integer.toHexString(magic));
            }
            int w = in.readInt();
            int h = in.readInt();
            int fps = in.readInt();
            int count = in.readInt();
            videoWidth = w;
            videoHeight = h;
            if (fps > 0) videoTargetFps = fps;
            for (int i = 0; i < count; i++) {
                int flags = in.readInt();
                long ptsUs = in.readLong();
                int len = in.readInt();
                byte[] bytes = new byte[len];
                in.readFully(bytes);
                aus.add(new EncodedAu(bytes, ptsUs, flags));
            }
        } finally {
            conn.disconnect();
        }
        return aus;
    }

    private List<EncodedAu> synthesizeLocalAvc1080p(int width, int height, int frames) throws Exception {
        List<EncodedAu> aus = new ArrayList<>();
        MediaCodec enc = MediaCodec.createByCodecName("c2.android.avc.encoder");
        MediaFormat fmt = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height);
        fmt.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Flexible);
        fmt.setInteger(MediaFormat.KEY_BIT_RATE, 6_000_000);
        fmt.setInteger(MediaFormat.KEY_FRAME_RATE, 60);
        fmt.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1);
        enc.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
        enc.start();

        int ySize = width * height;
        int uvSize = ySize / 2;
        byte[] nv12 = new byte[ySize + uvSize];
        MediaCodec.BufferInfo bi = new MediaCodec.BufferInfo();
        int sent = 0;
        boolean eosSent = false;
        while (true) {
            if (!eosSent) {
                int inIdx = enc.dequeueInputBuffer(10_000);
                if (inIdx >= 0) {
                    if (sent >= frames) {
                        enc.queueInputBuffer(inIdx, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                        eosSent = true;
                    } else {
                        fillSyntheticFrame(nv12, width, height, sent);
                        ByteBuffer ib = enc.getInputBuffer(inIdx);
                        ib.clear();
                        ib.put(nv12, 0, Math.min(nv12.length, ib.remaining()));
                        enc.queueInputBuffer(inIdx, 0, nv12.length, sent * 16667L, 0);
                        sent++;
                    }
                }
            }
            int outIdx = enc.dequeueOutputBuffer(bi, 10_000);
            if (outIdx >= 0) {
                if (bi.size > 0) {
                    ByteBuffer ob = enc.getOutputBuffer(outIdx);
                    ob.position(bi.offset);
                    ob.limit(bi.offset + bi.size);
                    byte[] copy = new byte[bi.size];
                    ob.get(copy);
                    aus.add(new EncodedAu(copy, bi.presentationTimeUs, bi.flags));
                }
                enc.releaseOutputBuffer(outIdx, false);
                if ((bi.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) break;
            }
        }
        enc.stop();
        enc.release();
        return aus;
    }

    private static void fillSyntheticFrame(byte[] nv12, int w, int h, int idx) {
        int ySize = w * h;
        int stripeW = Math.max(1, w / 8);
        int shift = (idx * 12) % w;
        for (int y = 0; y < h; y += 2) {
            int rowOff = y * w;
            int rowOff2 = (y + 1) * w;
            int uvOff = ySize + (y / 2) * w;
            for (int x = 0; x < w; x += 2) {
                int bar = ((x + shift) / stripeW) & 7;
                byte yv = (byte) (40 + bar * 26);
                nv12[rowOff + x] = yv;
                nv12[rowOff + x + 1] = yv;
                nv12[rowOff2 + x] = yv;
                nv12[rowOff2 + x + 1] = yv;
                nv12[uvOff + x] = (byte) (64 + ((bar * 25 + idx * 3) & 127));
                nv12[uvOff + x + 1] = (byte) (192 - ((bar * 21 + idx * 2) & 127));
            }
        }
    }

    private static long[] readTotalCpuTicks() {
        try (BufferedReader br = new BufferedReader(new FileReader("/proc/stat"))) {
            String line = br.readLine();
            if (line != null && line.startsWith("cpu ")) {
                String[] parts = line.trim().split("\\s+");
                long total = 0;
                long idle = 0;
                for (int i = 1; i < parts.length; i++) {
                    long v = Long.parseLong(parts[i]);
                    total += v;
                    if (i == 4 || i == 5) idle += v;
                }
                return new long[] {total - idle, total};
            }
        } catch (Exception ignored) {}
        return new long[] {0, 0};
    }

    private JSONObject benchmarkDecoder(
            String codecName,
            String mime,
            int width,
            int height,
            int targetFps,
            List<EncodedAu> aus,
            Surface renderSurface) throws Exception {
        MediaCodec dec = MediaCodec.createByCodecName(codecName);
        MediaFormat fmt = MediaFormat.createVideoFormat(mime, width, height);
        dec.configure(fmt, renderSurface, null, 0);
        dec.start();

        long procCpuBeforeMs = android.os.Process.getElapsedCpuTime();
        long startNs = SystemClock.elapsedRealtimeNanos();
        MediaCodec.BufferInfo bi = new MediaCodec.BufferInfo();

        int inCursor = 0;
        boolean eosQueued = false;
        int decodedFrames = 0;
        int droppedFrames = 0;
        long sampleChecksum = 0;
        int lastOutW = width;
        int lastOutH = height;
        double frameBudgetMs = 1000.0 / Math.max(1, targetFps);
        double firstFrameMs = 0.0;
        long prevFrameNs = startNs;
        long deadlineMs = SystemClock.elapsedRealtime() + 90_000L;

        while (SystemClock.elapsedRealtime() < deadlineMs) {
            if (!eosQueued) {
                int inIdx = dec.dequeueInputBuffer(5_000);
                if (inIdx >= 0) {
                    if (inCursor >= aus.size()) {
                        dec.queueInputBuffer(inIdx, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                        eosQueued = true;
                    } else {
                        EncodedAu au = aus.get(inCursor++);
                        ByteBuffer ib = dec.getInputBuffer(inIdx);
                        ib.clear();
                        ib.put(au.data, 0, Math.min(au.data.length, ib.remaining()));
                        int cFlags = au.flags & ~MediaCodec.BUFFER_FLAG_END_OF_STREAM;
                        dec.queueInputBuffer(inIdx, 0, au.data.length, au.ptsUs, cFlags);
                    }
                }
            }
            int outIdx = dec.dequeueOutputBuffer(bi, 10_000);
            if (outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                MediaFormat of = dec.getOutputFormat();
                if (of.containsKey(MediaFormat.KEY_WIDTH)) lastOutW = of.getInteger(MediaFormat.KEY_WIDTH);
                if (of.containsKey(MediaFormat.KEY_HEIGHT)) lastOutH = of.getInteger(MediaFormat.KEY_HEIGHT);
            } else if (outIdx >= 0) {
                boolean isEos = (bi.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
                if (bi.size > 0 || (renderSurface != null && !isEos)) {
                    long nowNs = SystemClock.elapsedRealtimeNanos();
                    if (decodedFrames == 0) {
                        firstFrameMs = (nowNs - startNs) / 1_000_000.0;
                    } else if (decodedFrames >= 2) {
                        // Measure steady-state frame drops after initial 2-frame pipeline warmup
                        double dtMs = (nowNs - prevFrameNs) / 1_000_000.0;
                        if (dtMs > frameBudgetMs * 2.5) {
                            droppedFrames++;
                        }
                    }
                    prevFrameNs = nowNs;
                    if (renderSurface == null && (decodedFrames == 0 || decodedFrames == 5 || decodedFrames == 15)) {
                        try (Image img = dec.getOutputImage(outIdx)) {
                            if (img != null && img.getPlanes().length > 0) {
                                ByteBuffer yb = img.getPlanes()[0].getBuffer();
                                int rowStride = img.getPlanes()[0].getRowStride();
                                int iw = img.getWidth();
                                int ih = img.getHeight();
                                long s = 0;
                                for (int r = 0; r < ih; r += 32) {
                                    int base = r * rowStride;
                                    for (int c = 0; c < iw; c += 32) {
                                        if (base + c < yb.limit()) {
                                            s += (yb.get(base + c) & 0xff);
                                        }
                                    }
                                }
                                sampleChecksum += s;
                            }
                        } catch (Exception ignored) {}
                    }
                    decodedFrames++;
                }
                dec.releaseOutputBuffer(outIdx, renderSurface != null);
                if (isEos) break;
            }
        }

        long elapsedNs = Math.max(1L, SystemClock.elapsedRealtimeNanos() - startNs);
        long procCpuAfterMs = android.os.Process.getElapsedCpuTime();
        double elapsedMs = elapsedNs / 1_000_000.0;
        double fps = decodedFrames / (elapsedMs / 1000.0);
        long appCpuMs = Math.max(0L, procCpuAfterMs - procCpuBeforeMs);
        double appCpuPct = (100.0 * appCpuMs) / Math.max(1.0, elapsedMs);

        dec.stop();
        dec.release();

        JSONObject r = new JSONObject();
        r.put("codec", codecName);
        r.put("width", lastOutW);
        r.put("height", lastOutH);
        r.put("decodedFrames", decodedFrames);
        r.put("droppedFrames", droppedFrames);
        r.put("firstFrameMs", Math.round(firstFrameMs * 100.0) / 100.0);
        r.put("elapsedMs", Math.round(elapsedMs * 100.0) / 100.0);
        r.put("fps", Math.round(fps * 100.0) / 100.0);
        r.put("appCpuMs", appCpuMs);
        r.put("guestCpuPct", Math.round(appCpuPct * 100.0) / 100.0);
        r.put("sampleChecksum", sampleChecksum);
        r.put("surfaceMode", renderSurface != null);
        return r;
    }

    private void runVideoBenchmark() {
        JSONObject report = new JSONObject();
        try {
            report.put("mode", "video");
            report.put("tag", windowTag);
            report.put("mime", videoMime);

            // 1. Inspect MediaCodecList for c2.wsa.* hardware decoders
            JSONArray wsaCodecs = new JSONArray();
            MediaCodecList mcl = new MediaCodecList(MediaCodecList.ALL_CODECS);
            for (MediaCodecInfo info : mcl.getCodecInfos()) {
                if (info.isEncoder()) continue;
                if (info.getName().startsWith("c2.wsa.")) {
                    JSONObject c = new JSONObject();
                    c.put("name", info.getName());
                    c.put("isHardwareAccelerated", info.isHardwareAccelerated());
                    c.put("isSoftwareOnly", info.isSoftwareOnly());
                    c.put("isVendor", info.isVendor());
                    c.put("types", new JSONArray(Arrays.asList(info.getSupportedTypes())));
                    wsaCodecs.put(c);
                }
            }
            report.put("wsaCodecs", wsaCodecs);

            setStatus("Loading test video bitstream (" + videoMime + " " + videoWidth + "x" + videoHeight + ")...");
            List<EncodedAu> aus;
            if (videoUrl != null && !videoUrl.isEmpty()) {
                aus = loadStreamFromUrl(videoUrl);
            } else {
                aus = synthesizeLocalAvc1080p(videoWidth, videoHeight, 60);
            }
            report.put("inputAccessUnits", aus.size());
            report.put("width", videoWidth);
            report.put("height", videoHeight);
            report.put("targetFps", videoTargetFps);

            String swName = MediaFormat.MIMETYPE_VIDEO_HEVC.equals(videoMime)
                    ? "c2.android.hevc.decoder"
                    : "c2.android.avc.decoder";
            String hwName = MediaFormat.MIMETYPE_VIDEO_HEVC.equals(videoMime)
                    ? "c2.wsa.hevc.decoder"
                    : "c2.wsa.avc.decoder";

            setStatus("Benchmarking SW decoder (" + swName + ") " + videoWidth + "x" + videoHeight + "...");
            postMarkerSync("sw_start");
            JSONObject swRes = benchmarkDecoder(swName, videoMime, videoWidth, videoHeight, videoTargetFps, aus, null);
            postMarkerSync("sw_done");
            report.put("sw", swRes);

            setStatus("Benchmarking HW D3D11VA decoder (" + hwName + ") " + videoWidth + "x" + videoHeight + "...");
            postMarkerSync("hw_start");
            JSONObject hwRes = benchmarkDecoder(hwName, videoMime, videoWidth, videoHeight, videoTargetFps, aus, null);
            postMarkerSync("hw_done");
            report.put("hw", hwRes);

            // Also render HW decoded frames directly onto live SurfaceView (zero-copy presentation path!)
            Surface s = activeVideoSurface;
            if (s != null && s.isValid()) {
                setStatus("Rendering HW D3D11VA stream to zero-copy SurfaceView...");
                postMarkerSync("hwsurf_start");
                JSONObject hwSurf = benchmarkDecoder(hwName, videoMime, videoWidth, videoHeight, videoTargetFps, aus, s);
                postMarkerSync("hwsurf_done");
                report.put("hwSurface", hwSurf);
            }

            long swSum = swRes.optLong("sampleChecksum", 0);
            long hwSum = hwRes.optLong("sampleChecksum", 0);
            double diffPct = (swSum > 0) ? (100.0 * Math.abs(swSum - hwSum) / (double) swSum) : 0.0;
            report.put("checksumDiffPct", Math.round(diffPct * 100.0) / 100.0);
            report.put("ok", true);

            String summary = String.format(
                    Locale.US,
                    "VIDEO %s %dx%d PASS | SW(%s): %.1f fps, CPU %.1f%% | HW(%s): %.1f fps, CPU %.1f%%, drop=%d | parityDiff=%.2f%%",
                    videoMime, videoWidth, videoHeight,
                    swName, swRes.optDouble("fps"), swRes.optDouble("guestCpuPct"),
                    hwName, hwRes.optDouble("fps"), hwRes.optDouble("guestCpuPct"),
                    hwRes.optInt("droppedFrames"), diffPct);
            setStatus(summary);
            Log.i(TAG, summary);
        } catch (Exception e) {
            Log.e(TAG, "Video benchmark failed", e);
            try {
                report.put("ok", false);
                report.put("error", e.toString());
            } catch (Exception ignored) {}
            setStatus("VIDEO BENCHMARK ERROR: " + e.getMessage());
        }
        postReportAsync(report);
    }

    // =========================================================================
    // MODE 2: CAMERA2 LIVE PREVIEW + YUV_420_888 + JPEG CAPTURE
    // =========================================================================

    private void setupCameraUi() {
        cameraTextureView = new TextureView(this);
        cameraTextureView.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            @Override
            public void onSurfaceTextureAvailable(SurfaceTexture st, int w, int h) {
                startCameraWithPermissionCheck();
            }
            @Override
            public void onSurfaceTextureSizeChanged(SurfaceTexture st, int w, int h) {}
            @Override
            public boolean onSurfaceTextureDestroyed(SurfaceTexture st) {
                closeCamera();
                return true;
            }
            @Override
            public void onSurfaceTextureUpdated(SurfaceTexture st) {}
        });
        stageContainer.addView(cameraTextureView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        setStatus("Preparing Camera2 preview (640x480)...");
    }

    private void startCameraWithPermissionCheck() {
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            setStatus("Requesting runtime CAMERA permission...");
            requestPermissions(new String[] {Manifest.permission.CAMERA}, REQ_CAMERA);
            return;
        }
        openCamera();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_CAMERA) {
            if (grantResults.length > 0 && grantResults[0] == PackageManager.PERMISSION_GRANTED) {
                openCamera();
            } else {
                setStatus("CAMERA permission denied");
                try {
                    JSONObject r = new JSONObject();
                    r.put("mode", "camera");
                    r.put("ok", false);
                    r.put("error", "CAMERA permission denied");
                    postReportAsync(r);
                } catch (Exception ignored) {}
            }
        }
    }

    private void openCamera() {
        closeCamera();
        yuvFrameCount.set(0);
        jpegCount.set(0);
        jpegTriggered.set(false);
        cameraReported.set(false);
        prevYRow = null;
        maxMotionDelta = 0.0;

        cameraThread = new HandlerThread("wsa-cam");
        cameraThread.start();
        cameraHandler = new Handler(cameraThread.getLooper());

        CameraManager cm = (CameraManager) getSystemService(Context.CAMERA_SERVICE);
        try {
            String[] ids = cm.getCameraIdList();
            if (ids.length == 0) {
                throw new IllegalStateException("CameraManager returned 0 cameras");
            }
            openedCameraId = ids[0];
            CameraCharacteristics cc = cm.getCameraCharacteristics(openedCameraId);
            Integer lf = cc.get(CameraCharacteristics.LENS_FACING);
            Integer hl = cc.get(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL);
            camLensFacing = lf != null ? lf : -1;
            camHwLevel = hl != null ? hl : -1;

            setStatus("Opening Camera2 id=" + openedCameraId + " (facing=" + camLensFacing + ", level=" + camHwLevel + ")...");
            cm.openCamera(openedCameraId, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice camera) {
                    cameraDevice = camera;
                    startCameraSession();
                }
                @Override
                public void onDisconnected(CameraDevice camera) {
                    camera.close();
                    cameraDevice = null;
                }
                @Override
                public void onError(CameraDevice camera, int error) {
                    camera.close();
                    cameraDevice = null;
                    setStatus("Camera2 open error=" + error);
                }
            }, cameraHandler);
        } catch (Exception e) {
            Log.e(TAG, "openCamera failed", e);
            setStatus("CAMERA ERROR: " + e.getMessage());
            try {
                JSONObject r = new JSONObject();
                r.put("mode", "camera");
                r.put("ok", false);
                r.put("error", e.toString());
                postReportAsync(r);
            } catch (Exception ignored) {}
        }
    }

    private void startCameraSession() {
        if (cameraDevice == null || cameraTextureView == null || !cameraTextureView.isAvailable()) return;
        try {
            SurfaceTexture st = cameraTextureView.getSurfaceTexture();
            st.setDefaultBufferSize(640, 480);
            Surface previewSurface = new Surface(st);

            yuvReader = ImageReader.newInstance(640, 480, ImageFormat.YUV_420_888, 3);
            yuvReader.setOnImageAvailableListener(reader -> {
                try (Image img = reader.acquireLatestImage()) {
                    if (img == null) return;
                    analyzeYuvFrame(img);
                } catch (Exception ignored) {}
            }, cameraHandler);

            jpegReader = ImageReader.newInstance(640, 480, ImageFormat.JPEG, 2);
            jpegReader.setOnImageAvailableListener(reader -> {
                try (Image img = reader.acquireLatestImage()) {
                    if (img == null) return;
                    ByteBuffer buf = img.getPlanes()[0].getBuffer();
                    byte[] bytes = new byte[buf.remaining()];
                    buf.get(bytes);
                    lastJpegBytes = bytes.length;
                    Bitmap bm = BitmapFactory.decodeByteArray(bytes, 0, bytes.length);
                    if (bm != null) {
                        lastJpegWidth = bm.getWidth();
                        lastJpegHeight = bm.getHeight();
                        lastJpegValid = (lastJpegWidth == 640 && lastJpegHeight == 480);
                        bm.recycle();
                    }
                    jpegCount.incrementAndGet();
                    maybeEmitCameraReport();
                } catch (Exception ignored) {}
            }, cameraHandler);

            List<Surface> targets = Arrays.asList(previewSurface, yuvReader.getSurface(), jpegReader.getSurface());
            cameraDevice.createCaptureSession(targets, new CameraCaptureSession.StateCallback() {
                @Override
                public void onConfigured(CameraCaptureSession session) {
                    captureSession = session;
                    try {
                        CaptureRequest.Builder b = cameraDevice.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
                        b.addTarget(previewSurface);
                        b.addTarget(yuvReader.getSurface());
                        session.setRepeatingRequest(b.build(), null, cameraHandler);
                        setStatus("Camera2 streaming live preview + YUV_420_888...");
                    } catch (CameraAccessException e) {
                        setStatus("Camera2 repeating request failed: " + e.getMessage());
                    }
                }
                @Override
                public void onConfigureFailed(CameraCaptureSession session) {
                    setStatus("Camera2 session configure failed");
                }
            }, cameraHandler);
        } catch (Exception e) {
            setStatus("Camera2 session error: " + e.getMessage());
        }
    }

    private void analyzeYuvFrame(Image img) {
        int n = yuvFrameCount.incrementAndGet();
        Image.Plane yPlane = img.getPlanes()[0];
        Image.Plane uPlane = img.getPlanes()[1];
        ByteBuffer yb = yPlane.getBuffer();
        ByteBuffer ub = uPlane.getBuffer();
        int rowStride = yPlane.getRowStride();
        int w = img.getWidth();
        int h = img.getHeight();

        long sumY = 0;
        int samples = 0;
        byte[] curMidRow = new byte[w];
        int midOff = (h / 2) * rowStride;
        for (int c = 0; c < w && midOff + c < yb.limit(); c++) {
            curMidRow[c] = yb.get(midOff + c);
        }
        if (prevYRow != null && prevYRow.length == curMidRow.length) {
            double diff = 0;
            for (int c = 0; c < w; c++) {
                diff += Math.abs((curMidRow[c] & 0xff) - (prevYRow[c] & 0xff));
            }
            double mad = diff / w;
            if (mad > maxMotionDelta) maxMotionDelta = mad;
        }
        prevYRow = curMidRow;

        for (int r = 0; r < h; r += 16) {
            int base = r * rowStride;
            for (int c = 0; c < w; c += 16) {
                if (base + c < yb.limit()) {
                    sumY += (yb.get(base + c) & 0xff);
                    samples++;
                }
            }
        }
        lastAvgLuma = samples > 0 ? (double) sumY / samples : 0.0;

        int uMin = 255, uMax = 0;
        for (int i = 0; i < ub.limit(); i += 64) {
            int v = ub.get(i) & 0xff;
            if (v < uMin) uMin = v;
            if (v > uMax) uMax = v;
        }
        lastChromaSpread = Math.max(0, uMax - uMin);

        if (n >= 6 && jpegTriggered.compareAndSet(false, true) && cameraDevice != null && captureSession != null) {
            try {
                CaptureRequest.Builder sb = cameraDevice.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
                sb.addTarget(jpegReader.getSurface());
                captureSession.capture(sb.build(), null, cameraHandler);
            } catch (Exception e) {
                Log.w(TAG, "JPEG capture failed: " + e.getMessage());
            }
        }

        if (n == 1 || n % 5 == 0) {
            setStatus(String.format(
                    Locale.US,
                    "CAMERA2 LIVE id=%s | yuvFrames=%d avgY=%.1f chromaSpread=%.0f motionMAD=%.2f | jpeg=%d (%dx%d %dB valid=%b)",
                    openedCameraId, n, lastAvgLuma, lastChromaSpread, maxMotionDelta,
                    jpegCount.get(), lastJpegWidth, lastJpegHeight, lastJpegBytes, lastJpegValid));
        }
        maybeEmitCameraReport();
    }

    private void maybeEmitCameraReport() {
        if (yuvFrameCount.get() >= 12 && jpegCount.get() >= 1 && cameraReported.compareAndSet(false, true)) {
            try {
                JSONObject r = new JSONObject();
                r.put("mode", "camera");
                r.put("tag", windowTag);
                r.put("ok", lastJpegValid && yuvFrameCount.get() >= 12);
                r.put("cameraId", openedCameraId);
                r.put("lensFacing", camLensFacing);
                r.put("hardwareLevel", camHwLevel);
                r.put("yuvFrames", yuvFrameCount.get());
                r.put("avgLuma", Math.round(lastAvgLuma * 100.0) / 100.0);
                r.put("chromaSpread", lastChromaSpread);
                r.put("maxMotionDelta", Math.round(maxMotionDelta * 100.0) / 100.0);
                r.put("jpegCount", jpegCount.get());
                r.put("jpegBytes", lastJpegBytes);
                r.put("jpegWidth", lastJpegWidth);
                r.put("jpegHeight", lastJpegHeight);
                r.put("jpegValid", lastJpegValid);
                postReportAsync(r);
            } catch (Exception ignored) {}
        }
    }

    private void closeCamera() {
        try {
            if (captureSession != null) {
                captureSession.close();
                captureSession = null;
            }
            if (cameraDevice != null) {
                cameraDevice.close();
                cameraDevice = null;
            }
            if (yuvReader != null) {
                yuvReader.close();
                yuvReader = null;
            }
            if (jpegReader != null) {
                jpegReader.close();
                jpegReader = null;
            }
            if (cameraThread != null) {
                cameraThread.quitSafely();
                cameraThread = null;
                cameraHandler = null;
            }
        } catch (Exception ignored) {}
    }

    // =========================================================================
    // MODE 3: GAMEPAD INTERACTIVE HUD & ISOLATION TELEMETRY
    // =========================================================================

    private void setupGamepadUi() {
        gamepadHudView = new GamepadHudView(this);
        gamepadHudView.setFocusable(true);
        gamepadHudView.setFocusableInTouchMode(true);
        stageContainer.addView(gamepadHudView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        gamepadHudView.requestFocus();
        setStatus("Gamepad HUD [" + windowTag + "] ready — awaiting SOURCE_GAMEPAD / SOURCE_JOYSTICK events");
        emitGamepadReport();
    }

    private boolean isGamepadSource(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                || (source & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if ("gamepad".equals(mode) && isGamepadSource(event.getSource())) {
            int kc = event.getKeyCode();
            String name = KeyEvent.keyCodeToString(kc);
            synchronized (gpLock) {
                if (event.getAction() == KeyEvent.ACTION_DOWN) {
                    gpButtonDownCount++;
                    gpHeldButtons.put(kc, true);
                    if (gpButtonLog.size() < 64) gpButtonLog.add("DOWN:" + name);
                } else if (event.getAction() == KeyEvent.ACTION_UP) {
                    gpButtonUpCount++;
                    gpHeldButtons.put(kc, false);
                    if (gpButtonLog.size() < 64) gpButtonLog.add("UP:" + name);
                }
                gpLastSummary = String.format(
                        Locale.US,
                        "[%s] key=%s act=%d | down=%d up=%d motion=%d | L=(%.2f,%.2f) R=(%.2f,%.2f) T=(%.2f,%.2f)",
                        windowTag, name, event.getAction(), gpButtonDownCount, gpButtonUpCount,
                        gpMotionCount, gpLx, gpLy, gpRx, gpRy, gpLt, gpRt);
            }
            setStatus(gpLastSummary);
            if (gamepadHudView != null) gamepadHudView.postInvalidate();
            emitGamepadReport();
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean onGenericMotionEvent(MotionEvent event) {
        if ("gamepad".equals(mode) && isGamepadSource(event.getSource())
                && event.getAction() == MotionEvent.ACTION_MOVE) {
            synchronized (gpLock) {
                gpMotionCount++;
                gpLx = event.getAxisValue(MotionEvent.AXIS_X);
                gpLy = event.getAxisValue(MotionEvent.AXIS_Y);
                gpRx = event.getAxisValue(MotionEvent.AXIS_Z);
                gpRy = event.getAxisValue(MotionEvent.AXIS_RZ);
                gpLt = event.getAxisValue(MotionEvent.AXIS_LTRIGGER);
                gpRt = event.getAxisValue(MotionEvent.AXIS_RTRIGGER);
                gpHatX = event.getAxisValue(MotionEvent.AXIS_HAT_X);
                gpHatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
                gpLastSummary = String.format(
                        Locale.US,
                        "[%s] motion #%d | down=%d up=%d | L=(%.2f,%.2f) R=(%.2f,%.2f) T=(%.2f,%.2f) HAT=(%.0f,%.0f)",
                        windowTag, gpMotionCount, gpButtonDownCount, gpButtonUpCount,
                        gpLx, gpLy, gpRx, gpRy, gpLt, gpRt, gpHatX, gpHatY);
            }
            setStatus(gpLastSummary);
            if (gamepadHudView != null) gamepadHudView.postInvalidate();
            emitGamepadReport();
            return true;
        }
        return super.onGenericMotionEvent(event);
    }

    private void emitGamepadReport() {
        try {
            JSONObject r = new JSONObject();
            synchronized (gpLock) {
                r.put("mode", "gamepad");
                r.put("tag", windowTag);
                r.put("ok", true);
                r.put("buttonDownCount", gpButtonDownCount);
                r.put("buttonUpCount", gpButtonUpCount);
                r.put("motionCount", gpMotionCount);
                r.put("axisX", Math.round(gpLx * 1000.0) / 1000.0);
                r.put("axisY", Math.round(gpLy * 1000.0) / 1000.0);
                r.put("axisZ", Math.round(gpRx * 1000.0) / 1000.0);
                r.put("axisRz", Math.round(gpRy * 1000.0) / 1000.0);
                r.put("axisLTrigger", Math.round(gpLt * 1000.0) / 1000.0);
                r.put("axisRTrigger", Math.round(gpRt * 1000.0) / 1000.0);
                r.put("axisHatX", Math.round(gpHatX * 1000.0) / 1000.0);
                r.put("axisHatY", Math.round(gpHatY * 1000.0) / 1000.0);
                r.put("buttonLog", new JSONArray(gpButtonLog));
            }
            postReportAsync(r);
        } catch (Exception ignored) {}
    }

    private final class GamepadHudView extends View {
        private final Paint ringPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint dotPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint barBg = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint barFill = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);

        GamepadHudView(Context ctx) {
            super(ctx);
            ringPaint.setStyle(Paint.Style.STROKE);
            ringPaint.setStrokeWidth(4f);
            ringPaint.setColor(Color.rgb(90, 140, 220));
            dotPaint.setStyle(Paint.Style.FILL);
            dotPaint.setColor(Color.rgb(70, 230, 160));
            barBg.setColor(Color.rgb(42, 50, 68));
            barFill.setColor(Color.rgb(250, 180, 60));
            textPaint.setColor(Color.rgb(235, 242, 255));
            textPaint.setTextSize(28f);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            canvas.drawColor(Color.rgb(18, 24, 36));
            int w = getWidth();
            int h = getHeight();
            if (w <= 0 || h <= 0) return;

            float lx, ly, rx, ry, lt, rt;
            int bd, bu, mc;
            boolean aHeld, bHeld, xHeld, yHeld;
            synchronized (gpLock) {
                lx = gpLx; ly = gpLy; rx = gpRx; ry = gpRy; lt = gpLt; rt = gpRt;
                bd = gpButtonDownCount; bu = gpButtonUpCount; mc = gpMotionCount;
                aHeld = Boolean.TRUE.equals(gpHeldButtons.get(KeyEvent.KEYCODE_BUTTON_A));
                bHeld = Boolean.TRUE.equals(gpHeldButtons.get(KeyEvent.KEYCODE_BUTTON_B));
                xHeld = Boolean.TRUE.equals(gpHeldButtons.get(KeyEvent.KEYCODE_BUTTON_X));
                yHeld = Boolean.TRUE.equals(gpHeldButtons.get(KeyEvent.KEYCODE_BUTTON_Y));
            }

            float rad = Math.min(w, h) * 0.18f;
            float lCx = w * 0.28f;
            float rCx = w * 0.72f;
            float cy = h * 0.45f;

            canvas.drawCircle(lCx, cy, rad, ringPaint);
            canvas.drawCircle(lCx + lx * rad * 0.85f, cy + ly * rad * 0.85f, rad * 0.18f, dotPaint);
            canvas.drawCircle(rCx, cy, rad, ringPaint);
            canvas.drawCircle(rCx + rx * rad * 0.85f, cy + ry * rad * 0.85f, rad * 0.18f, dotPaint);

            // Triggers
            float barY = h * 0.76f;
            float barW = w * 0.32f;
            float barH = 26f;
            canvas.drawRect(w * 0.12f, barY, w * 0.12f + barW, barY + barH, barBg);
            canvas.drawRect(w * 0.12f, barY, w * 0.12f + barW * lt, barY + barH, barFill);
            canvas.drawRect(w * 0.56f, barY, w * 0.56f + barW, barY + barH, barBg);
            canvas.drawRect(w * 0.56f, barY, w * 0.56f + barW * rt, barY + barH, barFill);

            canvas.drawText(windowTag + " | Buttons: down=" + bd + " up=" + bu + " | Motion=" + mc,
                    32f, 48f, textPaint);
            canvas.drawText(String.format(Locale.US, "L(%.2f,%.2f) R(%.2f,%.2f) LT=%.2f RT=%.2f | A:%d B:%d X:%d Y:%d",
                    lx, ly, rx, ry, lt, rt, aHeld ? 1 : 0, bHeld ? 1 : 0, xHeld ? 1 : 0, yHeld ? 1 : 0),
                    32f, h * 0.90f, textPaint);
        }
    }

    @Override
    protected void onStop() {
        super.onStop();
        closeCamera();
    }

    @Override
    protected void onDestroy() {
        closeCamera();
        super.onDestroy();
    }
}
