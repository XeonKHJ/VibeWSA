package org.wsa.bridge;

import android.app.ActivityManager;
import android.app.ActivityOptions;
import android.app.ActivityTaskManager;
import android.app.PendingIntent;
import android.content.ActivityNotFoundException;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.RemoteException;
import android.os.SystemClock;
import android.view.Display;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.IOException;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/** Package install, activity launch, input injection, and task removal on behalf of the host. */
final class AppOperations {
    private static final String INSTALL_RESULT_ACTION = "org.wsa.bridge.INSTALL_RESULT.";

    private final Context context;
    private final Handler handler;
    private final InputInjector inputInjector;

    AppOperations(Context context) {
        this.context = context;
        HandlerThread thread = new HandlerThread("wsa-bridge-results");
        thread.start();
        handler = new Handler(thread.getLooper());
        inputInjector = new InputInjector(context);
    }

    /** Result of a successful launch. */
    static final class LaunchResult {
        final int taskId;
        final int displayId;
        final String component;
        final int targetUid;
        final HardwareDisplayWindow displayWindow;

        LaunchResult(int taskId, int displayId, String component, int targetUid,
                HardwareDisplayWindow displayWindow) {
            this.taskId = taskId;
            this.displayId = displayId;
            this.component = component;
            this.targetUid = targetUid;
            this.displayWindow = displayWindow;
        }
    }

    /** An install that is receiving APK bytes from the host. */
    final class PendingInstall {
        final int requestId;
        final String packageName;
        private final long size;
        private final byte[] expectedSha256;
        private final MessageDigest digest;
        private final int sessionId;
        private final PackageInstaller.Session session;
        private OutputStream output;
        private long received;
        private BridgeError failure;

        private PendingInstall(int requestId, String packageName, long size, byte[] expectedSha256)
                throws BridgeError {
            this.requestId = requestId;
            this.packageName = packageName;
            this.size = size;
            this.expectedSha256 = expectedSha256;
            try {
                digest = MessageDigest.getInstance("SHA-256");
            } catch (NoSuchAlgorithmException e) {
                throw new BridgeError("INTERNAL", "SHA-256 unavailable", false);
            }
            PackageInstaller installer = context.getPackageManager().getPackageInstaller();
            PackageInstaller.SessionParams params = new PackageInstaller.SessionParams(
                    PackageInstaller.SessionParams.MODE_FULL_INSTALL);
            params.setAppPackageName(packageName);
            params.setSize(size);
            params.setInstallReason(PackageManager.INSTALL_REASON_USER);
            params.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_NOT_REQUIRED);
            try {
                sessionId = installer.createSession(params);
                session = installer.openSession(sessionId);
                output = session.openWrite("base.apk", 0, size);
            } catch (IOException | RuntimeException e) {
                throw new BridgeError("INSTALL_FAILED", "cannot create install session: " + e, false);
            }
        }

        void write(byte[] data) {
            if (failure != null) {
                return;
            }
            if (received + data.length > size) {
                failure = new BridgeError("INSTALL_FAILED", "received more than the declared size",
                        false);
                return;
            }
            try {
                output.write(data);
            } catch (IOException e) {
                failure = new BridgeError("INSTALL_FAILED", "write failed: " + e.getMessage(), false);
                return;
            }
            digest.update(data);
            received += data.length;
        }

        long commit() throws BridgeError {
            try {
                if (failure != null) {
                    throw failure;
                }
                if (received != size) {
                    throw new BridgeError("INSTALL_FAILED",
                            "received " + received + " of " + size + " bytes", false);
                }
                if (!MessageDigest.isEqual(digest.digest(), expectedSha256)) {
                    throw new BridgeError("INSTALL_FAILED", "sha256 mismatch", false);
                }
                try {
                    session.fsync(output);
                    output.close();
                    output = null;
                } catch (IOException e) {
                    throw new BridgeError("INSTALL_FAILED", "cannot finish APK: " + e, false);
                }
                Intent result = commitAndWait();
                int status = result.getIntExtra(PackageInstaller.EXTRA_STATUS,
                        PackageInstaller.STATUS_FAILURE);
                if (status != PackageInstaller.STATUS_SUCCESS) {
                    throw new BridgeError("INSTALL_FAILED", "PackageInstaller status " + status + ": "
                            + result.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE), false);
                }
                try {
                    PackageInfo info = context.getPackageManager().getPackageInfo(packageName, 0);
                    return info.getLongVersionCode();
                } catch (PackageManager.NameNotFoundException e) {
                    throw new BridgeError("INSTALL_FAILED", "installed package is not visible", false);
                }
            } finally {
                abandon();
            }
        }

        void abandon() {
            if (output != null) {
                try {
                    output.close();
                } catch (IOException ignored) {
                    // The session is abandoned below.
                }
                output = null;
            }
            try {
                session.abandon();
            } catch (RuntimeException ignored) {
                // Already committed or abandoned.
            }
            session.close();
        }

        private Intent commitAndWait() throws BridgeError {
            String action = INSTALL_RESULT_ACTION + sessionId;
            CompletableFuture<Intent> future = new CompletableFuture<>();
            BroadcastReceiver receiver = new BroadcastReceiver() {
                @Override
                public void onReceive(Context ignored, Intent intent) {
                    future.complete(intent);
                }
            };
            context.registerReceiver(receiver, new IntentFilter(action), null, handler,
                    Context.RECEIVER_NOT_EXPORTED);
            try {
                Intent callback = new Intent(action).setPackage(context.getPackageName());
                PendingIntent pending = PendingIntent.getBroadcast(context, sessionId, callback,
                        PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
                session.commit(pending.getIntentSender());
                return future.get(Protocol.INSTALL_COMMIT_TIMEOUT_MS, TimeUnit.MILLISECONDS);
            } catch (TimeoutException e) {
                throw new BridgeError("INSTALL_FAILED", "install did not finish in time", false);
            } catch (InterruptedException | ExecutionException | RuntimeException e) {
                throw new BridgeError("INSTALL_FAILED", "commit failed: " + e, false);
            } finally {
                context.unregisterReceiver(receiver);
            }
        }
    }

    PendingInstall beginInstall(int requestId, String packageName, long size, byte[] sha256)
            throws BridgeError {
        if (packageName.equals(context.getPackageName())) {
            throw new BridgeError("INSTALL_FAILED", "refusing to replace the bridge itself", false);
        }
        return new PendingInstall(requestId, packageName, size, sha256);
    }

    LaunchResult launch(String packageName, String activity) throws BridgeError {
        return launch(0, packageName, activity, null, Collections.emptyMap());
    }

    LaunchResult launch(int windowId, String packageName, String activity,
            HardwareDisplayWindow.DisplaySpec displaySpec, Map<String, String> stringExtras)
            throws BridgeError {
        PackageManager packageManager = context.getPackageManager();
        int targetUid;
        try {
            targetUid = packageManager.getApplicationInfo(packageName, 0).uid;
        } catch (PackageManager.NameNotFoundException e) {
            throw new BridgeError("LAUNCH_FAILED", "package not installed: " + packageName, false);
        }
        Intent intent;
        if (activity == null) {
            intent = packageManager.getLaunchIntentForPackage(packageName);
            if (intent == null) {
                throw new BridgeError("LAUNCH_FAILED", "no launchable activity in " + packageName,
                        false);
            }
        } else {
            String className = activity.startsWith(".") ? packageName + activity : activity;
            ComponentName component = new ComponentName(packageName, className);
            ActivityInfo info;
            try {
                info = packageManager.getActivityInfo(component, 0);
            } catch (PackageManager.NameNotFoundException e) {
                throw new BridgeError("LAUNCH_FAILED", "activity not found: "
                        + component.flattenToShortString(), false);
            }
            if (!info.exported) {
                throw new BridgeError("LAUNCH_FAILED", "activity is not exported: "
                        + component.flattenToShortString(), false);
            }
            intent = new Intent(Intent.ACTION_MAIN).setComponent(component);
        }
        for (Map.Entry<String, String> extra : stringExtras.entrySet()) {
            intent.putExtra(extra.getKey(), extra.getValue());
        }
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        if (displaySpec != null) {
            // Multiple windows of the same package (e.g., C3 MainActivity + LockedActivity)
            // must occupy distinct tasks on their respective hardware displays.
            intent.addFlags(Intent.FLAG_ACTIVITY_MULTIPLE_TASK);
        }
        HardwareDisplayWindow displayWindow = null;
        if (displaySpec != null) {
            displayWindow = new HardwareDisplayWindow(context, windowId, displaySpec);
        }
        int displayId = displayWindow == null ? Display.DEFAULT_DISPLAY : displayWindow.displayId();
        ActivityOptions options = ActivityOptions.makeBasic()
                .setLaunchDisplayId(displayId);
        try {
            context.startActivity(intent, options.toBundle());
        } catch (ActivityNotFoundException | SecurityException e) {
            if (displayWindow != null) {
                displayWindow.close();
            }
            throw new BridgeError("LAUNCH_FAILED", "start failed: " + e.getMessage(), false);
        }
        String component = intent.getComponent().flattenToShortString();
        ActivityManager activityManager = context.getSystemService(ActivityManager.class);
        long deadline = SystemClock.uptimeMillis() + Protocol.LAUNCH_TIMEOUT_MS;
        ActivityManager.RunningTaskInfo hidden = null;
        while (SystemClock.uptimeMillis() < deadline) {
            List<ActivityManager.RunningTaskInfo> tasks = activityManager.getRunningTasks(64);
            for (ActivityManager.RunningTaskInfo task : tasks) {
                ComponentName top = task.topActivity;
                if (top != null && packageName.equals(top.getPackageName())
                        && task.displayId == displayId) {
                    if (task.isVisible || displayWindow != null) {
                        return new LaunchResult(
                                task.taskId, task.displayId, component, targetUid, displayWindow);
                    }
                    if (hidden == null) {
                        hidden = task;
                    }
                }
            }
            SystemClock.sleep(100);
        }
        if (hidden != null) {
            if (displayWindow != null) {
                displayWindow.close();
            }
            throw new BridgeError("LAUNCH_FAILED", "task " + hidden.taskId + " on display "
                    + hidden.displayId + " started but is not visible (sleeping="
                    + hidden.isSleeping + "; keyguard or display off)", false);
        }
        if (displayWindow != null) {
            displayWindow.close();
        }
        throw new BridgeError("LAUNCH_FAILED", "no task appeared for " + component, false);
    }

    void injectInput(org.json.JSONObject request, int displayId, int targetUid, String targetPackage,
            int width, int height, InputInjector.State state, boolean fastPointerMoves)
            throws BridgeError {
        inputInjector.inject(
                request,
                displayId,
                targetUid,
                targetPackage,
                width,
                height,
                state,
                fastPointerMoves);
    }

    void injectFastPointerMove(int displayId, int targetUid, int width, int height,
            float x, float y, float pressure, int metaState, InputInjector.State state) {
        inputInjector.injectFastPointerMove(
                displayId, targetUid, width, height, x, y, pressure, metaState, state);
    }

    void injectFastScroll(int displayId, int targetUid, int width, int height,
            float x, float y, float vScroll, float hScroll, int metaState) {
        inputInjector.injectFastScroll(
                displayId, targetUid, width, height, x, y, vScroll, hScroll, metaState);
    }

    void injectFastTouchMove(int displayId, int targetUid, int width, int height,
            int sourceCode, int pointerCount, int metaState, java.nio.ByteBuffer pointerData,
            InputInjector.State state) {
        inputInjector.injectFastTouchMove(
                displayId,
                targetUid,
                width,
                height,
                sourceCode,
                pointerCount,
                metaState,
                pointerData,
                state);
    }

    JSONArray listLaunchableApps() {
        PackageManager pm = context.getPackageManager();
        Intent launcher = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER);
        List<ResolveInfo> resolved = pm.queryIntentActivities(launcher, PackageManager.MATCH_ALL);
        List<JSONObject> entries = new ArrayList<>();
        Set<String> seen = new HashSet<>();
        String selfPkg = context.getPackageName();
        for (ResolveInfo ri : resolved) {
            if (ri.activityInfo == null || ri.activityInfo.packageName == null) {
                continue;
            }
            String pkg = ri.activityInfo.packageName;
            if (pkg.equals(selfPkg)) {
                continue;
            }
            String act = ri.activityInfo.name == null ? "" : ri.activityInfo.name;
            String key = pkg + "/" + act;
            if (!seen.add(key)) {
                continue;
            }
            CharSequence rawLabel = ri.loadLabel(pm);
            String label = rawLabel != null ? rawLabel.toString() : pkg;
            try {
                entries.add(new JSONObject()
                        .put("packageName", pkg)
                        .put("activity", act)
                        .put("label", label));
            } catch (JSONException ignored) {
                // Skip malformed entry.
            }
        }
        entries.sort(Comparator.comparing(
                (JSONObject o) -> o.optString("label", ""), String.CASE_INSENSITIVE_ORDER)
                .thenComparing(o -> o.optString("packageName", "")));
        JSONArray array = new JSONArray();
        for (JSONObject entry : entries) {
            array.put(entry);
        }
        return array;
    }

    boolean removeTask(int taskId) throws BridgeError {
        try {
            return ActivityTaskManager.getService().removeTask(taskId);
        } catch (RemoteException | SecurityException e) {
            throw new BridgeError("INTERNAL", "removeTask failed: " + e, false);
        }
    }
}
