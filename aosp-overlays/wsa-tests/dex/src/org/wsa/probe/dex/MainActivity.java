package org.wsa.probe.dex;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.MotionEvent;
import android.view.ViewGroup;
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
    private TextView status;
    private EditText input;
    private Button pointerTarget;
    private final Handler animationHandler = new Handler(Looper.getMainLooper());
    private int animationTick;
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
        setContentView(root);

        SharedPreferences preferences = getSharedPreferences("probe", Context.MODE_PRIVATE);
        int run = preferences.getInt("run", 0) + 1;
        preferences.edit().putInt("run", run).apply();
        updateStatus(getResources().getConfiguration(), run);

        String networkUrl = getIntent().getStringExtra("network_url");
        if (networkUrl != null && !networkUrl.isEmpty()) {
            testNetwork(networkUrl);
        }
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
                        + run;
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
                            runOnUiThread(
                                    () -> {
                                        status.append("\n" + finalResult);
                                        Log.i(TAG, finalResult);
                                    });
                        },
                        "wsa-network-probe")
                .start();
    }
}
