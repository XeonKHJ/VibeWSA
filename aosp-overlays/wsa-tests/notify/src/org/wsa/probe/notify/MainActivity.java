package org.wsa.probe.notify;

import android.Manifest;
import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.Locale;

/**
 * Interactive G3 Desktop Integration & Notification Bridge Probe:
 *   - Standalone installable/uninstallable user APK with custom multi-color vector icon
 *   - Posts real Android notifications with PendingIntent deep-link payloads
 *   - Updates prominent on-screen banner when opened or re-focused via Windows Toast click
 */
public class MainActivity extends Activity {
    private static final String TAG = "WsaNotifyProbe";
    private static final String CHANNEL_ID = "wsa_g3_alerts";
    private static final int REQ_POST_NOTIF = 2001;

    private NotificationManager notificationManager;
    private TextView deepLinkBanner;
    private TextView statusView;
    private Button btnPostAlpha;
    private Button btnPostBeta;
    private Button btnCancelAll;

    private int postedCount = 0;
    private String lastPayload = "NONE";
    private String lastPostedInfo = "none";
    private Runnable pendingAfterPermission;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        notificationManager = getSystemService(NotificationManager.class);
        ensureChannel();

        float density = getResources().getDisplayMetrics().density;
        int pad = (int) (14 * density);
        int btnHeight = (int) (46 * density);
        int gap = (int) (8 * density);

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(Color.rgb(245, 247, 252));

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(pad, pad, pad, pad);
        root.setBackgroundColor(Color.rgb(245, 247, 252));

        TextView title = new TextView(this);
        title.setText("WSA Desktop & Notification Probe (G3 / v1.10)");
        title.setTextSize(17.5f);
        title.setTextColor(Color.rgb(20, 36, 72));
        root.addView(
                title,
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        deepLinkBanner = new TextView(this);
        deepLinkBanner.setTextSize(14.5f);
        deepLinkBanner.setPadding(pad, pad, pad, pad);
        LinearLayout.LayoutParams bannerLp =
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        bannerLp.topMargin = gap;
        bannerLp.bottomMargin = gap;
        root.addView(deepLinkBanner, bannerLp);

        btnPostAlpha =
                addActionButton(
                        root,
                        "1. Post Notification #1 (Alpha Deep-Link)",
                        btnHeight,
                        gap,
                        v ->
                                postWithPermission(
                                        101,
                                        "WSA Alert Alpha",
                                        "Click Windows Toast to open Alpha deep-link",
                                        "ALPHA_DEEP_LINK_OK"));

        btnPostBeta =
                addActionButton(
                        root,
                        "2. Post Notification #2 (Beta In-Window)",
                        btnHeight,
                        gap,
                        v ->
                                postWithPermission(
                                        102,
                                        "WSA Alert Beta",
                                        "Click Windows Toast to route into existing window",
                                        "BETA_EXISTING_WINDOW_OK"));

        btnCancelAll =
                addActionButton(
                        root,
                        "3. Cancel All App Notifications",
                        btnHeight,
                        gap,
                        v -> cancelAllNotifications());

        statusView = new TextView(this);
        statusView.setTextSize(13f);
        statusView.setTextColor(Color.rgb(28, 38, 54));
        statusView.setBackgroundColor(Color.WHITE);
        statusView.setPadding(pad, pad, pad, pad);
        LinearLayout.LayoutParams statusLp =
                new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        statusLp.topMargin = gap;
        root.addView(statusView, statusLp);

        scroll.addView(
                root,
                new ViewGroup.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        setContentView(scroll);
        scroll.addOnLayoutChangeListener(
                (v, l, t, r, b, ol, ot, or, ob) -> {
                    if ((r - l) != (or - ol) || (b - t) != (ob - ot)) {
                        root.post(this::logButtonCoordinates);
                    }
                });
        root.post(this::logButtonCoordinates);

        consumeIntent(getIntent());
        refreshUi();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        consumeIntent(intent);
        refreshUi();
    }

    private void ensureChannel() {
        if (notificationManager == null) {
            return;
        }
        NotificationChannel ch =
                new NotificationChannel(
                        CHANNEL_ID, "WSA Desktop Alerts", NotificationManager.IMPORTANCE_HIGH);
        ch.setDescription("Mirrored to Windows 11 Native Toast notifications");
        notificationManager.createNotificationChannel(ch);
    }

    private Button addActionButton(
            LinearLayout parent,
            String label,
            int heightPx,
            int gapPx,
            View.OnClickListener listener) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setGravity(Gravity.CENTER);
        b.setText(label);
        b.setOnClickListener(listener);
        LinearLayout.LayoutParams lp =
                new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, heightPx);
        lp.topMargin = gapPx / 2;
        lp.bottomMargin = gapPx / 2;
        parent.addView(b, lp);
        return b;
    }

    private void logButtonCoordinates() {
        logViewCenter("btn_post_alpha", btnPostAlpha);
        logViewCenter("btn_post_beta", btnPostBeta);
        logViewCenter("btn_cancel_all", btnCancelAll);
    }

    private void logViewCenter(String name, View v) {
        if (v == null) {
            return;
        }
        int[] loc = new int[2];
        v.getLocationOnScreen(loc);
        int cx = loc[0] + v.getWidth() / 2;
        int cy = loc[1] + v.getHeight() / 2;
        Log.i(
                TAG,
                String.format(
                        Locale.US,
                        "G3_BTN name=%s cx=%d cy=%d w=%d h=%d",
                        name,
                        cx,
                        cy,
                        v.getWidth(),
                        v.getHeight()));
    }

    private int currentDisplayId() {
        return getDisplay() != null ? getDisplay().getDisplayId() : 0;
    }

    private void consumeIntent(Intent intent) {
        if (intent == null) {
            return;
        }
        String payload = intent.getStringExtra("notif_payload");
        if (payload != null && !payload.isEmpty()) {
            lastPayload = payload;
            Log.i(TAG, "G3_DEEP_LINK_RECEIVED payload=" + payload + " displayId=" + currentDisplayId());
        }
        String autoPost = intent.getStringExtra("auto_post");
        if ("alpha".equalsIgnoreCase(autoPost)) {
            postWithPermission(
                    101,
                    "WSA Alert Alpha",
                    "Click Windows Toast to open Alpha deep-link",
                    "ALPHA_DEEP_LINK_OK");
        } else if ("beta".equalsIgnoreCase(autoPost)) {
            postWithPermission(
                    102,
                    "WSA Alert Beta",
                    "Click Windows Toast to route into existing window",
                    "BETA_EXISTING_WINDOW_OK");
        }
    }

    private void postWithPermission(int id, String title, String body, String payload) {
        Runnable action = () -> doPostNotification(id, title, body, payload);
        if (Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                        != PackageManager.PERMISSION_GRANTED) {
            pendingAfterPermission = action;
            Log.i(TAG, "G3_REQUEST_POST_NOTIFICATIONS");
            requestPermissions(
                    new String[] {Manifest.permission.POST_NOTIFICATIONS}, REQ_POST_NOTIF);
            return;
        }
        action.run();
    }

    @Override
    public void onRequestPermissionsResult(
            int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_POST_NOTIF) {
            boolean granted =
                    grantResults != null
                            && grantResults.length > 0
                            && grantResults[0] == PackageManager.PERMISSION_GRANTED;
            Log.i(TAG, "G3_POST_NOTIFICATIONS_RESULT granted=" + granted);
            Runnable pending = pendingAfterPermission;
            pendingAfterPermission = null;
            if (granted && pending != null) {
                pending.run();
            } else {
                refreshUi();
            }
        }
    }

    private void doPostNotification(int id, String title, String body, String payload) {
        if (notificationManager == null) {
            return;
        }
        Intent clickIntent = new Intent(this, MainActivity.class);
        clickIntent.setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        clickIntent.putExtra("notif_payload", payload);
        PendingIntent pi =
                PendingIntent.getActivity(
                        this,
                        id,
                        clickIntent,
                        PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);

        Notification n =
                new Notification.Builder(this, CHANNEL_ID)
                        .setSmallIcon(android.R.drawable.ic_dialog_info)
                        .setContentTitle(title)
                        .setContentText(body)
                        .setContentIntent(pi)
                        .setAutoCancel(true)
                        .build();

        notificationManager.notify("g3_" + id, id, n);
        postedCount++;
        lastPostedInfo = id + ":" + title + " (" + payload + ")";
        Log.i(
                TAG,
                String.format(
                        Locale.US,
                        "G3_NOTIF_POSTED id=%d title=%s payload=%s count=%d",
                        id,
                        title,
                        payload,
                        postedCount));
        refreshUi();
    }

    private void cancelAllNotifications() {
        if (notificationManager != null) {
            notificationManager.cancelAll();
        }
        lastPostedInfo = "cancelled all";
        Log.i(TAG, "G3_NOTIF_CANCEL_ALL");
        refreshUi();
    }

    private void refreshUi() {
        boolean hasPerm =
                Build.VERSION.SDK_INT < 33
                        || checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                                == PackageManager.PERMISSION_GRANTED;
        boolean activated = !"NONE".equals(lastPayload);
        deepLinkBanner.setBackgroundColor(
                activated ? Color.rgb(212, 245, 223) : Color.rgb(228, 234, 246));
        deepLinkBanner.setTextColor(
                activated ? Color.rgb(14, 98, 45) : Color.rgb(44, 58, 84));
        deepLinkBanner.setText("Notification Click Deep-Link: " + lastPayload);

        String summary =
                String.format(
                        Locale.US,
                        "package=%s | displayId=%d\n"
                                + "notifPerm=%s | postedCount=%d\n"
                                + "lastPosted=%s\n"
                                + "deepLink=%s",
                        getPackageName(),
                        currentDisplayId(),
                        hasPerm,
                        postedCount,
                        lastPostedInfo,
                        lastPayload);
        statusView.setText(summary);
        Log.i(TAG, "G3_STATUS " + summary.replace('\n', ' '));
    }
}
