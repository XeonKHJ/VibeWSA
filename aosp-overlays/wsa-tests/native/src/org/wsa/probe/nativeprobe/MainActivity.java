package org.wsa.probe.nativeprobe;

import android.app.Activity;
import android.graphics.Color;
import android.opengl.GLES20;
import android.opengl.GLSurfaceView;
import android.opengl.Matrix;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

public final class MainActivity extends Activity {
    static {
        System.loadLibrary("wsa_native_probe");
    }

    private static native String nativeProbe();
    private static native String nativeGpuProbe();

    private TextView text;
    private GLSurfaceView gpuSurface;
    private boolean continuous3d;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        continuous3d = "true".equalsIgnoreCase(getIntent().getStringExtra("continuous_3d"));
        if (continuous3d) {
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.preferredRefreshRate = 240.0f;
            getWindow().setAttributes(lp);
        }

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);

        gpuSurface = new GLSurfaceView(this);
        gpuSurface.setEGLContextClientVersion(2);
        if (continuous3d) {
            gpuSurface.setEGLConfigChooser(8, 8, 8, 8, 16, 0);
            gpuSurface.setRenderer(new Continuous3dRenderer());
            gpuSurface.setRenderMode(GLSurfaceView.RENDERMODE_CONTINUOUSLY);
            root.addView(
                    gpuSurface,
                    new LinearLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f));
        } else {
            gpuSurface.setRenderer(
                    new GLSurfaceView.Renderer() {
                        @Override
                        public void onSurfaceCreated(GL10 unused, EGLConfig config) {
                            String renderer = GLES20.glGetString(GLES20.GL_RENDERER);
                            String vendor = GLES20.glGetString(GLES20.GL_VENDOR);
                            String version = GLES20.glGetString(GLES20.GL_VERSION);
                            runOnUiThread(
                                    () ->
                                            appendGpuInfo(
                                                    "egl-ok renderer="
                                                            + renderer
                                                            + " vendor="
                                                            + vendor
                                                            + " version="
                                                            + version));
                        }

                        @Override
                        public void onSurfaceChanged(GL10 unused, int width, int height) {
                            GLES20.glViewport(0, 0, width, height);
                        }

                        @Override
                        public void onDrawFrame(GL10 unused) {
                            GLES20.glClearColor(0.0f, 0.25f, 0.85f, 1.0f);
                            GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
                        }
                    });
            gpuSurface.setRenderMode(GLSurfaceView.RENDERMODE_WHEN_DIRTY);
            root.addView(
                    gpuSurface,
                    new LinearLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT,
                            (int) (220 * getResources().getDisplayMetrics().density)));
        }

        text = new TextView(this);
        int padding = (int) (16 * getResources().getDisplayMetrics().density);
        text.setPadding(padding, padding, padding, padding);
        text.setTextColor(Color.WHITE);
        text.setBackgroundColor(Color.rgb(25, 118, 210));
        if (continuous3d) {
            text.setText("continuous_3d=true " + nativeProbe());
        } else {
            text.setText(nativeProbe() + "\n" + nativeGpuProbe());
        }
        root.addView(
                text,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));
        setContentView(root);
    }

    @Override
    protected void onPause() {
        if (gpuSurface != null) {
            gpuSurface.onPause();
        }
        super.onPause();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (gpuSurface != null) {
            gpuSurface.onResume();
        }
    }

    private void appendGpuInfo(String info) {
        if (text != null) {
            text.append("\n" + info);
        }
    }

    /** Real OpenGL ES 2.0 animated 3D rotating colored cube + procedural shader load for E1 stress. */
    private final class Continuous3dRenderer implements GLSurfaceView.Renderer {
        private static final String VS =
                "uniform mat4 uMvp;\n"
                        + "attribute vec3 aPos;\n"
                        + "attribute vec3 aColor;\n"
                        + "varying vec3 vColor;\n"
                        + "varying vec3 vPos;\n"
                        + "void main() {\n"
                        + "  vColor = aColor;\n"
                        + "  vPos = aPos;\n"
                        + "  gl_Position = uMvp * vec4(aPos, 1.0);\n"
                        + "}\n";

        private static final String FS =
                "precision mediump float;\n"
                        + "uniform float uTime;\n"
                        + "varying vec3 vColor;\n"
                        + "varying vec3 vPos;\n"
                        + "void main() {\n"
                        + "  float w = 0.0;\n"
                        + "  for (int i = 1; i <= 6; ++i) {\n"
                        + "    float fi = float(i);\n"
                        + "    w += sin(vPos.x * 5.0 * fi + uTime * 2.0) * cos(vPos.y * 5.0 * fi - uTime);\n"
                        + "  }\n"
                        + "  vec3 shaded = clamp(vColor * (0.75 + 0.08 * w), 0.05, 1.0);\n"
                        + "  gl_FragColor = vec4(shaded, 1.0);\n"
                        + "}\n";

        // 6 cube faces * 2 triangles * 3 vertices * (xyz + rgb)
        private final FloatBuffer vertexBuffer;
        private int program;
        private int uMvpLoc;
        private int uTimeLoc;
        private int aPosLoc;
        private int aColorLoc;
        private final float[] proj = new float[16];
        private final float[] view = new float[16];
        private final float[] model = new float[16];
        private final float[] mv = new float[16];
        private final float[] mvp = new float[16];
        private long startMs;

        Continuous3dRenderer() {
            float[] data = buildCubeGeometry();
            ByteBuffer bb = ByteBuffer.allocateDirect(data.length * 4).order(ByteOrder.nativeOrder());
            vertexBuffer = bb.asFloatBuffer();
            vertexBuffer.put(data).position(0);
        }

        private float[] buildCubeGeometry() {
            float[][] faces = {
                // front (+z), red-orange
                {-1, -1, 1, 1, -1, 1, 1, 1, 1, -1, -1, 1, 1, 1, 1, -1, 1, 1, 0.95f, 0.35f, 0.20f},
                // back (-z), cyan
                {1, -1, -1, -1, -1, -1, -1, 1, -1, 1, -1, -1, -1, 1, -1, 1, 1, -1, 0.15f, 0.80f, 0.95f},
                // left (-x), emerald
                {-1, -1, -1, -1, -1, 1, -1, 1, 1, -1, -1, -1, -1, 1, 1, -1, 1, -1, 0.20f, 0.88f, 0.45f},
                // right (+x), gold
                {1, -1, 1, 1, -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, -1, 1, 1, 1, 0.98f, 0.78f, 0.18f},
                // top (+y), violet
                {-1, 1, 1, 1, 1, 1, 1, 1, -1, -1, 1, 1, 1, 1, -1, -1, 1, -1, 0.72f, 0.36f, 0.96f},
                // bottom (-y), royal blue
                {-1, -1, -1, 1, -1, -1, 1, -1, 1, -1, -1, -1, 1, -1, 1, -1, -1, 1, 0.22f, 0.48f, 0.98f},
            };
            float[] out = new float[6 * 6 * 6];
            int p = 0;
            for (float[] f : faces) {
                float r = f[18], g = f[19], b = f[20];
                for (int v = 0; v < 6; v++) {
                    out[p++] = f[v * 3];
                    out[p++] = f[v * 3 + 1];
                    out[p++] = f[v * 3 + 2];
                    out[p++] = r;
                    out[p++] = g;
                    out[p++] = b;
                }
            }
            return out;
        }

        private int compileShader(int type, String src) {
            int s = GLES20.glCreateShader(type);
            GLES20.glShaderSource(s, src);
            GLES20.glCompileShader(s);
            return s;
        }

        @Override
        public void onSurfaceCreated(GL10 unused, EGLConfig config) {
            startMs = SystemClock.uptimeMillis();
            GLES20.glEnable(GLES20.GL_DEPTH_TEST);
            int vs = compileShader(GLES20.GL_VERTEX_SHADER, VS);
            int fs = compileShader(GLES20.GL_FRAGMENT_SHADER, FS);
            program = GLES20.glCreateProgram();
            GLES20.glAttachShader(program, vs);
            GLES20.glAttachShader(program, fs);
            GLES20.glLinkProgram(program);
            uMvpLoc = GLES20.glGetUniformLocation(program, "uMvp");
            uTimeLoc = GLES20.glGetUniformLocation(program, "uTime");
            aPosLoc = GLES20.glGetAttribLocation(program, "aPos");
            aColorLoc = GLES20.glGetAttribLocation(program, "aColor");
            Matrix.setLookAtM(view, 0, 0f, 0f, 5.2f, 0f, 0f, 0f, 0f, 1f, 0f);
            String renderer = GLES20.glGetString(GLES20.GL_RENDERER);
            runOnUiThread(() -> appendGpuInfo(" egl-3d=" + renderer));
        }

        @Override
        public void onSurfaceChanged(GL10 unused, int width, int height) {
            GLES20.glViewport(0, 0, width, height);
            float ratio = (float) width / Math.max(height, 1);
            Matrix.perspectiveM(proj, 0, 45f, ratio, 0.5f, 20f);
        }

        @Override
        public void onDrawFrame(GL10 unused) {
            float t = (SystemClock.uptimeMillis() - startMs) * 0.001f;
            float bgR = 0.08f + 0.04f * (float) Math.sin(t * 1.3);
            float bgG = 0.12f + 0.04f * (float) Math.cos(t * 1.1);
            GLES20.glClearColor(bgR, bgG, 0.22f, 1.0f);
            GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT | GLES20.GL_DEPTH_BUFFER_BIT);

            GLES20.glUseProgram(program);
            GLES20.glUniform1f(uTimeLoc, t);

            // Draw a 3x3 grid of rotating 3D cubes for genuine GPU vertex + fragment work
            vertexBuffer.position(0);
            GLES20.glEnableVertexAttribArray(aPosLoc);
            GLES20.glVertexAttribPointer(aPosLoc, 3, GLES20.GL_FLOAT, false, 24, vertexBuffer);
            vertexBuffer.position(3);
            GLES20.glEnableVertexAttribArray(aColorLoc);
            GLES20.glVertexAttribPointer(aColorLoc, 3, GLES20.GL_FLOAT, false, 24, vertexBuffer);

            for (int row = -1; row <= 1; row++) {
                for (int col = -1; col <= 1; col++) {
                    Matrix.setIdentityM(model, 0);
                    Matrix.translateM(model, 0, col * 1.45f, row * 1.45f, 0f);
                    Matrix.rotateM(model, 0, t * 75f + row * 35f, 1f, 0.6f, 0.2f);
                    Matrix.rotateM(model, 0, t * 55f + col * 40f, 0f, 1f, 0.3f);
                    Matrix.scaleM(model, 0, 0.45f, 0.45f, 0.45f);
                    Matrix.multiplyMM(mv, 0, view, 0, model, 0);
                    Matrix.multiplyMM(mvp, 0, proj, 0, mv, 0);
                    GLES20.glUniformMatrix4fv(uMvpLoc, 1, false, mvp, 0);
                    GLES20.glDrawArrays(GLES20.GL_TRIANGLES, 0, 36);
                }
            }
            GLES20.glDisableVertexAttribArray(aPosLoc);
            GLES20.glDisableVertexAttribArray(aColorLoc);
        }
    }
}
