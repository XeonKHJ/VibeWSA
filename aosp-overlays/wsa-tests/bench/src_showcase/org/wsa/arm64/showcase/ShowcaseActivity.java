package org.wsa.arm64.showcase;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.os.SystemClock;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.BufferedReader;
import java.io.File;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.TimeUnit;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

public final class ShowcaseActivity extends Activity {
    private static final String TAG = "WsaArm64Studio";

    static {
        System.loadLibrary("wsa_bench_jni");
    }

    private static native String nativeGetAbiInfo();
    private static native String nativeRunNeonStep();
    private static native String nativeVerifyVulkan();
    private static native String nativeHashSeed(String text);
    private static native String nativeGlInit();
    private static native void nativeGlResize(int width, int height);
    private static native void nativeGlDrawInteractive(
            float timeSec, float yaw, float pitch, float zoomZ, float tr, float tg, float tb);

    private GLSurfaceView glView;
    private EditText seedInput;
    private TextView hudText;

    private volatile float userYaw = 0.0f;
    private volatile float userPitch = 0.0f;
    private volatile float userZoomZ = -5.2f;
    private volatile float tintR = 1.0f;
    private volatile float tintG = 1.0f;
    private volatile float tintB = 1.0f;

    private float lastTouchX = 0.0f;
    private float lastTouchY = 0.0f;

    private String lineAbi = "";
    private String lineGl = "GLES3: initializing...";
    private String lineAction = "Action: ready";
    private String lineBinfmt = "binfmt_misc: pending";
    private String lineSeed = "Seed: default";

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private void refreshHud() {
        runOnUiThread(() -> {
            if (hudText != null) {
                hudText.setText(
                        lineAbi
                                + "\n" + lineGl
                                + "\n" + lineAction
                                + "\n" + lineBinfmt
                                + "\n" + lineSeed
                                + String.format(
                                        "\nCamera: yaw=%.2f pitch=%.2f zoom=%.2f",
                                        userYaw, userPitch, userZoomZ));
            }
        });
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        requestWindowFeature(android.view.Window.FEATURE_NO_TITLE);
        super.onCreate(savedInstanceState);

        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.preferredRefreshRate = 240.0f;
        getWindow().setAttributes(lp);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setFitsSystemWindows(true);
        root.setBackgroundColor(Color.rgb(14, 20, 32));

        // Toolbar row 1: action buttons
        LinearLayout toolbar = new LinearLayout(this);
        toolbar.setOrientation(LinearLayout.HORIZONTAL);
        toolbar.setGravity(Gravity.CENTER_VERTICAL);
        toolbar.setPadding(dp(10), dp(8), dp(10), dp(4));
        toolbar.setBackgroundColor(Color.rgb(22, 33, 52));

        Button btnNeon = new Button(this);
        btnNeon.setText("NEON Physics");
        btnNeon.setContentDescription("btn_arm64_neon");
        btnNeon.setAllCaps(false);
        btnNeon.setOnClickListener(v -> runNeonStepAsync());
        toolbar.addView(btnNeon, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        Button btnBinfmt = new Button(this);
        btnBinfmt.setText("binfmt_misc Exec");
        btnBinfmt.setContentDescription("btn_arm64_binfmt");
        btnBinfmt.setAllCaps(false);
        btnBinfmt.setOnClickListener(v -> runBinfmtExecAsync());
        toolbar.addView(btnBinfmt, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        Button btnVulkan = new Button(this);
        btnVulkan.setText("Vulkan Ranchu");
        btnVulkan.setContentDescription("btn_arm64_vulkan");
        btnVulkan.setAllCaps(false);
        btnVulkan.setOnClickListener(v -> runVulkanCheckAsync());
        toolbar.addView(btnVulkan, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        root.addView(
                toolbar,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));

        // Toolbar row 2: seed / Chinese IME input + Apply
        LinearLayout seedRow = new LinearLayout(this);
        seedRow.setOrientation(LinearLayout.HORIZONTAL);
        seedRow.setGravity(Gravity.CENTER_VERTICAL);
        seedRow.setPadding(dp(10), dp(4), dp(10), dp(8));
        seedRow.setBackgroundColor(Color.rgb(22, 33, 52));

        seedInput = new EditText(this);
        seedInput.setHint("Seed / 输入中文着色种子");
        seedInput.setContentDescription("edit_arm64_seed");
        seedInput.setSingleLine(true);
        seedInput.setTextColor(Color.WHITE);
        seedInput.setHintTextColor(Color.rgb(150, 170, 195));
        seedInput.setBackgroundColor(Color.rgb(34, 49, 74));
        seedInput.setPadding(dp(10), dp(6), dp(10), dp(6));
        seedRow.addView(
                seedInput,
                new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));

        Button btnApply = new Button(this);
        btnApply.setText("Apply Seed");
        btnApply.setContentDescription("btn_arm64_apply_seed");
        btnApply.setAllCaps(false);
        btnApply.setOnClickListener(v -> applySeedFromInput());
        seedRow.addView(
                btnApply,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));

        root.addView(
                seedRow,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));

        // Interactive 3D GLES 3.0 viewport (mouse/touch drag orbit + mouse wheel zoom)
        glView = new GLSurfaceView(this);
        glView.setContentDescription("gl_arm64_viewport");
        glView.setEGLContextClientVersion(3);
        glView.setEGLConfigChooser(8, 8, 8, 8, 16, 0);
        glView.setRenderer(new StudioRenderer());
        glView.setRenderMode(GLSurfaceView.RENDERMODE_CONTINUOUSLY);
        glView.setOnTouchListener((v, ev) -> {
            int act = ev.getActionMasked();
            if (act == MotionEvent.ACTION_DOWN) {
                lastTouchX = ev.getX();
                lastTouchY = ev.getY();
                return true;
            } else if (act == MotionEvent.ACTION_MOVE) {
                float dx = ev.getX() - lastTouchX;
                float dy = ev.getY() - lastTouchY;
                lastTouchX = ev.getX();
                lastTouchY = ev.getY();
                userYaw += dx * 0.008f;
                userPitch = Math.max(-1.4f, Math.min(1.4f, userPitch + dy * 0.008f));
                Log.i(TAG, String.format("WSA_ARM64_ORBIT yaw=%.3f pitch=%.3f", userYaw, userPitch));
                refreshHud();
                return true;
            }
            return true;
        });
        glView.setOnGenericMotionListener((v, ev) -> {
            if ((ev.getSource() & InputDevice.SOURCE_CLASS_POINTER) != 0
                    && ev.getActionMasked() == MotionEvent.ACTION_SCROLL) {
                float vscroll = ev.getAxisValue(MotionEvent.AXIS_VSCROLL);
                if (Math.abs(vscroll) > 0.001f) {
                    userZoomZ = Math.max(-11.0f, Math.min(-2.4f, userZoomZ + vscroll * 0.45f));
                    Log.i(TAG, String.format("WSA_ARM64_ZOOM zoom=%.3f vscroll=%.2f", userZoomZ, vscroll));
                    refreshHud();
                    return true;
                }
            }
            return false;
        });

        root.addView(
                glView,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f));

        hudText = new TextView(this);
        hudText.setContentDescription("txt_arm64_hud");
        hudText.setPadding(dp(12), dp(8), dp(12), dp(10));
        hudText.setTextColor(Color.rgb(220, 238, 255));
        hudText.setBackgroundColor(Color.rgb(18, 27, 44));
        hudText.setTypeface(Typeface.MONOSPACE);
        hudText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        root.addView(
                hudText,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));

        setContentView(root);

        lineAbi = "ABI: " + nativeGetAbiInfo();
        Log.i(TAG, "WSA_ARM64_SHOWCASE_READY " + lineAbi);
        refreshHud();
    }

    private void runNeonStepAsync() {
        new Thread(() -> {
            String res = nativeRunNeonStep();
            lineAction = "NEON: " + res;
            Log.i(TAG, "WSA_ARM64_SHOWCASE_NEON " + res);
            refreshHud();
        }, "Arm64NeonStep").start();
    }

    private void runVulkanCheckAsync() {
        new Thread(() -> {
            String res = nativeVerifyVulkan();
            lineAction = "Vulkan: " + res;
            Log.i(TAG, "WSA_ARM64_SHOWCASE_VULKAN " + res);
            refreshHud();
        }, "Arm64VulkanCheck").start();
    }

    private void runBinfmtExecAsync() {
        new Thread(() -> {
            try {
                String libDir = getApplicationInfo().nativeLibraryDir;
                File bin = new File(libDir, "libwsa_arm64_cli_exec.so");
                Process proc = new ProcessBuilder(bin.getAbsolutePath()).redirectErrorStream(true).start();
                StringBuilder sb = new StringBuilder();
                try (BufferedReader br = new BufferedReader(
                        new InputStreamReader(proc.getInputStream(), StandardCharsets.UTF_8))) {
                    String ln;
                    while ((ln = br.readLine()) != null) {
                        if (sb.length() > 0) {
                            sb.append(' ');
                        }
                        sb.append(ln.trim());
                    }
                }
                boolean finished = proc.waitFor(10, TimeUnit.SECONDS);
                int rc = finished ? proc.exitValue() : -1;
                if (!finished) {
                    proc.destroyForcibly();
                }
                lineBinfmt = "binfmt_misc(rc=" + rc + "): " + sb;
                Log.i(TAG, "WSA_ARM64_SHOWCASE_BINFMT rc=" + rc + " out=" + sb);
            } catch (Exception e) {
                lineBinfmt = "binfmt_misc error: " + e.getMessage();
                Log.e(TAG, "WSA_ARM64_SHOWCASE_BINFMT_ERR", e);
            }
            refreshHud();
        }, "Arm64BinfmtExec").start();
    }

    private void applySeedFromInput() {
        final String text = seedInput != null ? seedInput.getText().toString() : "";
        String res = nativeHashSeed(text);
        int idx = res.indexOf("\"tint\":[");
        if (idx >= 0) {
            int end = res.indexOf(']', idx);
            if (end > idx) {
                String[] parts = res.substring(idx + 8, end).split(",");
                if (parts.length == 3) {
                    try {
                        tintR = Float.parseFloat(parts[0]);
                        tintG = Float.parseFloat(parts[1]);
                        tintB = Float.parseFloat(parts[2]);
                    } catch (NumberFormatException ignored) {
                    }
                }
            }
        }
        lineSeed = "Seed(\"" + text + "\"): " + res;
        Log.i(TAG, "WSA_ARM64_SHOWCASE_SEED text=" + text + " json=" + res);
        refreshHud();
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

    private final class StudioRenderer implements GLSurfaceView.Renderer {
        private long startMs;

        @Override
        public void onSurfaceCreated(GL10 unused, EGLConfig config) {
            startMs = SystemClock.elapsedRealtime();
            lineGl = "GLES3: " + nativeGlInit();
            Log.i(TAG, "WSA_ARM64_SHOWCASE_GL " + lineGl);
            refreshHud();
        }

        @Override
        public void onSurfaceChanged(GL10 unused, int width, int height) {
            nativeGlResize(width, height);
        }

        @Override
        public void onDrawFrame(GL10 unused) {
            float t = (SystemClock.elapsedRealtime() - startMs) / 1000.0f;
            nativeGlDrawInteractive(t, userYaw, userPitch, userZoomZ, tintR, tintG, tintB);
        }
    }
}
