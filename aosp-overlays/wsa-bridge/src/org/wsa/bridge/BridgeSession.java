package org.wsa.bridge;

import android.os.Build;
import android.os.SELinux;
import android.os.SystemClock;
import android.os.SystemProperties;
import android.util.Log;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.HashMap;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.regex.Pattern;

/** Serves one host connection. All per-session state is confined to this thread. */
final class BridgeSession implements Runnable {
    private static final String TAG = "WsaBridge";
    private static final Pattern PACKAGE_NAME =
            Pattern.compile("[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+");
    private static final Pattern CLASS_NAME = Pattern.compile("[A-Za-z0-9_.$]+");
    private static final Pattern SHA256_HEX = Pattern.compile("[0-9a-fA-F]{64}");
    private static final SecureRandom RANDOM = new SecureRandom();

    /** Host window bound to a guest task (and optional hardware display) within this session. */
    private static final class WindowRecord {
        final int taskId;
        final int displayId;
        final int targetUid;
        final String packageName;
        final HardwareDisplayWindow displayWindow;
        final InputInjector.State inputState = new InputInjector.State();
        int width;
        int height;
        int densityDpi;
        int geometryVersion = 1;
        boolean focused;

        WindowRecord(String packageName, AppOperations.LaunchResult result,
                HardwareDisplayWindow.DisplaySpec displaySpec) {
            this.packageName = packageName;
            taskId = result.taskId;
            displayId = result.displayId;
            targetUid = result.targetUid;
            displayWindow = result.displayWindow;
            width = displaySpec == null ? 0 : displaySpec.width;
            height = displaySpec == null ? 0 : displaySpec.height;
            densityDpi = displaySpec == null ? 0 : displaySpec.densityDpi;
        }
    }

    private final BridgeServer server;
    private final Connection connection;
    private final AppOperations operations;
    private final String serverName;
    private final long acceptedAt = System.currentTimeMillis();
    private final Map<Integer, WindowRecord> windows = new HashMap<>();
    private String sessionId;
    private int protocolMinor;
    private AppOperations.PendingInstall install;
    private volatile boolean replaced;

    BridgeSession(BridgeServer server, Connection connection, AppOperations operations,
            String serverName) {
        this.server = server;
        this.connection = connection;
        this.operations = operations;
        this.serverName = serverName;
    }

    @Override
    public void run() {
        try {
            serve();
        } catch (IOException e) {
            Log.i(TAG, label() + " connection ended: " + e.getMessage());
        } catch (RuntimeException e) {
            Log.e(TAG, label() + " internal failure", e);
        } finally {
            if (install != null) {
                install.abandon();
                install = null;
            }
            releaseWindows();
            server.sessionEnded(this);
            connection.close();
            Log.i(TAG, label() + " closed");
        }
    }

    /** Called by the server when a newer session completed its handshake. */
    void replace() {
        replaced = true;
        try {
            connection.writeError(new BridgeError("SESSION_REPLACED",
                    "a newer host session took over", true));
        } catch (IOException ignored) {
            // The connection is being torn down anyway.
        }
        connection.shutdown();
    }

    private void serve() throws IOException {
        long helloDeadline = acceptedAt + Protocol.HELLO_TIMEOUT_MS;
        while (!replaced) {
            Connection.Frame frame;
            try {
                frame = connection.read(sessionId == null ? helloDeadline : 0);
            } catch (BridgeError e) {
                Log.w(TAG, label() + " rejected frame: " + e.code + " " + e.getMessage());
                connection.writeError(e);
                return;
            }
            if (frame == null) {
                Log.i(TAG, label() + " host closed the connection");
                return;
            }
            if (replaced) {
                return;
            }
            try {
                dispatch(frame);
            } catch (BridgeError e) {
                e.withRequestId(frame.requestId);
                Log.w(TAG, label() + " request 0x" + Integer.toHexString(frame.type) + " #"
                        + frame.requestId + " failed: " + e.code + " " + e.getMessage());
                connection.writeError(e);
                if (e.fatal) {
                    return;
                }
            }
        }
    }

    private void dispatch(Connection.Frame frame) throws BridgeError, IOException {
        if (frame.type == Protocol.HELLO) {
            hello(frame);
            return;
        }
        if (sessionId == null) {
            throw new BridgeError("HELLO_REQUIRED", "the first message must be Hello", true);
        }
        if (frame.requestId == 0) {
            throw BridgeError.badRequest("requestId must be non-zero");
        }
        switch (frame.type) {
            case Protocol.PING:
                respond(frame, new JSONObject());
                return;
            case Protocol.INSTALL_BEGIN:
                installBegin(frame);
                return;
            case Protocol.INSTALL_DATA:
                installData(frame);
                return;
            case Protocol.INSTALL_COMMIT:
                installCommit(frame);
                return;
            case Protocol.OPEN_APP:
                openApp(frame);
                return;
            case Protocol.CLOSE_WINDOW:
                closeWindow(frame);
                return;
            case Protocol.UPDATE_GEOMETRY:
                updateGeometry(frame);
                return;
            case Protocol.SET_FOCUS:
                setFocus(frame);
                return;
            case Protocol.INPUT:
                input(frame);
                return;
            default:
                throw new BridgeError("UNKNOWN_TYPE",
                        "unknown message type 0x" + Integer.toHexString(frame.type), false);
        }
    }

    private void hello(Connection.Frame frame) throws BridgeError, IOException {
        if (sessionId != null) {
            throw BridgeError.badRequest("session already established");
        }
        JSONObject request;
        int major;
        int minor;
        try {
            request = new JSONObject(new String(frame.payload, StandardCharsets.UTF_8));
            major = intField(request, "major");
            minor = request.has("minor") ? intField(request, "minor") : 0;
        } catch (JSONException | BridgeError e) {
            throw new BridgeError("BAD_REQUEST", "invalid Hello: " + e.getMessage(), true);
        }
        if (major != Protocol.MAJOR) {
            BridgeError error = new BridgeError("UNSUPPORTED_VERSION",
                    "protocol major " + major + " is not supported", true);
            error.extra = new JSONObject();
            try {
                error.extra.put("supported", new JSONObject()
                        .put("major", Protocol.MAJOR).put("minor", Protocol.MINOR));
            } catch (JSONException e) {
                throw new IllegalStateException(e);
            }
            throw error;
        }
        byte[] id = new byte[8];
        RANDOM.nextBytes(id);
        StringBuilder hex = new StringBuilder();
        for (byte b : id) {
            hex.append(String.format("%02x", b & 0xff));
        }
        sessionId = hex.toString();
        protocolMinor = Math.min(minor, Protocol.MINOR);
        server.activate(this);
        Log.i(TAG, label() + " established; client=" + request.optString("client", "?")
                + " version=" + major + "." + protocolMinor);
        try {
            respond(frame, new JSONObject()
                    .put("major", Protocol.MAJOR)
                    .put("minor", protocolMinor)
                    .put("server", serverName)
                    .put("sessionId", sessionId)
                    .put("maxJson", Protocol.MAX_JSON)
                    .put("maxData", Protocol.MAX_DATA)
                    .put("sdk", Build.VERSION.SDK_INT)
                    .put("fingerprint", Build.FINGERPRINT)
                    .put("buildType", Build.TYPE)
                    .put("buildTags", Build.TAGS)
                    .put("secure", SystemProperties.getBoolean("ro.secure", false))
                    .put("debuggable", Build.IS_DEBUGGABLE)
                    .put("selinuxEnforced", SELinux.isSELinuxEnforced())
                    .put("adbTcpPort", SystemProperties.getInt("persist.adb.tcp.port", -1)));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private void installBegin(Connection.Frame frame) throws BridgeError, IOException {
        if (install != null) {
            throw BridgeError.badRequest("an install is already in progress");
        }
        JSONObject request = json(frame);
        String packageName = packageName(request);
        long size;
        String sha256;
        try {
            size = request.getLong("size");
            sha256 = request.getString("sha256");
        } catch (JSONException e) {
            throw BridgeError.badRequest("size and sha256 are required");
        }
        if (size <= 0 || size > Protocol.MAX_APK_SIZE) {
            throw BridgeError.badRequest("size must be 1.." + Protocol.MAX_APK_SIZE);
        }
        if (!SHA256_HEX.matcher(sha256).matches()) {
            throw BridgeError.badRequest("sha256 must be 64 hex digits");
        }
        byte[] digest = new byte[32];
        for (int i = 0; i < 32; i++) {
            digest[i] = (byte) Integer.parseInt(sha256.substring(i * 2, i * 2 + 2), 16);
        }
        install = operations.beginInstall(frame.requestId, packageName, size, digest);
        Log.i(TAG, label() + " install #" + frame.requestId + " started: " + packageName
                + " size=" + size);
        respond(frame, new JSONObject());
    }

    private void installData(Connection.Frame frame) throws BridgeError {
        if (install == null || install.requestId != frame.requestId) {
            throw BridgeError.badRequest("no install in progress for this requestId");
        }
        install.write(frame.payload);
    }

    private void installCommit(Connection.Frame frame) throws BridgeError, IOException {
        if (install == null || install.requestId != frame.requestId) {
            throw BridgeError.badRequest("no install in progress for this requestId");
        }
        AppOperations.PendingInstall pending = install;
        install = null;
        long versionCode = pending.commit();
        Log.i(TAG, label() + " install #" + frame.requestId + " committed: "
                + pending.packageName + " versionCode=" + versionCode);
        try {
            respond(frame, new JSONObject()
                    .put("packageName", pending.packageName)
                    .put("versionCode", versionCode));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private void openApp(Connection.Frame frame) throws BridgeError, IOException {
        JSONObject request = json(frame);
        int windowId = windowId(request);
        if (windows.containsKey(windowId)) {
            throw BridgeError.invalidWindow("windowId " + windowId + " is already in use");
        }
        String packageName = packageName(request);
        String activity = null;
        if (request.has("activity") && !request.isNull("activity")) {
            activity = request.optString("activity");
            if (activity.isEmpty() || activity.length() > 255
                    || !CLASS_NAME.matcher(activity).matches()) {
                throw BridgeError.badRequest("invalid activity name");
            }
        }
        HardwareDisplayWindow.DisplaySpec displaySpec = displaySpecForOpen(request);
        Map<String, String> stringExtras = stringExtras(request);
        AppOperations.LaunchResult result =
                operations.launch(windowId, packageName, activity, displaySpec, stringExtras);
        synchronized (windows) {
            for (Map.Entry<Integer, WindowRecord> entry : windows.entrySet()) {
                if (entry.getValue().taskId == result.taskId) {
                    if (result.displayWindow != null) {
                        result.displayWindow.close();
                    }
                    throw new BridgeError("LAUNCH_FAILED", "task " + result.taskId
                            + " is already bound to window " + entry.getKey(), false);
                }
            }
            windows.put(windowId, new WindowRecord(packageName, result, displaySpec));
        }
        Log.i(TAG, label() + " window " + windowId + " -> task " + result.taskId + " display "
                + result.displayId + " (" + result.component + ")");
        try {
            JSONObject response = new JSONObject()
                    .put("windowId", windowId)
                    .put("taskId", result.taskId)
                    .put("displayId", result.displayId)
                    .put("component", result.component);
            if (result.displayWindow != null) {
                response.put("scanoutId", displaySpec.scanoutId)
                        .put("width", displaySpec.width)
                        .put("height", displaySpec.height)
                        .put("densityDpi", displaySpec.densityDpi)
                        .put("fps", displaySpec.frameRate)
                        .put("geometryVersion", 1)
                        .put("zeroCopy", true);
            }
            respond(frame, response);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private Map<String, String> stringExtras(JSONObject request) throws BridgeError {
        if (!request.has("stringExtras")) {
            return Map.of();
        }
        if (protocolMinor < 3) {
            throw BridgeError.badRequest("stringExtras requires protocol minor 3");
        }
        JSONObject extras = request.optJSONObject("stringExtras");
        if (extras == null) {
            throw BridgeError.badRequest("stringExtras must be an object");
        }
        if (extras.length() > 8) {
            throw BridgeError.badRequest("stringExtras contains too many values");
        }
        Map<String, String> result = new LinkedHashMap<>();
        Iterator<String> keys = extras.keys();
        while (keys.hasNext()) {
            String key = keys.next();
            Object value = extras.opt(key);
            if (!key.matches("[A-Za-z0-9_.-]{1,64}") || !(value instanceof String)) {
                throw BridgeError.badRequest("invalid stringExtras entry");
            }
            String text = (String) value;
            if (text.length() > 4096) {
                throw BridgeError.badRequest("stringExtras value is too long");
            }
            result.put(key, text);
        }
        return result;
    }

    private void closeWindow(Connection.Frame frame) throws BridgeError, IOException {
        JSONObject request = json(frame);
        int windowId = boundWindow(request);
        WindowRecord record;
        synchronized (windows) {
            record = windows.remove(windowId);
        }
        boolean removed = closeWindowRecord(record);
        Log.i(TAG, label() + " window " + windowId + " closed; task " + record.taskId
                + " removed=" + removed);
        try {
            respond(frame, new JSONObject()
                    .put("windowId", windowId)
                    .put("taskRemoved", removed)
                    .put("streamClosed", false)
                    .put("displayReleased", record.displayWindow != null));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private void updateGeometry(Connection.Frame frame) throws BridgeError, IOException {
        if (protocolMinor < 2) {
            throw new BridgeError(
                    "NOT_IMPLEMENTED",
                    "UpdateGeometry requires negotiated protocol minor 2",
                    false);
        }
        JSONObject request = json(frame);
        int windowId = boundWindow(request);
        WindowRecord record;
        synchronized (windows) {
            record = windows.get(windowId);
        }
        if (record.displayWindow == null) {
            throw BridgeError.badRequest("geometry requires a WHP hardware display window");
        }
        int expected = intField(request, "expectedGeometryVersion");
        if (expected < 1) {
            throw BridgeError.badRequest("expectedGeometryVersion must be positive");
        }
        synchronized (windows) {
            if (expected != record.geometryVersion) {
                throw BridgeError.badRequest(
                        "expectedGeometryVersion "
                                + expected
                                + " does not match current "
                                + record.geometryVersion);
            }
        }

        int width = validatedDimension(request, "width");
        int height = validatedDimension(request, "height");
        if ((long) width * height > Protocol.MAX_DISPLAY_PIXELS) {
            throw BridgeError.badRequest("display dimensions exceed pixel limit");
        }
        int densityDpi = validatedDensity(request);

        HardwareDisplayWindow.GeometryState state =
                record.displayWindow.waitForGeometry(width, height, densityDpi);
        synchronized (windows) {
            record.width = state.spec.width;
            record.height = state.spec.height;
            record.densityDpi = state.spec.densityDpi;
            record.geometryVersion = state.geometryVersion;
            record.inputState.reset();
        }
        try {
            respond(frame, new JSONObject()
                    .put("windowId", windowId)
                    .put("width", state.spec.width)
                    .put("height", state.spec.height)
                    .put("densityDpi", state.spec.densityDpi)
                    .put("displayId", record.displayId)
                    .put("geometryVersion", state.geometryVersion)
                    .put("streamReset", state.streamReset));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private int boundWindow(JSONObject request) throws BridgeError {
        int windowId = windowId(request);
        synchronized (windows) {
            if (!windows.containsKey(windowId)) {
                throw BridgeError.invalidWindow(
                        "windowId " + windowId + " is not open in this session");
            }
        }
        return windowId;
    }

    private void setFocus(Connection.Frame frame) throws BridgeError, IOException {
        JSONObject request = json(frame);
        int windowId = boundWindow(request);
        boolean focused;
        try {
            focused = request.getBoolean("focused");
        } catch (JSONException e) {
            throw BridgeError.badRequest("focused must be a boolean");
        }
        synchronized (windows) {
            WindowRecord record = windows.get(windowId);
            record.focused = focused;
            if (!focused) {
                record.inputState.reset();
            } else {
                for (Map.Entry<Integer, WindowRecord> entry : windows.entrySet()) {
                    if (entry.getKey() != windowId && entry.getValue().focused) {
                        entry.getValue().focused = false;
                        entry.getValue().inputState.reset();
                    }
                }
            }
        }
        try {
            respond(frame, new JSONObject().put("windowId", windowId).put("focused", focused));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private void input(Connection.Frame frame) throws BridgeError, IOException {
        JSONObject request = json(frame);
        if (request.has("coalesced") && !(request.opt("coalesced") instanceof Boolean)) {
            throw BridgeError.badRequest("coalesced must be a boolean");
        }
        String kind = request.optString("kind", "");
        if (("scroll".equals(kind) || "text".equals(kind)) && protocolMinor < 5) {
            throw BridgeError.badRequest("input kind " + kind + " requires protocol minor 5");
        }
        int windowId = boundWindow(request);
        WindowRecord record;
        synchronized (windows) {
            record = windows.get(windowId);
            if (record.displayWindow == null) {
                throw BridgeError.badRequest("input requires a WHP hardware display window");
            }
            if (!record.focused) {
                throw new BridgeError("INPUT_REJECTED", "window " + windowId + " is not focused",
                        false);
            }
            if (protocolMinor >= 2) {
                int geometryVersion = intField(request, "geometryVersion");
                if (geometryVersion != record.geometryVersion) {
                    throw new BridgeError(
                            "INPUT_REJECTED",
                            "geometryVersion "
                                    + geometryVersion
                                    + " does not match window "
                                    + record.geometryVersion,
                            false);
                }
            }
        }
        for (int attempt = 0; ; attempt++) {
            try {
                operations.injectInput(
                        request,
                        record.displayId,
                        record.targetUid,
                        record.packageName,
                        record.width,
                        record.height,
                        record.inputState,
                        request.optBoolean("coalesced", false));
                break;
            } catch (BridgeError e) {
                if (!"INPUT_REJECTED".equals(e.code) || attempt >= 2) {
                    throw e;
                }
                SystemClock.sleep(100L * (attempt + 1));
            }
        }
        try {
            respond(frame, new JSONObject()
                    .put("windowId", windowId)
                    .put("accepted", true)
                    .put("kind", request.optString("kind")));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private boolean closeWindowRecord(WindowRecord record) {
        if (record.displayWindow != null) {
            record.inputState.reset();
        }
        boolean removed = false;
        try {
            removed = operations.removeTask(record.taskId);
        } catch (BridgeError e) {
            Log.w(TAG, label() + " cannot remove task " + record.taskId + ": " + e.getMessage());
        } finally {
            if (record.displayWindow != null) {
                record.displayWindow.close();
            }
        }
        return removed;
    }

    private void releaseWindows() {
        java.util.List<WindowRecord> records;
        synchronized (windows) {
            records = new java.util.ArrayList<>(windows.values());
            windows.clear();
        }
        int released = 0;
        for (WindowRecord record : records) {
            if (record.displayWindow != null) {
                closeWindowRecord(record);
                released++;
            }
        }
        if (!records.isEmpty()) {
            Log.i(TAG, label() + " released " + released + " hardware window(s); dropped "
                    + records.size() + " window mapping(s)");
        }
    }

    private HardwareDisplayWindow.DisplaySpec displaySpecForOpen(JSONObject request)
            throws BridgeError {
        boolean hasScanout = request.has("scanoutId");
        boolean hasWidth = request.has("width");
        boolean hasHeight = request.has("height");
        boolean hasDensity = request.has("densityDpi");
        boolean hasFps = request.has("fps");
        if (!hasScanout && !hasWidth && !hasHeight && !hasDensity && !hasFps) {
            return null;
        }
        if (!hasScanout || !hasWidth || !hasHeight || !hasDensity) {
            throw BridgeError.badRequest(
                    "WHP zero-copy window requires scanoutId, width, height and densityDpi");
        }
        if (protocolMinor < 4) {
            throw BridgeError.badRequest("WHP hardware display window requires protocol minor 4");
        }
        int scanoutId = intField(request, "scanoutId");
        if (scanoutId < Protocol.MIN_SCANOUT_ID || scanoutId > Protocol.MAX_SCANOUT_ID) {
            throw BridgeError.badRequest("scanoutId must be 1.." + Protocol.MAX_SCANOUT_ID);
        }
        int width = validatedDimension(request, "width");
        int height = validatedDimension(request, "height");
        if ((long) width * height > Protocol.MAX_DISPLAY_PIXELS) {
            throw BridgeError.badRequest("display dimensions exceed pixel limit");
        }
        int densityDpi = validatedDensity(request);
        int fps = hasFps ? intField(request, "fps") : Protocol.DEFAULT_FRAME_RATE;
        if (fps < Protocol.MIN_FRAME_RATE || fps > Protocol.MAX_FRAME_RATE) {
            throw BridgeError.badRequest("fps must be 1.." + Protocol.MAX_FRAME_RATE);
        }
        return new HardwareDisplayWindow.DisplaySpec(scanoutId, width, height, densityDpi, fps);
    }

    private static int validatedDimension(JSONObject request, String name) throws BridgeError {
        int value = intField(request, name);
        if (value < Protocol.MIN_DISPLAY_DIMENSION || value > Protocol.MAX_DISPLAY_DIMENSION) {
            throw BridgeError.badRequest(name + " is out of range");
        }
        return value;
    }

    private static int validatedDensity(JSONObject request) throws BridgeError {
        int densityDpi = intField(request, "densityDpi");
        if (densityDpi < Protocol.MIN_DISPLAY_DENSITY
                || densityDpi > Protocol.MAX_DISPLAY_DENSITY) {
            throw BridgeError.badRequest("densityDpi is out of range");
        }
        return densityDpi;
    }

    private static int windowId(JSONObject request) throws BridgeError {
        Object value = request.opt("windowId");
        long id;
        if (value instanceof Integer || value instanceof Long) {
            id = ((Number) value).longValue();
        } else {
            throw BridgeError.invalidWindow("windowId must be an integer");
        }
        if (id < 1 || id > Integer.MAX_VALUE) {
            throw BridgeError.invalidWindow("windowId " + id + " is out of range");
        }
        return (int) id;
    }

    private static String packageName(JSONObject request) throws BridgeError {
        String name = request.optString("packageName", "");
        if (name.length() > 255 || !PACKAGE_NAME.matcher(name).matches()) {
            throw BridgeError.badRequest("invalid packageName");
        }
        return name;
    }

    private static int intField(JSONObject request, String name) throws BridgeError {
        Object value = request.opt(name);
        if (!(value instanceof Integer)) {
            throw BridgeError.badRequest(name + " must be an integer");
        }
        return (Integer) value;
    }

    private static JSONObject json(Connection.Frame frame) throws BridgeError {
        try {
            return new JSONObject(new String(frame.payload, StandardCharsets.UTF_8));
        } catch (JSONException e) {
            throw BridgeError.badRequest("payload is not a JSON object");
        }
    }

    private void respond(Connection.Frame frame, JSONObject body) throws IOException {
        connection.writeResponse(frame.type, frame.requestId,
                body.toString().getBytes(StandardCharsets.UTF_8));
    }

    private String label() {
        return "session " + (sessionId == null ? "(pending)" : sessionId);
    }
}
