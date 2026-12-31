package org.wsa.bench;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.os.SystemClock;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.util.concurrent.atomic.AtomicBoolean;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

public final class BenchActivity extends Activity {
    private static final String TAG = "WsaBench";

    static {
        System.loadLibrary("wsa_bench_jni");
    }

    private static native String nativeGetAbiInfo();
    private static native String nativeRunCpuSuite(int samples);
    private static native String nativeVerifyVulkan();
    private static native String nativeGlInit();
    private static native void nativeGlResize(int width, int height);
    private static native void nativeGlDrawFrame(float timeSec);

    private GLSurfaceView glView;
    private TextView statusText;
    private Button runCpuBtn;
    private final AtomicBoolean cpuRunning = new AtomicBoolean(false);
    private String pkgName = "";
    private String abiJson = "";
    private String glJson = "";
    private String vkJson = "";

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        requestWindowFeature(android.view.Window.FEATURE_NO_TITLE);
        super.onCreate(savedInstanceState);
        pkgName = getPackageName();

        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.preferredRefreshRate = 240.0f;
        getWindow().setAttributes(lp);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setFitsSystemWindows(true);
        root.setBackgroundColor(Color.rgb(15, 23, 36));

        LinearLayout topBar = new LinearLayout(this);
        topBar.setOrientation(LinearLayout.HORIZONTAL);
        topBar.setGravity(Gravity.CENTER_VERTICAL);
        topBar.setPadding(dp(12), dp(8), dp(12), dp(8));
        topBar.setBackgroundColor(Color.rgb(24, 36, 56));

        TextView title = new TextView(this);
        title.setText("WSA 3-Way Benchmark (" + pkgName + ")");
        title.setTextColor(Color.WHITE);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        topBar.addView(
                title,
                new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        runCpuBtn = new Button(this);
        runCpuBtn.setText("Run CPU & Vulkan Suite");
        runCpuBtn.setContentDescription("btn_run_cpu_suite");
        runCpuBtn.setAllCaps(false);
        runCpuBtn.setOnClickListener(v -> triggerCpuAndVulkanBenchmark(5));
        topBar.addView(
                runCpuBtn,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));

        root.addView(
                topBar,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));

        glView = new GLSurfaceView(this);
        glView.setEGLContextClientVersion(3);
        glView.setEGLConfigChooser(8, 8, 8, 8, 16, 0);
        glView.setRenderer(new BenchGlRenderer());
        glView.setRenderMode(GLSurfaceView.RENDERMODE_CONTINUOUSLY);
        root.addView(
                glView,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f));

        statusText = new TextView(this);
        statusText.setPadding(dp(12), dp(8), dp(12), dp(10));
        statusText.setTextColor(Color.rgb(220, 235, 255));
        statusText.setBackgroundColor(Color.rgb(19, 29, 46));
        statusText.setTypeface(Typeface.MONOSPACE);
        statusText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);

        abiJson = nativeGetAbiInfo();
        Log.i(TAG, "WSA_BENCH_READY pkg=" + pkgName + " abi=" + abiJson);
        statusText.setText("ABI: " + abiJson + "\n3D Scene: initializing GLES 3.0...");
        root.addView(
                statusText,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));

        setContentView(root);
        handleIntent(getIntent());
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        handleIntent(intent);
    }

    private void handleIntent(Intent intent) {
        if (intent == null) {
            return;
        }
        String mode = intent.getStringExtra("mode");
        int samples = intent.getIntExtra("samples", 5);
        if ("cpu".equalsIgnoreCase(mode)) {
            triggerCpuAndVulkanBenchmark(samples);
        }
    }

    private void triggerCpuAndVulkanBenchmark(final int samples) {
        if (!cpuRunning.compareAndSet(false, true)) {
            return;
        }
        runOnUiThread(() -> {
            runCpuBtn.setEnabled(false);
            statusText.setText("Running 5-kernel CPU + Vulkan benchmark (" + pkgName + ")...");
        });
        Thread worker = new Thread(() -> {
            try {
                vkJson = nativeVerifyVulkan();
                Log.i(TAG, "WSA_BENCH_VULKAN_RESULT pkg=" + pkgName + " json=" + vkJson);
                final String cpuJson = nativeRunCpuSuite(samples);
                Log.i(TAG, "WSA_BENCH_CPU_RESULT pkg=" + pkgName + " json=" + cpuJson);
                runOnUiThread(() -> {
                    runCpuBtn.setEnabled(true);
                    statusText.setText(
                            "ABI: " + abiJson
                                    + "\nGL: " + glJson
                                    + "\nVK: " + vkJson
                                    + "\nCPU: " + cpuJson);
                });
            } finally {
                cpuRunning.set(false);
            }
        }, "WsaBenchCpuWorker");
        worker.start();
    }

    @Override
    protected void onPause() {
        if (glView != null) {
            glView.onPause();
        }
        super.onPause();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (glView != null) {
            glView.onResume();
        }
    }

    private final class BenchGlRenderer implements GLSurfaceView.Renderer {
        private long t0Ms;

        @Override
        public void onSurfaceCreated(GL10 unused, EGLConfig config) {
            t0Ms = SystemClock.elapsedRealtime();
            final String info = nativeGlInit();
            glJson = info;
            Log.i(TAG, "WSA_BENCH_GL_READY pkg=" + pkgName + " json=" + info);
            runOnUiThread(() -> statusText.setText("ABI: " + abiJson + "\nGL: " + glJson));
        }

        @Override
        public void onSurfaceChanged(GL10 unused, int width, int height) {
            nativeGlResize(width, height);
        }

        @Override
        public void onDrawFrame(GL10 unused) {
            float elapsed = (SystemClock.elapsedRealtime() - t0Ms) / 1000.0f;
            nativeGlDrawFrame(elapsed);
        }
    }
}
