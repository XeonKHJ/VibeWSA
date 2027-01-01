package org.wsa.bridge;

import android.app.ActivityManager;
import android.app.ActivityOptions;
import android.app.ActivityTaskManager;
import android.app.PendingIntent;
import android.content.ActivityNotFoundException;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.content.pm.parsing.ApkLite;
import android.content.pm.parsing.ApkLiteParseUtils;
import android.content.pm.parsing.result.ParseResult;
import android.content.pm.parsing.result.ParseTypeImpl;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.RemoteException;
import android.os.SystemClock;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.VmSocketAddress;
import android.util.Log;
import android.view.Display;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketException;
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

/** Package install, activity launch, input injection, scoped proxy tunnel, and task removal. */
final class AppOperations {
    private static final String TAG = "WsaBridge";
    private static final String INSTALL_RESULT_ACTION = "org.wsa.bridge.INSTALL_RESULT.";
    private static final String UNINSTALL_RESULT_ACTION = "org.wsa.bridge.UNINSTALL_RESULT.";
    private final java.util.concurrent.atomic.AtomicInteger uninstallSeq =
            new java.util.concurrent.atomic.AtomicInteger(1);

    private final Context context;
    private final Handler handler;
    private final InputInjector inputInjector;
    private final ClipboardController clipboardController;
    private final SharedFolderController sharedFolderController;
    private final GmsGovernor gmsGovernor;
    private final Object proxyLock = new Object();
    private ProxyTunnel proxyTunnel;

    AppOperations(Context context) {
        this.context = context;
        HandlerThread thread = new HandlerThread("wsa-bridge-results");
        thread.start();
        handler = new Handler(thread.getLooper());
        inputInjector = new InputInjector(context);
        clipboardController = new ClipboardController(context);
        sharedFolderController = new SharedFolderController(context);
        gmsGovernor = new GmsGovernor(context);
    }

    GmsGovernor gmsGovernor() {
        return gmsGovernor;
    }

    JSONObject getGmsStatus(JSONObject request) {
        return gmsGovernor.getStatus(request);
    }

    JSONObject setGmsControl(JSONObject request) throws BridgeError {
        return gmsGovernor.handleControl(request);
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

    /** Result of a committed APK install (Protocol v1.10 returns auto-detected packageName & label). */
    static final class InstallResult {
        final String packageName;
        final long versionCode;
        final String label;

        InstallResult(String packageName, long versionCode, String label) {
            this.packageName = packageName;
            this.versionCode = versionCode;
            this.label = label;
        }
    }

    /** An install that is receiving APK bytes from the host. */
    final class PendingInstall {
        final int requestId;
        private String packageName; // non-empty when caller specified it; "" when auto-detecting (v1.10+)
        private final long size;
        private final byte[] expectedSha256;
        private final MessageDigest digest;
        private int sessionId = -1;
        private PackageInstaller.Session session;
        private File stagedTempApk;
        private OutputStream output;
        private long received;
        private BridgeError failure;

        private PendingInstall(int requestId, String packageName, long size, byte[] expectedSha256)
                throws BridgeError {
            this.requestId = requestId;
            this.packageName = packageName == null ? "" : packageName;
            this.size = size;
            this.expectedSha256 = expectedSha256;
            try {
                digest = MessageDigest.getInstance("SHA-256");
            } catch (NoSuchAlgorithmException e) {
                throw new BridgeError("INTERNAL", "SHA-256 unavailable", false);
            }
            if (this.packageName.isEmpty()) {
                try {
                    File cacheDir = context.getCacheDir();
                    if (!cacheDir.exists() && !cacheDir.mkdirs()) {
                        throw new IOException("cannot create cacheDir");
                    }
                    stagedTempApk = new File(cacheDir, "wsa_install_" + requestId + ".apk");
                    output = new FileOutputStream(stagedTempApk, false);
                } catch (IOException | RuntimeException e) {
                    throw new BridgeError("INSTALL_FAILED", "cannot stage APK: " + e, false);
                }
            } else {
                openInstallerSession(this.packageName);
            }
        }

        private void openInstallerSession(String targetPkg) throws BridgeError {
            PackageInstaller installer = context.getPackageManager().getPackageInstaller();
            PackageInstaller.SessionParams params = new PackageInstaller.SessionParams(
                    PackageInstaller.SessionParams.MODE_FULL_INSTALL);
            params.setAppPackageName(targetPkg);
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

        InstallResult commit() throws BridgeError {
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
                if (stagedTempApk != null) {
                    try {
                        output.flush();
                        output.close();
                        output = null;
                    } catch (IOException e) {
                        throw new BridgeError("INSTALL_FAILED", "cannot flush staged APK: " + e, false);
                    }
                    ParseResult<ApkLite> parsed = ApkLiteParseUtils.parseApkLite(
                            ParseTypeImpl.forDefaultParsing().reset(), stagedTempApk, 0);
                    if (parsed.isError() || parsed.getResult() == null) {
                        throw new BridgeError("INSTALL_FAILED",
                                "invalid APK manifest: " + parsed.getErrorMessage(), false);
                    }
                    String parsedPkg = parsed.getResult().getPackageName();
                    if (parsedPkg == null || parsedPkg.isEmpty()) {
                        throw new BridgeError("INSTALL_FAILED", "APK manifest missing package name", false);
                    }
                    if (parsedPkg.equals(context.getPackageName())) {
                        throw new BridgeError("INSTALL_FAILED", "refusing to replace the bridge itself", false);
                    }
                    this.packageName = parsedPkg;
                    openInstallerSession(parsedPkg);
                    try (InputStream in = new FileInputStream(stagedTempApk)) {
                        byte[] buf = new byte[128 * 1024];
                        int n;
                        while ((n = in.read(buf)) > 0) {
                            output.write(buf, 0, n);
                        }
                        session.fsync(output);
                        output.close();
                        output = null;
                    } catch (IOException e) {
                        throw new BridgeError("INSTALL_FAILED", "cannot write session APK: " + e, false);
                    }
                } else {
                    try {
                        session.fsync(output);
                        output.close();
                        output = null;
                    } catch (IOException e) {
                        throw new BridgeError("INSTALL_FAILED", "cannot finish APK: " + e, false);
                    }
                }
                Intent result = commitAndWait();
                int status = result.getIntExtra(PackageInstaller.EXTRA_STATUS,
                        PackageInstaller.STATUS_FAILURE);
                if (status != PackageInstaller.STATUS_SUCCESS) {
                    throw new BridgeError("INSTALL_FAILED", "PackageInstaller status " + status + ": "
                            + result.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE), false);
                }
                try {
                    PackageManager pm = context.getPackageManager();
                    PackageInfo info = pm.getPackageInfo(packageName, 0);
                    String label = packageName;
                    if (info.applicationInfo != null) {
                        CharSequence cs = pm.getApplicationLabel(info.applicationInfo);
                        if (cs != null && cs.length() > 0) {
                            label = cs.toString();
                        }
                    }
                    return new InstallResult(packageName, info.getLongVersionCode(), label);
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
            if (session != null) {
                try {
                    session.abandon();
                } catch (RuntimeException ignored) {
                    // Already committed or abandoned.
                }
                session.close();
                session = null;
            }
            if (stagedTempApk != null) {
                //noinspection ResultOfMethodCallIgnored
                stagedTempApk.delete();
                stagedTempApk = null;
            }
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
        if (packageName != null && !packageName.isEmpty()
                && packageName.equals(context.getPackageName())) {
            throw new BridgeError("INSTALL_FAILED", "refusing to replace the bridge itself", false);
        }
        return new PendingInstall(requestId, packageName, size, sha256);
    }

    JSONObject uninstallApp(String packageName) throws BridgeError {
        if (packageName.equals(context.getPackageName())) {
            throw new BridgeError("UNINSTALL_FAILED", "refusing to uninstall the bridge itself", false);
        }
        PackageManager pm = context.getPackageManager();
        ApplicationInfo appInfo;
        try {
            appInfo = pm.getApplicationInfo(packageName, 0);
        } catch (PackageManager.NameNotFoundException e) {
            throw new BridgeError("PACKAGE_NOT_FOUND", "package not installed: " + packageName, false);
        }
        boolean isSystem = (appInfo.flags & ApplicationInfo.FLAG_SYSTEM) != 0
                && (appInfo.flags & ApplicationInfo.FLAG_UPDATED_SYSTEM_APP) == 0;
        if (isSystem) {
            throw new BridgeError("UNINSTALL_FAILED",
                    "refusing to uninstall built-in system package: " + packageName, false);
        }

        int seqId = uninstallSeq.getAndIncrement();
        String action = UNINSTALL_RESULT_ACTION + seqId;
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
            PendingIntent pending = PendingIntent.getBroadcast(context, seqId, callback,
                    PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
            pm.getPackageInstaller().uninstall(packageName, pending.getIntentSender());
            Intent result = future.get(60_000, TimeUnit.MILLISECONDS);
            int status = result.getIntExtra(PackageInstaller.EXTRA_STATUS,
                    PackageInstaller.STATUS_FAILURE);
            if (status != PackageInstaller.STATUS_SUCCESS) {
                throw new BridgeError("UNINSTALL_FAILED", "PackageInstaller uninstall status "
                        + status + ": " + result.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE),
                        false);
            }
            return new JSONObject()
                    .put("packageName", packageName)
                    .put("uninstalled", true);
        } catch (TimeoutException e) {
            throw new BridgeError("UNINSTALL_FAILED", "uninstall timed out", false);
        } catch (InterruptedException | ExecutionException | JSONException | RuntimeException e) {
            throw new BridgeError("UNINSTALL_FAILED", "uninstall failed: " + e, false);
        } finally {
            context.unregisterReceiver(receiver);
        }
    }

    byte[] getAppIconPng(JSONObject request) throws BridgeError {
        String packageName = TaskController.packageName(request);
        String activity = request.optString("activity", "").trim();
        int size = request.optInt("size", 128);
        if (size < 32 || size > 256) {
            throw BridgeError.badRequest("icon size must be 32..256");
        }
        PackageManager pm = context.getPackageManager();
        Drawable drawable = null;
        if (!activity.isEmpty()) {
            String cls = activity.startsWith(".") ? packageName + activity : activity;
            try {
                ActivityInfo ai = pm.getActivityInfo(
                        new ComponentName(packageName, cls),
                        PackageManager.MATCH_DISABLED_COMPONENTS);
                drawable = ai.loadIcon(pm);
            } catch (PackageManager.NameNotFoundException ignored) {
            }
        }
        if (drawable == null) {
            try {
                ApplicationInfo ai = pm.getApplicationInfo(
                        packageName, PackageManager.MATCH_DISABLED_COMPONENTS);
                drawable = ai.loadIcon(pm);
            } catch (PackageManager.NameNotFoundException e) {
                throw new BridgeError("PACKAGE_NOT_FOUND", "package not installed: " + packageName, false);
            }
        }
        Bitmap bmp = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888);
        Canvas canvas = new Canvas(bmp);
        drawable.setBounds(0, 0, size, size);
        drawable.draw(canvas);
        ByteArrayOutputStream out = new ByteArrayOutputStream(8192);
        if (!bmp.compress(Bitmap.CompressFormat.PNG, 100, out)) {
            bmp.recycle();
            throw new BridgeError("INTERNAL", "PNG compression failed", false);
        }
        bmp.recycle();
        byte[] png = out.toByteArray();
        if (png.length == 0 || png.length > Protocol.MAX_DATA) {
            throw new BridgeError("INTERNAL", "encoded icon size invalid: " + png.length, false);
        }
        return png;
    }

    JSONObject getNotifications(JSONObject request) throws BridgeError {
        return WsaNotificationListenerService.getNotifications(context, request);
    }

    JSONObject notificationAction(JSONObject request) throws BridgeError {
        return WsaNotificationListenerService.handleAction(context, request);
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

    void injectFastGamepad(int displayId, int targetUid, int controllerId,
            float axisX, float axisY, float axisZ, float axisRz,
            float axisLTrigger, float axisRTrigger, float axisHatX, float axisHatY) {
        inputInjector.injectFastGamepad(
                displayId,
                targetUid,
                controllerId,
                axisX,
                axisY,
                axisZ,
                axisRz,
                axisLTrigger,
                axisRTrigger,
                axisHatX,
                axisHatY);
    }

    boolean isCameraSupported() {
        return context.getPackageManager().hasSystemFeature(PackageManager.FEATURE_CAMERA_ANY);
    }

    JSONArray listHwVideoDecoders() {
        JSONArray out = new JSONArray();
        // Parse /vendor/etc/media_codecs.xml directly so wsa_bridge_app does not invoke
        // MediaCodecList -> mediaserver_service (media.player), avoiding unnecessary SELinux AVC denials.
        java.io.File xmlFile = new java.io.File("/vendor/etc/media_codecs.xml");
        if (!xmlFile.isFile()) {
            return out;
        }
        try (java.io.BufferedReader br = new java.io.BufferedReader(
                new java.io.FileReader(xmlFile, java.nio.charset.StandardCharsets.UTF_8))) {
            java.util.regex.Pattern pat =
                    java.util.regex.Pattern.compile("name=\"(c2\\.wsa\\.[^\"]+)\"");
            java.util.LinkedHashSet<String> seen = new java.util.LinkedHashSet<>();
            String line;
            while ((line = br.readLine()) != null) {
                java.util.regex.Matcher m = pat.matcher(line);
                while (m.find()) {
                    seen.add(m.group(1));
                }
            }
            for (String name : seen) {
                out.put(name);
            }
        } catch (java.io.IOException ignored) {
        }
        return out;
    }

    JSONArray listLaunchableApps(int protocolMinor) {
        PackageManager pm = context.getPackageManager();
        Intent launcher = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER);
        List<ResolveInfo> resolved = new ArrayList<>(
                pm.queryIntentActivities(launcher, PackageManager.MATCH_ALL));
        // Keep Google Play Store visible in Launcher/Start Menu even while Stage 2 disabled (0 RAM)
        // so clicking its shortcut transparently re-enables GMS via GmsGovernor.onWindowOpening().
        if (gmsGovernor.isPackageInstalled(GmsGovernor.PKG_VENDING)) {
            Intent vendingLauncher = new Intent(Intent.ACTION_MAIN)
                    .addCategory(Intent.CATEGORY_LAUNCHER)
                    .setPackage(GmsGovernor.PKG_VENDING);
            resolved.addAll(pm.queryIntentActivities(
                    vendingLauncher,
                    PackageManager.MATCH_ALL | PackageManager.MATCH_DISABLED_COMPONENTS));
        }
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
            long versionCode = 0L;
            boolean isSystem = false;
            try {
                PackageInfo pi = pm.getPackageInfo(
                        pkg, PackageManager.MATCH_DISABLED_COMPONENTS);
                versionCode = pi.getLongVersionCode();
                if (pi.applicationInfo != null) {
                    isSystem = (pi.applicationInfo.flags & ApplicationInfo.FLAG_SYSTEM) != 0
                            && (pi.applicationInfo.flags & ApplicationInfo.FLAG_UPDATED_SYSTEM_APP) == 0;
                }
            } catch (PackageManager.NameNotFoundException ignored) {
            }
            try {
                JSONObject item = new JSONObject()
                        .put("packageName", pkg)
                        .put("activity", act)
                        .put("label", label)
                        .put("versionCode", versionCode)
                        .put("isSystem", isSystem);
                if (protocolMinor >= 11) {
                    GmsGovernor.DetectionResult det = gmsGovernor.inspectPackage(pkg);
                    item.put("detectedRequiresGms", det.detectedRequiresGms)
                            .put("gmsPolicy", det.policy)
                            .put("effectiveRequiresGms", det.effectiveRequiresGms);
                }
                entries.add(item);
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

    JSONObject getClipboard(JSONObject request) throws BridgeError {
        return clipboardController.getClipboard(request);
    }

    JSONObject setClipboard(JSONObject request) throws BridgeError {
        return clipboardController.setClipboard(request);
    }

    JSONObject sharedList(JSONObject request) throws BridgeError {
        return sharedFolderController.list(request);
    }

    SharedFolderController.PendingPut sharedBeginPut(
            int requestId, JSONObject request, JSONObject[] immediateDirOut) throws BridgeError {
        return sharedFolderController.beginPut(requestId, request, immediateDirOut);
    }

    byte[] sharedGetChunk(JSONObject request) throws BridgeError {
        return sharedFolderController.getChunk(request);
    }

    JSONObject sharedDelete(JSONObject request) throws BridgeError {
        return sharedFolderController.delete(request);
    }

    /**
     * Protocol v1.8 SetNetworkConfig: synchronizes host HTTP proxy into Android's global proxy.
     * When useVsockTunnel=true, listens strictly on guest loopback 127.0.0.1:18080 and bridges
     * each connection over AF_VSOCK(CID=2, port=22357) to wsa-daemon's allowlisted forwarder.
     */
    JSONObject setNetworkConfig(JSONObject request) throws BridgeError {
        JSONObject proxyObj = request.optJSONObject("httpProxy");
        boolean enabled = proxyObj != null && proxyObj.optBoolean("enabled", false);
        boolean useVsock = proxyObj != null && proxyObj.optBoolean("useVsockTunnel", false);
        String host = proxyObj != null ? proxyObj.optString("host", "").trim() : "";
        int port = proxyObj != null ? proxyObj.optInt("port", 0) : 0;
        String exclusions = proxyObj != null ? proxyObj.optString("exclusionList", "").trim() : "";

        ContentResolver resolver = context.getContentResolver();
        String appliedProxy = "";
        int tunnelPort = 0;

        synchronized (proxyLock) {
            if (!enabled) {
                stopProxyTunnelLocked();
                // Writing ":0" triggers ConnectivityService ProxyTracker.loadDeprecatedGlobalHttpProxy()
                // to call setGlobalProxy(empty) -> clears mGlobalProxy and broadcasts PROXY_CHANGE_ACTION.
                Settings.Global.putString(resolver, Settings.Global.HTTP_PROXY, ":0");
                Settings.Global.putString(resolver, Settings.Global.GLOBAL_HTTP_PROXY_HOST, "");
                Settings.Global.putInt(resolver, Settings.Global.GLOBAL_HTTP_PROXY_PORT, 0);
                Settings.Global.putString(
                        resolver, Settings.Global.GLOBAL_HTTP_PROXY_EXCLUSION_LIST, "");
                Log.i(TAG, "SetNetworkConfig: cleared global HTTP proxy");
            } else if (useVsock) {
                tunnelPort = ensureProxyTunnelLocked();
                appliedProxy = "127.0.0.1:" + tunnelPort;
                Settings.Global.putString(resolver, Settings.Global.HTTP_PROXY, appliedProxy);
                if (!exclusions.isEmpty()) {
                    Settings.Global.putString(
                            resolver, Settings.Global.GLOBAL_HTTP_PROXY_EXCLUSION_LIST, exclusions);
                }
                Log.i(TAG, "SetNetworkConfig: enabled scoped vsock proxy at " + appliedProxy
                        + " -> AF_VSOCK CID=2 port=" + Protocol.PROXY_VSOCK_PORT);
            } else {
                if (host.isEmpty() || port <= 0 || port > 65535) {
                    throw BridgeError.badRequest(
                            "httpProxy requires valid host and port (1..65535) when enabled");
                }
                stopProxyTunnelLocked();
                appliedProxy = host + ":" + port;
                Settings.Global.putString(resolver, Settings.Global.HTTP_PROXY, appliedProxy);
                if (!exclusions.isEmpty()) {
                    Settings.Global.putString(
                            resolver, Settings.Global.GLOBAL_HTTP_PROXY_EXCLUSION_LIST, exclusions);
                }
                Log.i(TAG, "SetNetworkConfig: enabled direct HTTP proxy " + appliedProxy);
            }
        }

        try {
            return new JSONObject()
                    .put("httpProxyEnabled", enabled)
                    .put("appliedProxy", appliedProxy)
                    .put("tunnelPort", tunnelPort);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    void clearProxyTunnelQuietly() {
        synchronized (proxyLock) {
            stopProxyTunnelLocked();
            try {
                ContentResolver resolver = context.getContentResolver();
                Settings.Global.putString(resolver, Settings.Global.HTTP_PROXY, ":0");
            } catch (RuntimeException ignored) {
                // Best-effort cleanup on disconnect.
            }
        }
    }

    private int ensureProxyTunnelLocked() throws BridgeError {
        if (proxyTunnel != null && proxyTunnel.isAlive()) {
            return proxyTunnel.localPort();
        }
        stopProxyTunnelLocked();
        try {
            proxyTunnel = new ProxyTunnel(Protocol.LOCAL_PROXY_PORT, Protocol.PROXY_VSOCK_PORT);
            proxyTunnel.start();
            return proxyTunnel.localPort();
        } catch (IOException e) {
            throw new BridgeError("INTERNAL", "cannot start proxy tunnel: " + e.getMessage(), false);
        }
    }

    private void stopProxyTunnelLocked() {
        if (proxyTunnel != null) {
            proxyTunnel.close();
            proxyTunnel = null;
        }
    }

    /** Loopback-only guest TCP server forwarding connections to host AF_VSOCK port 22357. */
    private static final class ProxyTunnel {
        private final ServerSocket serverSocket;
        private final int vsockPort;
        private volatile boolean closed;

        ProxyTunnel(int preferredPort, int vsockPort) throws IOException {
            this.vsockPort = vsockPort;
            InetAddress ipv4Loopback = InetAddress.getByAddress(new byte[] {127, 0, 0, 1});
            ServerSocket bound;
            try {
                bound = new ServerSocket(preferredPort, 32, ipv4Loopback);
            } catch (IOException e) {
                bound = new ServerSocket(0, 32, ipv4Loopback);
            }
            this.serverSocket = bound;
        }

        int localPort() {
            return serverSocket.getLocalPort();
        }

        boolean isAlive() {
            return !closed && !serverSocket.isClosed();
        }

        void start() {
            Thread accept = new Thread(this::acceptLoop, "wsa-proxy-tunnel-accept");
            accept.setDaemon(true);
            accept.start();
        }

        void close() {
            closed = true;
            try {
                serverSocket.close();
            } catch (IOException ignored) {
                // Closing listener.
            }
        }

        private void acceptLoop() {
            while (!closed) {
                Socket client;
                try {
                    client = serverSocket.accept();
                } catch (IOException e) {
                    if (!closed) {
                        Log.w(TAG, "proxy tunnel accept stopped: " + e.getMessage());
                    }
                    return;
                }
                Thread worker = new Thread(() -> bridgeClient(client), "wsa-proxy-tunnel-conn");
                worker.setDaemon(true);
                worker.start();
            }
        }

        private void bridgeClient(Socket client) {
            FileDescriptor vsockFd = null;
            try {
                client.setTcpNoDelay(true);
                vsockFd = Os.socket(
                        OsConstants.AF_VSOCK,
                        OsConstants.SOCK_STREAM | OsConstants.SOCK_CLOEXEC,
                        0);
                Os.connect(vsockFd, new VmSocketAddress(vsockPort, OsConstants.VMADDR_CID_HOST));

                final FileDescriptor fdRef = vsockFd;
                final InputStream tcpIn = client.getInputStream();
                final OutputStream tcpOut = client.getOutputStream();

                Thread up = new Thread(() -> {
                    byte[] buf = new byte[16 * 1024];
                    try {
                        int n;
                        while ((n = tcpIn.read(buf)) > 0) {
                            int off = 0;
                            while (off < n) {
                                int wrote;
                                try {
                                    wrote = Os.write(fdRef, buf, off, n - off);
                                } catch (ErrnoException e) {
                                    if (e.errno == OsConstants.EINTR) {
                                        continue;
                                    }
                                    return;
                                }
                                if (wrote <= 0) {
                                    return;
                                }
                                off += wrote;
                            }
                        }
                    } catch (IOException ignored) {
                        // Peer closed.
                    } finally {
                        try {
                            Os.shutdown(fdRef, OsConstants.SHUT_WR);
                        } catch (ErrnoException ignored) {
                        }
                    }
                }, "wsa-proxy-up");
                up.setDaemon(true);
                up.start();

                byte[] downBuf = new byte[16 * 1024];
                while (true) {
                    int n;
                    try {
                        n = Os.read(fdRef, downBuf, 0, downBuf.length);
                    } catch (ErrnoException e) {
                        if (e.errno == OsConstants.EINTR) {
                            continue;
                        }
                        throw e;
                    }
                    if (n <= 0) {
                        break;
                    }
                    tcpOut.write(downBuf, 0, n);
                    tcpOut.flush();
                }
                try {
                    client.shutdownOutput();
                } catch (IOException ignored) {
                }
                try {
                    up.join(2000);
                } catch (InterruptedException ignored) {
                    Thread.currentThread().interrupt();
                }
            } catch (ErrnoException | IOException e) {
                Log.w(TAG, "proxy tunnel bridge ended: " + e.getMessage());
            } finally {
                try {
                    client.close();
                } catch (IOException ignored) {
                }
                if (vsockFd != null) {
                    try {
                        Os.close(vsockFd);
                    } catch (ErrnoException ignored) {
                    }
                }
            }
        }
    }
}
