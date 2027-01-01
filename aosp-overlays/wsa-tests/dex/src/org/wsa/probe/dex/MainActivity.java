package org.wsa.probe.dex;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.ViewGroup;
import android.window.OnBackInvokedDispatcher;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;

public class MainActivity extends Activity {
    private static final String TAG = "WsaDexProbe";
    private static final String[] REQUIRED_FEATURES = {
        "android.hardware.audio.output",
        "android.hardware.microphone",
        "android.hardware.camera",
        "android.hardware.camera.any",
        "android.hardware.camera.front"
    };
    private static final String[] UNSUPPORTED_FEATURES = {
        "android.hardware.bluetooth",
        "android.hardware.fingerprint",
        "android.hardware.location",
        "android.hardware.npu",
        "android.hardware.telephony",
        "android.hardware.usb.host",
        "android.hardware.uwb",
        "android.hardware.wifi",
        "android.software.verified_boot",
        "android.software.virtualization_framework"
    };
    private TextView status;
    private TextView releaseMarker;
    private EditText input;
    private Button pointerTarget;
    private final Handler animationHandler = new Handler(Looper.getMainLooper());
    private int animationTick;
    private int releaseRun;
    private boolean networkExpected;
    private Boolean networkPassed;
    private boolean keepOpenOnBack;
    private boolean logTouch;
    private final Runnable animate =
            new Runnable() {
                @Override
                public void run() {
                    if (pointerTarget == null) {
                        return;
                    }
                    pointerTarget.setText("C2 pointer target " + (animationTick++ % 30));
                    animationHandler.postDelayed(this, 33);
                }
            };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int padding = (int) (16 * getResources().getDisplayMetrics().density);
        root.setPadding(padding, padding, padding, padding);
        root.setOnGenericMotionListener(
                (view, event) -> {
                    if (event.getActionMasked() == MotionEvent.ACTION_SCROLL) {
                        float vScroll = event.getAxisValue(MotionEvent.AXIS_VSCROLL);
                        float hScroll = event.getAxisValue(MotionEvent.AXIS_HSCROLL);
                        Log.i(
                                TAG,
                                "F1_SCROLL_OK displayId="
                                        + getDisplay().getDisplayId()
                                        + " vScroll="
                                        + vScroll
                                        + " hScroll="
                                        + hScroll);
                        return true;
                    }
                    return false;
                });

        pointerTarget = new Button(this);
        pointerTarget.setText("C2 pointer target");
        int targetHeight = (int) (64 * getResources().getDisplayMetrics().density);
        pointerTarget.setOnTouchListener(
                (view, event) -> {
                    if (event.getActionMasked() == MotionEvent.ACTION_DOWN) {
                        logPointer();
                        input.requestFocus();
                    }
                    return false;
                });

        input = new EditText(this);
        input.setHint("focus/input isolation probe");
        input.setInputType(InputType.TYPE_CLASS_TEXT);
        input.setOnTouchListener(
                (view, event) -> {
                    if (event.getActionMasked() == MotionEvent.ACTION_DOWN) {
                        logPointer();
                    }
                    return false;
                });
        input.addTextChangedListener(
                new TextWatcher() {
                    @Override
                    public void beforeTextChanged(
                            CharSequence sequence, int start, int count, int after) {}

                    @Override
                    public void onTextChanged(
                            CharSequence sequence, int start, int before, int count) {
                        Log.i(TAG, "C2_TEXT=" + sequence);
                        Log.i(
                                TAG,
                                "C3_TEXT="
                                        + sequence
                                        + " displayId="
                                        + getDisplay().getDisplayId()
                                        + " activity="
                                        + MainActivity.this.getClass().getSimpleName());
                    }

                    @Override
                    public void afterTextChanged(Editable editable) {}
                });

        status = new TextView(this);
        status.setTextIsSelectable(true);

        root.addView(
                pointerTarget,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, targetHeight));
        root.addView(
                input,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(
                status,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));
        releaseMarker = new TextView(this);
        releaseMarker.setTextColor(Color.WHITE);
        int markerHeight = (int) (8 * getResources().getDisplayMetrics().density);
        if ("user".equals(Build.TYPE)) {
            root.addView(
                    releaseMarker,
                    0,
                    new LinearLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT, markerHeight));
        }
        setContentView(root);

        SharedPreferences preferences = getSharedPreferences("probe", Context.MODE_PRIVATE);
        releaseRun = preferences.getInt("run", 0) + 1;
        preferences.edit().putInt("run", releaseRun).apply();
        updateStatus(getResources().getConfiguration(), releaseRun);

        String networkUrl = getIntent().getStringExtra("network_url");
        if (networkUrl != null && !networkUrl.isEmpty()) {
            networkExpected = true;
            networkPassed = false;
            testNetwork(networkUrl);
        }
        keepOpenOnBack =
                "true".equalsIgnoreCase(getIntent().getStringExtra("keep_open_on_back"));
        logTouch =
                "true".equalsIgnoreCase(getIntent().getStringExtra("log_touch"));
        if (keepOpenOnBack) {
            getOnBackInvokedDispatcher()
                    .registerOnBackInvokedCallback(
                            OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                            () ->
                                    Log.i(
                                            TAG,
                                            "F1_BACK_OK displayId="
                                                    + getDisplay().getDisplayId()));
        }
        updateReleaseMarker();
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        if (logTouch && event != null) {
            int count = event.getPointerCount();
            int actionIdx = event.getActionIndex();
            int tool0 = count > 0 ? event.getToolType(0) : MotionEvent.TOOL_TYPE_UNKNOWN;
            float pressure0 = count > 0 ? event.getPressure(0) : 0f;
            float tilt0 = count > 0 ? event.getAxisValue(MotionEvent.AXIS_TILT, 0) : 0f;
            float major0 = count > 0 ? event.getTouchMajor(0) : 0f;
            float span = 0f;
            if (count >= 2) {
                float dx = event.getX(1) - event.getX(0);
                float dy = event.getY(1) - event.getY(0);
                span = (float) Math.hypot(dx, dy);
            }
            Log.i(
                    TAG,
                    "F4_TOUCH activity="
                            + getClass().getSimpleName()
                            + " displayId="
                            + getDisplay().getDisplayId()
                            + " action="
                            + MotionEvent.actionToString(event.getActionMasked())
                            + " actionIndex="
                            + actionIdx
                            + " count="
                            + count
                            + " source=0x"
                            + Integer.toHexString(event.getSource())
                            + " tool0="
                            + tool0
                            + " pressure0="
                            + String.format(java.util.Locale.US, "%.2f", pressure0)
                            + " tilt0="
                            + String.format(java.util.Locale.US, "%.2f", tilt0)
                            + " major0="
                            + String.format(java.util.Locale.US, "%.1f", major0)
                            + " span="
                            + String.format(java.util.Locale.US, "%.1f", span));
        }
        return super.dispatchTouchEvent(event);
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            Log.i(TAG, "F1_BACK_OK displayId=" + getDisplay().getDisplayId());
            if (keepOpenOnBack) {
                return true;
            }
        }
        return super.onKeyDown(keyCode, event);
    }

    @Override
    public void onConfigurationChanged(Configuration configuration) {
        super.onConfigurationChanged(configuration);
        SharedPreferences preferences = getSharedPreferences("probe", Context.MODE_PRIVATE);
        updateStatus(configuration, preferences.getInt("run", 0));
    }

    @Override
    protected void onResume() {
        super.onResume();
        animationHandler.removeCallbacks(animate);
        animationHandler.post(animate);
    }

    @Override
    protected void onPause() {
        animationHandler.removeCallbacks(animate);
        super.onPause();
    }

    private void updateStatus(Configuration configuration, int run) {
        int displayId = getDisplay().getDisplayId();
        int width = getResources().getDisplayMetrics().widthPixels;
        int height = getResources().getDisplayMetrics().heightPixels;
        DisplayMetrics displayMetrics = new DisplayMetrics();
        getDisplay().getRealMetrics(displayMetrics);
        String orientation =
                configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
                        ? "landscape"
                        : "portrait";
        String value =
                "mode="
                        + getClass().getSimpleName()
                        + "\ndisplayId="
                        + displayId
                        + "\nsize="
                        + width
                        + "x"
                        + height
                        + "px\nsizeDp="
                        + configuration.screenWidthDp
                        + "x"
                        + configuration.screenHeightDp
                        + "\ndensityDpi="
                        + getResources().getDisplayMetrics().densityDpi
                        + "\norientation="
                        + orientation
                        + "\nrun="
                        + run
                        + "\nreleaseType="
                        + Build.TYPE
                        + "\ndebuggableApp="
                        + ((getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0)
                        + "\nfeatureAudit="
                        + featureAudit();
        status.setText(value);
        Log.i(TAG, value.replace('\n', ' '));
        Log.i(
                TAG,
                "C3_GEOMETRY displayId="
                        + displayId
                        + " activity="
                        + getClass().getSimpleName()
                        + " width="
                        + width
                        + " height="
                        + height
                        + " displayWidth="
                        + displayMetrics.widthPixels
                        + " displayHeight="
                        + displayMetrics.heightPixels
                        + " densityDpi="
                        + getResources().getDisplayMetrics().densityDpi
                        + " orientation="
                        + orientation);
    }

    private void logPointer() {
        int displayId = getDisplay().getDisplayId();
        Log.i(TAG, "C2_POINTER_OK displayId=" + displayId);
        Log.i(
                TAG,
                "C3_POINTER_OK displayId="
                        + displayId
                        + " activity="
                        + getClass().getSimpleName());
    }

    private void testNetwork(String networkUrl) {
        new Thread(
                        () -> {
                            String result;
                            try {
                                URL url = new URL(networkUrl);
                                HttpURLConnection connection =
                                        (HttpURLConnection) url.openConnection();
                                connection.setConnectTimeout(5000);
                                connection.setReadTimeout(5000);
                                int responseCode = connection.getResponseCode();
                                StringBuilder body = new StringBuilder();
                                try (BufferedReader reader =
                                        new BufferedReader(
                                                new InputStreamReader(
                                                        connection.getInputStream(),
                                                        StandardCharsets.UTF_8))) {
                                    String line;
                                    while ((line = reader.readLine()) != null) {
                                        body.append(line);
                                    }
                                }
                                connection.disconnect();
                                result =
                                        "network-ok code="
                                                + responseCode
                                                + " body="
                                                + body;
                            } catch (Exception exception) {
                                result =
                                        "network-fail "
                                                + exception.getClass().getSimpleName()
                                                + " "
                                                + exception.getMessage();
                            }
                            String finalResult = result;
                            boolean passed =
                                    finalResult.matches(
                                            "^network-ok code=200 body=.*$");
                            runOnUiThread(
                                    () -> {
                                        networkPassed = passed;
                                        status.append("\n" + finalResult);
                                        Log.i(TAG, finalResult);
                                        updateReleaseMarker();
                                    });
                        },
                        "wsa-network-probe")
                .start();
    }

    private String featureAudit() {
        PackageManager packageManager = getPackageManager();
        StringBuilder unexpected = new StringBuilder();
        for (String required : REQUIRED_FEATURES) {
            if (!packageManager.hasSystemFeature(required)) {
                if (unexpected.length() > 0) {
                    unexpected.append(',');
                }
                unexpected.append("missing:").append(required);
            }
        }
        for (String feature : UNSUPPORTED_FEATURES) {
            if (packageManager.hasSystemFeature(feature)) {
                if (unexpected.length() > 0) {
                    unexpected.append(',');
                }
                unexpected.append(feature);
            }
        }
        return unexpected.length() == 0 ? "PASS" : "FAIL:" + unexpected;
    }

    private void updateReleaseMarker() {
        if (releaseMarker == null || releaseRun == 0) {
            return;
        }
        boolean debuggable =
                (getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
        boolean releasePassed =
                "user".equals(Build.TYPE)
                        && !debuggable
                        && "PASS".equals(featureAudit())
                        && (!networkExpected || Boolean.TRUE.equals(networkPassed));
        int markerColor =
                releasePassed
                        ? (releaseRun % 2 == 1 ? Color.rgb(220, 150, 0) : Color.rgb(0, 170, 80))
                        : Color.rgb(180, 0, 0);
        releaseMarker.setBackgroundColor(markerColor);
        if ("user".equals(Build.TYPE)) {
            pointerTarget.setBackgroundColor(markerColor);
        }
        releaseMarker.setText(
                "D1 "
                        + (releasePassed ? "PASS" : "WAIT/FAIL")
                        + " run="
                        + releaseRun
                        + " network="
                        + (networkExpected
                                ? (Boolean.TRUE.equals(networkPassed) ? "PASS" : "WAIT/FAIL")
                                : "SKIP"));
    }
}
