package org.wsa.bridge;

import android.app.ActivityOptions;
import android.app.Notification;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.ComponentName;
import android.content.ContentResolver;
import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.provider.Settings;
import android.service.notification.NotificationListenerService;
import android.service.notification.StatusBarNotification;
import android.util.Log;
import android.view.Display;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.Deque;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Guest NotificationListenerService inside WsaBridge (Protocol v1.10) that streams posted and
 * removed Android app notifications to Windows Native Toast and activates PendingIntents into
 * dedicated zero-copy WSA windows when the user clicks a Windows Toast notification.
 */
public final class WsaNotificationListenerService extends NotificationListenerService {
    private static final String TAG = "WsaBridge";
    private static final int MAX_BUFFERED_EVENTS = 256;
    private static final int MAX_EVENTS_JSON_BYTES = 40 * 1024;

    private static final Object LOCK = new Object();
    private static WsaNotificationListenerService sInstance;
    private static boolean sConnected;
    private static long sNextSeq = 1L;
    private static final Deque<NotificationEvent> EVENTS = new ArrayDeque<>();
    private static final Map<String, StatusBarNotification> ACTIVE = new LinkedHashMap<>();

    private static final class NotificationEvent {
        final long seq;
        final String action; // "posted" | "removed"
        final String key;
        final String packageName;
        final String appLabel;
        final int id;
        final String tag;
        final String title;
        final String text;
        final String subText;
        final long postTimeMs;
        final boolean ongoing;
        final boolean hasContentIntent;

        NotificationEvent(
                long seq,
                String action,
                String key,
                String packageName,
                String appLabel,
                int id,
                String tag,
                String title,
                String text,
                String subText,
                long postTimeMs,
                boolean ongoing,
                boolean hasContentIntent) {
            this.seq = seq;
            this.action = action;
            this.key = key;
            this.packageName = packageName;
            this.appLabel = appLabel;
            this.id = id;
            this.tag = tag;
            this.title = title;
            this.text = text;
            this.subText = subText;
            this.postTimeMs = postTimeMs;
            this.ongoing = ongoing;
            this.hasContentIntent = hasContentIntent;
        }

        JSONObject toJson() throws JSONException {
            return new JSONObject()
                    .put("seq", seq)
                    .put("action", action)
                    .put("key", key)
                    .put("packageName", packageName)
                    .put("appLabel", appLabel)
                    .put("id", id)
                    .put("tag", tag)
                    .put("title", title)
                    .put("text", text)
                    .put("subText", subText)
                    .put("postTimeMs", postTimeMs)
                    .put("ongoing", ongoing)
                    .put("hasContentIntent", hasContentIntent);
        }
    }

    static void ensureEnabled(Context context) {
        ComponentName cn = new ComponentName(context, WsaNotificationListenerService.class);
        try {
            NotificationManager nm = context.getSystemService(NotificationManager.class);
            if (nm != null && !nm.isNotificationListenerAccessGranted(cn)) {
                nm.setNotificationListenerAccessGranted(cn, true);
                Log.i(TAG, "WsaNotificationListenerService granted via NotificationManager");
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "setNotificationListenerAccessGranted warning: " + e.getMessage());
        }
        try {
            ContentResolver cr = context.getContentResolver();
            String flat = cn.flattenToString();
            String shortFlat = cn.flattenToShortString();
            String current =
                    Settings.Secure.getString(cr, Settings.Secure.ENABLED_NOTIFICATION_LISTENERS);
            if (current == null || current.isEmpty()) {
                Settings.Secure.putString(cr, Settings.Secure.ENABLED_NOTIFICATION_LISTENERS, flat);
            } else if (!containsComponent(current, flat, shortFlat)) {
                Settings.Secure.putString(
                        cr, Settings.Secure.ENABLED_NOTIFICATION_LISTENERS, current + ":" + flat);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "ENABLED_NOTIFICATION_LISTENERS update warning: " + e.getMessage());
        }
        try {
            requestRebind(cn);
        } catch (RuntimeException ignored) {
            // System server binds enabled listeners automatically once ready.
        }
    }

    private static boolean containsComponent(String list, String flat, String shortFlat) {
        for (String entry : list.split(":")) {
            if (flat.equals(entry) || shortFlat.equals(entry)) {
                return true;
            }
        }
        return false;
    }

    @Override
    public void onListenerConnected() {
        super.onListenerConnected();
        synchronized (LOCK) {
            sInstance = this;
            sConnected = true;
            ACTIVE.clear();
        }
        Log.i(TAG, "WsaNotificationListenerService connected");
        try {
            StatusBarNotification[] initial = getActiveNotifications();
            if (initial != null) {
                for (StatusBarNotification sbn : initial) {
                    recordPosted(sbn, false);
                }
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "initial getActiveNotifications failed: " + e.getMessage());
        }
    }

    @Override
    public void onListenerDisconnected() {
        synchronized (LOCK) {
            if (sInstance == this) {
                sInstance = null;
            }
            sConnected = false;
        }
        Log.i(TAG, "WsaNotificationListenerService disconnected");
        super.onListenerDisconnected();
    }

    @Override
    public void onNotificationPosted(StatusBarNotification sbn) {
        recordPosted(sbn, true);
    }

    @Override
    public void onNotificationRemoved(StatusBarNotification sbn) {
        if (sbn == null || sbn.getKey() == null) {
            return;
        }
        String key = sbn.getKey();
        String pkg = sbn.getPackageName() == null ? "" : sbn.getPackageName();
        synchronized (LOCK) {
            StatusBarNotification prev = ACTIVE.remove(key);
            if (prev == null) {
                return;
            }
            long seq = sNextSeq++;
            appendEventLocked(
                    new NotificationEvent(
                            seq,
                            "removed",
                            key,
                            pkg,
                            resolveAppLabel(pkg),
                            sbn.getId(),
                            sbn.getTag() == null ? "" : sbn.getTag(),
                            "",
                            "",
                            "",
                            sbn.getPostTime(),
                            false,
                            false));
        }
    }

    private void recordPosted(StatusBarNotification sbn, boolean emitEvent) {
        if (sbn == null || sbn.getNotification() == null || sbn.getKey() == null) {
            return;
        }
        String pkg = sbn.getPackageName();
        if (pkg == null || pkg.isEmpty() || pkg.equals(getPackageName())) {
            return;
        }
        Notification n = sbn.getNotification();
        if ((n.flags & Notification.FLAG_GROUP_SUMMARY) != 0) {
            return;
        }
        Bundle extras = n.extras;
        String title = charSeqToString(extras != null ? extras.getCharSequence(Notification.EXTRA_TITLE) : null);
        CharSequence bigText = extras != null ? extras.getCharSequence(Notification.EXTRA_BIG_TEXT) : null;
        CharSequence stdText = extras != null ? extras.getCharSequence(Notification.EXTRA_TEXT) : null;
        String text = charSeqToString(bigText != null && bigText.length() > 0 ? bigText : stdText);
        String subText = charSeqToString(extras != null ? extras.getCharSequence(Notification.EXTRA_SUB_TEXT) : null);

        if (title.isEmpty() && text.isEmpty()) {
            return;
        }
        // Suppress low-level Android OS background status notifications ("android" / "com.android.systemui")
        // while keeping all real user & preinstalled app notifications.
        if ("android".equals(pkg) || "com.android.systemui".equals(pkg)) {
            return;
        }

        String appLabel = resolveAppLabel(pkg);
        String key = sbn.getKey();
        String tag = sbn.getTag() == null ? "" : sbn.getTag();
        boolean ongoing = sbn.isOngoing();
        boolean hasIntent = n.contentIntent != null;

        synchronized (LOCK) {
            ACTIVE.put(key, sbn);
            if (emitEvent) {
                long seq = sNextSeq++;
                appendEventLocked(
                        new NotificationEvent(
                                seq,
                                "posted",
                                key,
                                pkg,
                                appLabel,
                                sbn.getId(),
                                tag,
                                truncate(title, 256),
                                truncate(text, 1024),
                                truncate(subText, 256),
                                sbn.getPostTime(),
                                ongoing,
                                hasIntent));
            }
        }
    }

    private static void appendEventLocked(NotificationEvent ev) {
        while (EVENTS.size() >= MAX_BUFFERED_EVENTS) {
            EVENTS.removeFirst();
        }
        EVENTS.addLast(ev);
    }

    private String resolveAppLabel(String pkg) {
        try {
            PackageManager pm = getPackageManager();
            ApplicationInfo ai = pm.getApplicationInfo(pkg, 0);
            CharSequence cs = pm.getApplicationLabel(ai);
            if (cs != null && cs.length() > 0) {
                return cs.toString();
            }
        } catch (PackageManager.NameNotFoundException ignored) {
        }
        return pkg;
    }

    private static String charSeqToString(CharSequence cs) {
        return cs == null ? "" : cs.toString().trim();
    }

    private static String truncate(String s, int maxChars) {
        if (s == null || s.length() <= maxChars) {
            return s == null ? "" : s;
        }
        int end = maxChars;
        if (Character.isHighSurrogate(s.charAt(end - 1))) {
            end--;
        }
        return s.substring(0, Math.max(0, end));
    }

    static JSONObject getNotifications(Context context, JSONObject request) throws BridgeError {
        long afterSeq = request.optLong("afterSeq", 0L);
        if (afterSeq < 0L) {
            throw BridgeError.badRequest("afterSeq must be >= 0");
        }
        boolean connected;
        synchronized (LOCK) {
            connected = sConnected;
        }
        if (!connected) {
            ensureEnabled(context);
        }

        JSONArray arr = new JSONArray();
        boolean hasMore = false;
        long latestSeq;
        int activeCount;
        int estimatedBytes = 128;

        synchronized (LOCK) {
            connected = sConnected;
            latestSeq = sNextSeq - 1L;
            activeCount = ACTIVE.size();
            for (NotificationEvent ev : EVENTS) {
                if (ev.seq <= afterSeq) {
                    continue;
                }
                try {
                    JSONObject item = ev.toJson();
                    int itemBytes = item.toString().getBytes(StandardCharsets.UTF_8).length + 2;
                    if (arr.length() > 0 && estimatedBytes + itemBytes > MAX_EVENTS_JSON_BYTES) {
                        hasMore = true;
                        break;
                    }
                    arr.put(item);
                    estimatedBytes += itemBytes;
                } catch (JSONException e) {
                    throw new IllegalStateException(e);
                }
            }
        }

        try {
            return new JSONObject()
                    .put("listenerConnected", connected)
                    .put("latestSeq", latestSeq)
                    .put("activeCount", activeCount)
                    .put("hasMore", hasMore)
                    .put("events", arr);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    static JSONObject handleAction(Context context, JSONObject request) throws BridgeError {
        String action = request.optString("action", "").trim();
        String key = request.optString("key", "").trim();
        int displayId = request.optInt("displayId", Display.DEFAULT_DISPLAY);
        if (key.isEmpty()) {
            throw BridgeError.badRequest("key is required");
        }
        if (!"activate".equals(action) && !"dismiss".equals(action)) {
            throw BridgeError.badRequest("action must be activate or dismiss");
        }

        WsaNotificationListenerService svc;
        StatusBarNotification sbn;
        synchronized (LOCK) {
            svc = sInstance;
            sbn = ACTIVE.get(key);
        }

        if ("dismiss".equals(action)) {
            boolean dismissed = false;
            if (svc != null) {
                try {
                    svc.cancelNotification(key);
                    dismissed = true;
                } catch (RuntimeException e) {
                    Log.w(TAG, "cancelNotification(" + key + ") warning: " + e.getMessage());
                }
            }
            try {
                return new JSONObject()
                        .put("key", key)
                        .put("packageName", sbn != null ? sbn.getPackageName() : "")
                        .put("activated", false)
                        .put("intentSent", false)
                        .put("dismissed", dismissed)
                        .put("autoCancelled", false);
            } catch (JSONException e) {
                throw new IllegalStateException(e);
            }
        }

        // action == "activate"
        String pkg = sbn != null && sbn.getPackageName() != null ? sbn.getPackageName() : "";
        boolean intentSent = false;
        boolean autoCancelled = false;
        if (sbn != null && sbn.getNotification() != null) {
            Notification n = sbn.getNotification();
            PendingIntent pi = n.contentIntent;
            if (pi != null) {
                ActivityOptions opts = ActivityOptions.makeBasic();
                opts.setPendingIntentBackgroundActivityStartMode(
                        ActivityOptions.MODE_BACKGROUND_ACTIVITY_START_ALLOW_ALWAYS);
                if (displayId > Display.DEFAULT_DISPLAY) {
                    opts.setLaunchDisplayId(displayId);
                }
                try {
                    pi.send(context, 0, null, null, null, null, opts.toBundle());
                    intentSent = true;
                } catch (PendingIntent.CanceledException | RuntimeException e) {
                    Log.w(TAG, "PendingIntent.send failed for " + key + ": " + e.getMessage());
                }
            }
            if ((n.flags & Notification.FLAG_AUTO_CANCEL) != 0 && svc != null) {
                try {
                    svc.cancelNotification(key);
                    autoCancelled = true;
                } catch (RuntimeException ignored) {
                }
            }
        }

        try {
            return new JSONObject()
                    .put("key", key)
                    .put("packageName", pkg)
                    .put("activated", sbn != null)
                    .put("intentSent", intentSent)
                    .put("dismissed", false)
                    .put("autoCancelled", autoCancelled);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }
}
