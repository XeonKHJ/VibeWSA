package org.wsa.probe.nativeprobe;

import android.app.Activity;
import android.graphics.Color;
import android.opengl.GLES20;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.TextView;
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

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);

        gpuSurface = new GLSurfaceView(this);
        gpuSurface.setEGLContextClientVersion(2);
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

        text = new TextView(this);
        int padding = (int) (16 * getResources().getDisplayMetrics().density);
        text.setPadding(padding, padding, padding, padding);
        text.setTextColor(Color.WHITE);
        text.setBackgroundColor(Color.rgb(25, 118, 210));
        text.setText(nativeProbe() + "\n" + nativeGpuProbe());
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
}
