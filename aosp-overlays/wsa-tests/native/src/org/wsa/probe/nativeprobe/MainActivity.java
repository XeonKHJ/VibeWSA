package org.wsa.probe.nativeprobe;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.widget.TextView;

public final class MainActivity extends Activity {
    static {
        System.loadLibrary("wsa_native_probe");
    }

    private static native String nativeProbe();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        TextView text = new TextView(this);
        int padding = (int) (16 * getResources().getDisplayMetrics().density);
        text.setPadding(padding, padding, padding, padding);
        text.setTextColor(Color.WHITE);
        text.setBackgroundColor(Color.rgb(25, 118, 210));
        text.setText(nativeProbe());
        setContentView(text);
    }
}
