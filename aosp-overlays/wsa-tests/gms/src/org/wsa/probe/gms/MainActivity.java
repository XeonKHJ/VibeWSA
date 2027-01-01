package org.wsa.probe.gms;

import android.app.Activity;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Bundle;
import android.view.Gravity;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * Minimal third-party-style test APK declaring com.google.android.gms.version metadata
 * and com.google.android.c2dm.permission.RECEIVE so H3 WsaBridge auto-detection can be
 * verified end-to-end without committing any proprietary Google SDK binaries to Git.
 */
public final class MainActivity extends Activity {
    private TextView statusView;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER);
        root.setPadding(48, 48, 48, 48);
        root.setBackgroundColor(Color.parseColor("#111827"));

        TextView title = new TextView(this);
        title.setText("WSA GMS Auto-Detect Probe");
        title.setTextColor(Color.parseColor("#F9FAFB"));
        title.setTextSize(24f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(title);

        statusView = new TextView(this);
        statusView.setTextColor(Color.parseColor("#A7F3D0"));
        statusView.setTextSize(16f);
        statusView.setTypeface(Typeface.MONOSPACE);
        statusView.setPadding(0, 28, 0, 0);
        root.addView(statusView);

        setContentView(root);
        refreshStatus();
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshStatus();
    }

    private void refreshStatus() {
        StringBuilder sb = new StringBuilder();
        sb.append("Package: org.wsa.probe.gms\n");
        sb.append("Meta: com.google.android.gms.version=12451000\n\n");
        for (String pkg : new String[] {
                "com.google.android.gms",
                "com.android.vending",
                "com.google.android.gsf"}) {
            sb.append(pkg).append(": ").append(describePackage(pkg)).append('\n');
        }
        statusView.setText(sb.toString());
    }

    private String describePackage(String pkg) {
        PackageManager pm = getPackageManager();
        try {
            PackageInfo pi = pm.getPackageInfo(pkg, PackageManager.MATCH_DISABLED_COMPONENTS);
            ApplicationInfo ai = pi.applicationInfo;
            boolean enabled = ai != null && ai.enabled;
            return "INSTALLED ver=" + pi.versionName + " (" + pi.getLongVersionCode() + ")"
                    + " enabled=" + enabled;
        } catch (PackageManager.NameNotFoundException e) {
            return "NOT_INSTALLED";
        }
    }
}
