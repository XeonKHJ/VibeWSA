package org.wsa.bridge;

import android.app.ActivityManager;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.RemoteException;
import android.os.SystemClock;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.FileReader;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;

/**
 * H3 Optional GMS Governor:
 * - Auto-detects whether installed apps require Google Play Services (GMS) via manifest metadata,
 *   requested permissions, shared libraries, and Google package identity;
 * - Persists per-app 3-state overrides (auto | force_on | force_off) and idle stage timers;
 * - Tracks active GMS-requiring window reference count;
 * - Two-stage progressive memory governance when GMS refcount drops to 0:
 *     Stage 1 (~30s default): cgroup v2 freezer (sticky) + process_madvise(MADV_PAGEOUT) to zram0
 *                             for < 100 ms warm resume;
 *     Stage 2 (~300s default): forceStop + pm disable-user --user 0 (0 processes, 0 guest RAM).
 */
final class GmsGovernor {
    private static final String TAG = "WsaBridge";

    static final String PKG_GMS = "com.google.android.gms";
    static final String PKG_VENDING = "com.android.vending";
    static final String PKG_GSF = "com.google.android.gsf";
    static final String PKG_GSF_LOGIN = "com.google.android.gsf.login";
    static final String PKG_PARTNER_SETUP = "com.google.android.partnersetup";

    private static final List<String> GOVERNED_GMS_PACKAGES = Collections.unmodifiableList(
            Arrays.asList(
                    PKG_GMS,
                    PKG_VENDING,
                    PKG_GSF,
                    PKG_GSF_LOGIN,
                    PKG_PARTNER_SETUP));

    static final String POLICY_AUTO = "auto";
    static final String POLICY_FORCE_ON = "force_on";
    static final String POLICY_FORCE_OFF = "force_off";

    static final String STATE_NOT_INSTALLED = "not_installed";
    static final String STATE_DISABLED = "disabled";
    static final String STATE_FROZEN = "frozen";
    static final String STATE_ACTIVE = "active";

    private static final String PREFS_NAME = "wsa_gms_governor";
    private static final String PREF_PREFIX_POLICY = "policy:";
    private static final String PREF_STAGE1_DELAY = "stage1_freeze_delay_sec";
    private static final String PREF_STAGE2_DELAY = "stage2_disable_delay_sec";

    private static final int DEFAULT_STAGE1_DELAY_SEC = 30;
    private static final int DEFAULT_STAGE2_DELAY_SEC = 300;

    private static final int ACTION_QUERY = 0;
    private static final int ACTION_FREEZE = 1;
    private static final int ACTION_UNFREEZE = 2;
    private static final int ACTION_COMPACT = 3;

    static final class DetectionResult {
        final boolean detectedRequiresGms;
        final String detectReason;
        final String policy;
        final boolean effectiveRequiresGms;

        DetectionResult(boolean detectedRequiresGms, String detectReason, String policy) {
            this.detectedRequiresGms = detectedRequiresGms;
            this.detectReason = detectReason;
            this.policy = policy;
            if (POLICY_FORCE_ON.equals(policy)) {
                this.effectiveRequiresGms = true;
            } else if (POLICY_FORCE_OFF.equals(policy)) {
                this.effectiveRequiresGms = false;
            } else {
                this.effectiveRequiresGms = detectedRequiresGms;
            }
        }
    }

    private final Context context;
    private final SharedPreferences prefs;
    private final Handler timerHandler;
    private final Object lock = new Object();

    // Active windowId -> packageName for windows whose effectiveRequiresGms == true.
    private final Map<Integer, String> activeGmsWindows = new LinkedHashMap<>();

    private String state = STATE_NOT_INSTALLED;
    private boolean manualHold = false;
    private double lastResumeLatencyMs = 0.0;
    private int stage1FreezeDelaySec = DEFAULT_STAGE1_DELAY_SEC;
    private int stage2DisableDelaySec = DEFAULT_STAGE2_DELAY_SEC;
    private Runnable pendingStage1Task;
    private Runnable pendingStage2Task;

    GmsGovernor(Context context) {
        this.context = context.getApplicationContext();
        this.prefs = this.context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
        HandlerThread ht = new HandlerThread("wsa-gms-governor");
        ht.start();
        this.timerHandler = new Handler(ht.getLooper());

        this.stage1FreezeDelaySec = clamp(
                prefs.getInt(PREF_STAGE1_DELAY, DEFAULT_STAGE1_DELAY_SEC), 1, 3600);
        this.stage2DisableDelaySec = clamp(
                prefs.getInt(PREF_STAGE2_DELAY, DEFAULT_STAGE2_DELAY_SEC),
                this.stage1FreezeDelaySec + 1,
                86400);

        initializeOnBoot();
    }

    private static int clamp(int v, int lo, int hi) {
        return Math.max(lo, Math.min(hi, v));
    }

    private void initializeOnBoot() {
        synchronized (lock) {
            if (!isGmsInstalled()) {
                state = STATE_NOT_INSTALLED;
                return;
            }
            // Start cleanly in Stage 2 disabled state (0 processes, 0 RAM) until a GMS-requiring
            // app opens or the user explicitly enables GMS.
            if (activeGmsWindows.isEmpty()) {
                disableGmsLocked();
                Log.i(TAG, "GmsGovernor initialized: GMS installed, enforced initial disabled (0 RAM)");
            } else {
                state = STATE_ACTIVE;
            }
        }
    }

    boolean isGmsInstalled() {
        return isPackageInstalled(PKG_GMS) || isPackageInstalled(PKG_VENDING);
    }

    boolean isPackageInstalled(String pkg) {
        try {
            context.getPackageManager().getPackageInfo(
                    pkg, PackageManager.MATCH_DISABLED_COMPONENTS | PackageManager.MATCH_UNINSTALLED_PACKAGES);
            return true;
        } catch (PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    private List<String> installedGmsPackages() {
        List<String> out = new ArrayList<>();
        for (String pkg : GOVERNED_GMS_PACKAGES) {
            if (isPackageInstalled(pkg)) {
                out.add(pkg);
            }
        }
        return out;
    }

    String currentState() {
        synchronized (lock) {
            if (!isGmsInstalled()) {
                state = STATE_NOT_INSTALLED;
                return state;
            }
            return state;
        }
    }

    String getPolicy(String packageName) {
        if (packageName == null || packageName.isEmpty()) {
            return POLICY_AUTO;
        }
        String raw = prefs.getString(PREF_PREFIX_POLICY + packageName, POLICY_AUTO);
        if (POLICY_FORCE_ON.equals(raw) || POLICY_FORCE_OFF.equals(raw)) {
            return raw;
        }
        return POLICY_AUTO;
    }

    Map<String, String> getAllPolicies() {
        Map<String, String> result = new TreeMap<>();
        for (Map.Entry<String, ?> e : prefs.getAll().entrySet()) {
            if (e.getKey() != null && e.getKey().startsWith(PREF_PREFIX_POLICY)
                    && e.getValue() instanceof String) {
                String pkg = e.getKey().substring(PREF_PREFIX_POLICY.length());
                String val = (String) e.getValue();
                if (POLICY_FORCE_ON.equals(val) || POLICY_FORCE_OFF.equals(val)) {
                    result.put(pkg, val);
                }
            }
        }
        return result;
    }

    DetectionResult inspectPackage(String packageName) {
        String policy = getPolicy(packageName);
        if (packageName == null || packageName.isEmpty()) {
            return new DetectionResult(false, "none", policy);
        }
        // 1. Core Play Store / Google Play Services / Google first-party apps
        if (PKG_VENDING.equals(packageName)
                || PKG_GMS.equals(packageName)
                || PKG_GSF.equals(packageName)
                || PKG_GSF_LOGIN.equals(packageName)
                || PKG_PARTNER_SETUP.equals(packageName)
                || packageName.startsWith("com.google.android.")) {
            return new DetectionResult(true, "google-package", policy);
        }

        PackageManager pm = context.getPackageManager();
        try {
            PackageInfo pi = pm.getPackageInfo(
                    packageName,
                    PackageManager.GET_META_DATA
                            | PackageManager.GET_PERMISSIONS
                            | PackageManager.MATCH_DISABLED_COMPONENTS);
            ApplicationInfo ai = pi.applicationInfo;
            if (ai != null) {
                // 2. Manifest <meta-data> markers (GMS SDK, Firebase, Google Maps API key)
                Bundle meta = ai.metaData;
                if (meta != null) {
                    if (meta.containsKey("com.google.android.gms.version")) {
                        return new DetectionResult(true, "meta-data:com.google.android.gms.version", policy);
                    }
                    if (meta.containsKey("com.google.android.geo.API_KEY")
                            || meta.containsKey("com.google.android.maps.v2.API_KEY")) {
                        return new DetectionResult(true, "meta-data:google-maps-api", policy);
                    }
                    for (String k : meta.keySet()) {
                        if (k != null && (k.startsWith("com.google.firebase.")
                                || k.startsWith("com.google.android.gms."))) {
                            return new DetectionResult(true, "meta-data:" + k, policy);
                        }
                    }
                }
                // 3. Shared libraries (<uses-library>)
                if (ai.sharedLibraryFiles != null) {
                    for (String lib : ai.sharedLibraryFiles) {
                        if (lib != null && (lib.contains("com.google.android.gms")
                                || lib.contains("com.google.android.maps"))) {
                            return new DetectionResult(true, "uses-library:" + lib, policy);
                        }
                    }
                }
            }
            // 4. Requested GMS / C2DM / Vending permissions
            if (pi.requestedPermissions != null) {
                for (String perm : pi.requestedPermissions) {
                    if (perm == null) continue;
                    if (perm.startsWith("com.google.android.c2dm.")
                            || perm.startsWith("com.google.android.gms.")
                            || perm.startsWith("com.google.android.finsky.")
                            || perm.startsWith("com.android.vending.")) {
                        return new DetectionResult(true, "permission:" + perm, policy);
                    }
                }
            }
        } catch (PackageManager.NameNotFoundException | RuntimeException ignored) {
        }
        return new DetectionResult(false, "none", policy);
    }

    /**
     * Called by TaskController immediately BEFORE launching an Activity in a host window.
     * Automatically wakes GMS from frozen (< 100 ms) or disabled state when required.
     */
    void onWindowOpening(int windowId, String packageName) {
        synchronized (lock) {
            if (!isGmsInstalled()) {
                state = STATE_NOT_INSTALLED;
                return;
            }
            DetectionResult det = inspectPackage(packageName);
            if (!det.effectiveRequiresGms) {
                return;
            }
            cancelIdleTimersLocked();
            manualHold = false;
            activeGmsWindows.put(windowId, packageName);
            Log.i(TAG, "GmsGovernor: window " + windowId + " (" + packageName
                    + ") requires GMS (reason=" + det.detectReason + ", policy=" + det.policy
                    + ", refcount=" + activeGmsWindows.size() + ", curState=" + state + ")");
            if (STATE_FROZEN.equals(state)) {
                unfreezeGmsLocked();
            } else if (STATE_DISABLED.equals(state)) {
                enableGmsLocked();
            }
        }
    }

    /** Called by TaskController when a window closes or a bridge session disconnects. */
    void onWindowClosed(int windowId) {
        synchronized (lock) {
            String removed = activeGmsWindows.remove(windowId);
            if (removed == null || !isGmsInstalled()) {
                return;
            }
            Log.i(TAG, "GmsGovernor: GMS window " + windowId + " (" + removed
                    + ") closed; remaining refcount=" + activeGmsWindows.size());
            if (activeGmsWindows.isEmpty() && !manualHold && STATE_ACTIVE.equals(state)) {
                scheduleIdleTransitionsLocked();
            }
        }
    }

    JSONObject getStatus(JSONObject request) {
        boolean includeApps = request != null && request.optBoolean("includeApps", false);
        String singlePkg = request != null ? request.optString("packageName", "").trim() : "";

        synchronized (lock) {
            boolean installed = isGmsInstalled();
            if (!installed) {
                state = STATE_NOT_INSTALLED;
            }
            List<String> pkgs = installedGmsPackages();
            JSONArray pkgArr = new JSONArray();
            long totalProcCount = 0;
            long totalFrozenCount = 0;
            long totalRssKb = 0;
            long totalSwapKb = 0;
            long gmsPrimaryPid = 0;
            boolean freezerSupported = false;

            PackageManager pm = context.getPackageManager();
            for (String pkg : pkgs) {
                boolean enabled = false;
                try {
                    int setting = pm.getApplicationEnabledSetting(pkg);
                    enabled = (setting == PackageManager.COMPONENT_ENABLED_STATE_DEFAULT
                            || setting == PackageManager.COMPONENT_ENABLED_STATE_ENABLED);
                } catch (IllegalArgumentException ignored) {
                }
                long[] stats = callManageFreeze(pkg, ACTION_QUERY);
                long pCount = stats[0];
                long fCount = stats[1];
                long rssKb = stats[2];
                long swapKb = stats[3];
                long pid = stats[4];
                if (stats[5] != 0L) {
                    freezerSupported = true;
                }
                totalProcCount += pCount;
                totalFrozenCount += fCount;
                totalRssKb += rssKb;
                totalSwapKb += swapKb;
                if (PKG_GMS.equals(pkg) && pid > 0) {
                    gmsPrimaryPid = pid;
                } else if (gmsPrimaryPid == 0 && pid > 0) {
                    gmsPrimaryPid = pid;
                }
                try {
                    pkgArr.put(new JSONObject()
                            .put("packageName", pkg)
                            .put("installed", true)
                            .put("enabled", enabled)
                            .put("procCount", pCount)
                            .put("frozenCount", fCount)
                            .put("primaryPid", pid)
                            .put("rssKb", rssKb)
                            .put("swapKb", swapKb));
                } catch (JSONException e) {
                    throw new IllegalStateException(e);
                }
            }
            if (pkgs.isEmpty()) {
                long[] probe = callManageFreeze(PKG_GMS, ACTION_QUERY);
                freezerSupported = (probe[5] != 0L);
            }

            long[] zramKb = readSwapMemInfoKb();
            JSONArray activePkgs = new JSONArray();
            Set<String> uniqActive = new LinkedHashSet<>(activeGmsWindows.values());
            for (String p : uniqActive) {
                activePkgs.put(p);
            }

            JSONObject policiesObj = new JSONObject();
            try {
                for (Map.Entry<String, String> pe : getAllPolicies().entrySet()) {
                    policiesObj.put(pe.getKey(), pe.getValue());
                }
                JSONObject out = new JSONObject()
                        .put("gmsInstalled", installed)
                        .put("gmsState", state)
                        .put("manualHold", manualHold)
                        .put("activeGmsRefCount", activeGmsWindows.size())
                        .put("activeGmsPackages", activePkgs)
                        .put("gmsPackages", pkgArr)
                        .put("gmsPid", gmsPrimaryPid)
                        .put("gmsProcCount", totalProcCount)
                        .put("gmsFrozenCount", totalFrozenCount)
                        .put("gmsRssKb", totalRssKb)
                        .put("gmsSwapKb", totalSwapKb)
                        .put("freezerSupported", freezerSupported)
                        .put("zramTotalKb", zramKb[0])
                        .put("zramUsedKb", zramKb[1])
                        .put("lastResumeLatencyMs", Math.round(lastResumeLatencyMs * 100.0) / 100.0)
                        .put("stage1FreezeDelaySec", stage1FreezeDelaySec)
                        .put("stage2DisableDelaySec", stage2DisableDelaySec)
                        .put("policies", policiesObj);

                if (!singlePkg.isEmpty()) {
                    DetectionResult det = inspectPackage(singlePkg);
                    out.put("inspectedPackage", new JSONObject()
                            .put("packageName", singlePkg)
                            .put("detectedRequiresGms", det.detectedRequiresGms)
                            .put("detectReason", det.detectReason)
                            .put("policy", det.policy)
                            .put("effectiveRequiresGms", det.effectiveRequiresGms));
                }

                if (includeApps) {
                    out.put("apps", buildAppDetectionArray());
                }
                return out;
            } catch (JSONException e) {
                throw new IllegalStateException(e);
            }
        }
    }

    JSONObject handleControl(JSONObject request) throws BridgeError {
        if (request == null) {
            throw BridgeError.badRequest("SetGmsControl requires a JSON object");
        }
        synchronized (lock) {
            // Phase A: validate ALL candidate fields with zero state mutation first.
            boolean timersChanged = false;
            int nextS1 = stage1FreezeDelaySec;
            int nextS2 = stage2DisableDelaySec;
            boolean hasS1 = request.has("stage1FreezeDelaySec");
            boolean hasS2 = request.has("stage2DisableDelaySec");
            if (hasS1) {
                int s1 = request.optInt("stage1FreezeDelaySec", -1);
                if (s1 < 1 || s1 > 3600) {
                    throw BridgeError.badRequest("stage1FreezeDelaySec must be 1..3600");
                }
                nextS1 = s1;
                timersChanged = true;
            }
            if (hasS2) {
                int s2 = request.optInt("stage2DisableDelaySec", -1);
                if (s2 < 2 || s2 > 86400) {
                    throw BridgeError.badRequest("stage2DisableDelaySec must be 2..86400");
                }
                nextS2 = s2;
                timersChanged = true;
            } else if (hasS1 && nextS2 <= nextS1) {
                nextS2 = nextS1 + 1;
            }
            if (timersChanged && nextS2 <= nextS1) {
                throw BridgeError.badRequest(
                        "stage2DisableDelaySec must be greater than stage1FreezeDelaySec");
            }

            String policyPkg = null;
            String policyVal = null;
            if (request.has("packageName") || request.has("policy")) {
                policyPkg = TaskController.packageName(request);
                policyVal = request.optString("policy", "").trim().toLowerCase(Locale.ROOT);
                if (!POLICY_AUTO.equals(policyVal) && !POLICY_FORCE_ON.equals(policyVal)
                        && !POLICY_FORCE_OFF.equals(policyVal)) {
                    throw BridgeError.badRequest("policy must be auto, force_on, or force_off");
                }
            }

            String action = "";
            if (request.has("action") && !request.isNull("action")) {
                action = request.optString("action", "").trim().toLowerCase(Locale.ROOT);
                if (!action.isEmpty() && !"query".equals(action)) {
                    switch (action) {
                        case "enable":
                        case "unfreeze":
                        case "freeze":
                        case "disable":
                        case "auto":
                            break;
                        default:
                            throw BridgeError.badRequest(
                                    "unknown GMS control action: " + action
                                            + " (expected enable|freeze|unfreeze|disable|auto|query)");
                    }
                    if (!isGmsInstalled()) {
                        throw new BridgeError("PACKAGE_NOT_FOUND",
                                "GMS addon is not installed in guest", false);
                    }
                }
            }

            // Phase B: all fields validated — commit atomically.
            if (timersChanged || policyPkg != null) {
                SharedPreferences.Editor editor = prefs.edit();
                if (timersChanged) {
                    stage1FreezeDelaySec = nextS1;
                    stage2DisableDelaySec = nextS2;
                    editor.putInt(PREF_STAGE1_DELAY, stage1FreezeDelaySec)
                            .putInt(PREF_STAGE2_DELAY, stage2DisableDelaySec);
                }
                if (policyPkg != null) {
                    if (POLICY_AUTO.equals(policyVal)) {
                        editor.remove(PREF_PREFIX_POLICY + policyPkg);
                    } else {
                        editor.putString(PREF_PREFIX_POLICY + policyPkg, policyVal);
                    }
                    Log.i(TAG, "GmsGovernor: set per-app policy " + policyPkg + " -> " + policyVal);
                }
                editor.apply();
            }

            if (!action.isEmpty() && !"query".equals(action)) {
                switch (action) {
                    case "enable":
                        cancelIdleTimersLocked();
                        manualHold = true;
                        if (STATE_FROZEN.equals(state)) {
                            unfreezeGmsLocked();
                        } else {
                            enableGmsLocked();
                        }
                        break;
                    case "unfreeze":
                        cancelIdleTimersLocked();
                        if (STATE_FROZEN.equals(state)) {
                            unfreezeGmsLocked();
                        } else if (STATE_DISABLED.equals(state)) {
                            enableGmsLocked();
                        }
                        if (activeGmsWindows.isEmpty() && !manualHold) {
                            scheduleIdleTransitionsLocked();
                        }
                        break;
                    case "freeze":
                        cancelIdleTimersLocked();
                        manualHold = true;
                        freezeAndSwapOutGmsLocked();
                        break;
                    case "disable":
                        cancelIdleTimersLocked();
                        manualHold = false;
                        disableGmsLocked();
                        break;
                    case "auto":
                        cancelIdleTimersLocked();
                        manualHold = false;
                        if (!activeGmsWindows.isEmpty()) {
                            if (STATE_FROZEN.equals(state)) {
                                unfreezeGmsLocked();
                            } else if (STATE_DISABLED.equals(state)) {
                                enableGmsLocked();
                            }
                        } else if (STATE_ACTIVE.equals(state)) {
                            scheduleIdleTransitionsLocked();
                        }
                        break;
                    default:
                        break;
                }
            }
            return getStatus(request);
        }
    }

    private void enableGmsLocked() {
        PackageManager pm = context.getPackageManager();
        for (String pkg : installedGmsPackages()) {
            try {
                pm.setApplicationEnabledSetting(
                        pkg, PackageManager.COMPONENT_ENABLED_STATE_ENABLED, 0);
            } catch (RuntimeException e) {
                Log.w(TAG, "GmsGovernor: enable " + pkg + " failed: " + e.getMessage());
            }
        }
        state = STATE_ACTIVE;
        Log.i(TAG, "GmsGovernor: GMS enabled -> active");
    }

    private void freezeAndSwapOutGmsLocked() {
        List<String> pkgs = installedGmsPackages();
        if (STATE_DISABLED.equals(state)) {
            return;
        }
        // Step 1a: synchronously sticky-freeze all running GMS processes via cgroup v2 freezer.
        long totalRunning = 0;
        for (String pkg : pkgs) {
            long[] st = callManageFreeze(pkg, ACTION_FREEZE);
            totalRunning += st[0];
        }
        if (totalRunning > 0) {
            // Re-pass once in case a sibling process spawned while freezing the first package.
            for (String pkg : pkgs) {
                callManageFreeze(pkg, ACTION_FREEZE);
            }
            // Step 1b: synchronously execute full MADV_PAGEOUT compaction into zram0 while frozen
            // so anonymous & file pages swap out and cannot be re-faulted back into RSS.
            for (String pkg : pkgs) {
                callManageFreeze(pkg, ACTION_COMPACT);
            }
        }
        state = STATE_FROZEN;
        Log.i(TAG, "GmsGovernor: Stage 1 complete -> frozen + MADV_PAGEOUT compacted");
    }

    private void unfreezeGmsLocked() {
        List<String> pkgs = installedGmsPackages();
        long t0Ns = SystemClock.elapsedRealtimeNanos();
        for (String pkg : pkgs) {
            callManageFreeze(pkg, ACTION_UNFREEZE);
        }
        long elapsedNs = SystemClock.elapsedRealtimeNanos() - t0Ns;
        lastResumeLatencyMs = elapsedNs / 1_000_000.0;
        state = STATE_ACTIVE;
        Log.i(TAG, String.format(Locale.US,
                "GmsGovernor: warm resume unfrozen in %.2f ms -> active", lastResumeLatencyMs));
    }

    private void disableGmsLocked() {
        List<String> pkgs = installedGmsPackages();
        // Unfreeze first so forceStopPackage cleanly terminates processes without waiting on freezer.
        for (String pkg : pkgs) {
            callManageFreeze(pkg, ACTION_UNFREEZE);
        }
        ActivityManager am = context.getSystemService(ActivityManager.class);
        PackageManager pm = context.getPackageManager();
        for (String pkg : pkgs) {
            try {
                pm.setApplicationEnabledSetting(
                        pkg, PackageManager.COMPONENT_ENABLED_STATE_DISABLED_USER, 0);
            } catch (RuntimeException e) {
                Log.w(TAG, "GmsGovernor: disable " + pkg + " failed: " + e.getMessage());
            }
            if (am != null) {
                try {
                    am.forceStopPackage(pkg);
                } catch (RuntimeException e) {
                    Log.w(TAG, "GmsGovernor: forceStop " + pkg + " failed: " + e.getMessage());
                }
            }
        }
        // Brief settle so killed processes disappear from LRU before reporting 0 proc / 0 RSS.
        SystemClock.sleep(200);
        state = STATE_DISABLED;
        Log.i(TAG, "GmsGovernor: Stage 2 complete -> disabled (0 processes, 0 RAM)");
    }

    private void cancelIdleTimersLocked() {
        if (pendingStage1Task != null) {
            timerHandler.removeCallbacks(pendingStage1Task);
            pendingStage1Task = null;
        }
        if (pendingStage2Task != null) {
            timerHandler.removeCallbacks(pendingStage2Task);
            pendingStage2Task = null;
        }
    }

    private void scheduleIdleTransitionsLocked() {
        cancelIdleTimersLocked();
        final long s1Ms = stage1FreezeDelaySec * 1000L;
        final long s2Ms = stage2DisableDelaySec * 1000L;

        pendingStage1Task = () -> {
            synchronized (lock) {
                pendingStage1Task = null;
                if (!isGmsInstalled() || !activeGmsWindows.isEmpty() || manualHold
                        || !STATE_ACTIVE.equals(state)) {
                    return;
                }
                freezeAndSwapOutGmsLocked();
            }
        };
        pendingStage2Task = () -> {
            synchronized (lock) {
                pendingStage2Task = null;
                if (!isGmsInstalled() || !activeGmsWindows.isEmpty() || manualHold
                        || STATE_DISABLED.equals(state)) {
                    return;
                }
                disableGmsLocked();
            }
        };
        timerHandler.postDelayed(pendingStage1Task, s1Ms);
        timerHandler.postDelayed(pendingStage2Task, s2Ms);
        Log.i(TAG, "GmsGovernor: scheduled Stage 1 freeze in " + stage1FreezeDelaySec
                + "s and Stage 2 disable in " + stage2DisableDelaySec + "s");
    }

    private long[] callManageFreeze(String packageName, int action) {
        try {
            long[] res = ActivityManager.getService().wsaManagePackageFreeze(packageName, 0, action);
            if (res != null && res.length >= 6) {
                return res;
            }
        } catch (RemoteException | RuntimeException e) {
            Log.w(TAG, "wsaManagePackageFreeze(" + packageName + ", " + action + ") failed: "
                    + e.getMessage());
        }
        return new long[] {0L, 0L, 0L, 0L, 0L, 0L};
    }

    private JSONArray buildAppDetectionArray() {
        PackageManager pm = context.getPackageManager();
        android.content.Intent launcher =
                new android.content.Intent(android.content.Intent.ACTION_MAIN)
                        .addCategory(android.content.Intent.CATEGORY_LAUNCHER);
        List<android.content.pm.ResolveInfo> resolved = pm.queryIntentActivities(
                launcher,
                PackageManager.MATCH_ALL | PackageManager.MATCH_DISABLED_COMPONENTS);
        Map<String, DetectionResult> byPkg = new TreeMap<>();
        String selfPkg = context.getPackageName();
        for (android.content.pm.ResolveInfo ri : resolved) {
            if (ri.activityInfo == null || ri.activityInfo.packageName == null) continue;
            String pkg = ri.activityInfo.packageName;
            if (pkg.equals(selfPkg) || byPkg.containsKey(pkg)) continue;
            byPkg.put(pkg, inspectPackage(pkg));
        }
        JSONArray arr = new JSONArray();
        for (Map.Entry<String, DetectionResult> e : byPkg.entrySet()) {
            DetectionResult d = e.getValue();
            try {
                arr.put(new JSONObject()
                        .put("packageName", e.getKey())
                        .put("detectedRequiresGms", d.detectedRequiresGms)
                        .put("detectReason", d.detectReason)
                        .put("policy", d.policy)
                        .put("effectiveRequiresGms", d.effectiveRequiresGms));
            } catch (JSONException ignored) {
            }
        }
        return arr;
    }

    private static long[] readSwapMemInfoKb() {
        long swapTotal = 0;
        long swapFree = 0;
        try (BufferedReader br = new BufferedReader(new FileReader("/proc/meminfo"))) {
            String ln;
            while ((ln = br.readLine()) != null) {
                if (ln.startsWith("SwapTotal:")) {
                    swapTotal = parseKb(ln);
                } else if (ln.startsWith("SwapFree:")) {
                    swapFree = parseKb(ln);
                }
            }
        } catch (IOException ignored) {
        }
        long used = Math.max(0L, swapTotal - swapFree);
        return new long[] {swapTotal, used};
    }

    private static long parseKb(String line) {
        int i = line.indexOf(':');
        if (i < 0) return 0;
        String[] parts = line.substring(i + 1).trim().split("\\s+");
        if (parts.length == 0) return 0;
        try {
            return Long.parseLong(parts[0]);
        } catch (NumberFormatException e) {
            return 0;
        }
    }
}
