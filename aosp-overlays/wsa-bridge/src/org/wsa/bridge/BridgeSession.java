package org.wsa.bridge;

import android.os.Build;
import android.util.Log;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.HashMap;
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

    /** Host window bound to a guest task within this session. */
    private static final class WindowRecord {
        final int taskId;
        final int displayId;

        WindowRecord(int taskId, int displayId) {
            this.taskId = taskId;
            this.displayId = displayId;
        }
    }

    private final BridgeServer server;
    private final Connection connection;
    private final AppOperations operations;
    private final String serverName;
    private final long acceptedAt = System.currentTimeMillis();
    private final Map<Integer, WindowRecord> windows = new HashMap<>();
    private String sessionId;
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
            server.sessionEnded(this);
            connection.close();
            Log.i(TAG, label() + " closed; dropped " + windows.size() + " window mapping(s)");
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
            case Protocol.SET_FOCUS:
            case Protocol.INPUT:
                boundWindow(json(frame));
                throw new BridgeError("NOT_IMPLEMENTED",
                        "message type 0x" + Integer.toHexString(frame.type)
                                + " is not implemented in protocol 1.0", false);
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
        server.activate(this);
        Log.i(TAG, label() + " established; client=" + request.optString("client", "?")
                + " version=" + major + "." + minor);
        try {
            respond(frame, new JSONObject()
                    .put("major", Protocol.MAJOR)
                    .put("minor", Math.min(minor, Protocol.MINOR))
                    .put("server", serverName)
                    .put("sessionId", sessionId)
                    .put("maxJson", Protocol.MAX_JSON)
                    .put("maxData", Protocol.MAX_DATA)
                    .put("sdk", Build.VERSION.SDK_INT)
                    .put("fingerprint", Build.FINGERPRINT));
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
        AppOperations.LaunchResult result = operations.launch(packageName, activity);
        for (Map.Entry<Integer, WindowRecord> entry : windows.entrySet()) {
            if (entry.getValue().taskId == result.taskId) {
                throw new BridgeError("LAUNCH_FAILED", "task " + result.taskId
                        + " is already bound to window " + entry.getKey(), false);
            }
        }
        windows.put(windowId, new WindowRecord(result.taskId, result.displayId));
        Log.i(TAG, label() + " window " + windowId + " -> task " + result.taskId + " display "
                + result.displayId + " (" + result.component + ")");
        try {
            respond(frame, new JSONObject()
                    .put("windowId", windowId)
                    .put("taskId", result.taskId)
                    .put("displayId", result.displayId)
                    .put("component", result.component));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private void closeWindow(Connection.Frame frame) throws BridgeError, IOException {
        JSONObject request = json(frame);
        int windowId = boundWindow(request);
        WindowRecord record = windows.remove(windowId);
        boolean removed = operations.removeTask(record.taskId);
        Log.i(TAG, label() + " window " + windowId + " closed; task " + record.taskId
                + " removed=" + removed);
        try {
            respond(frame, new JSONObject().put("windowId", windowId).put("taskRemoved", removed));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private int boundWindow(JSONObject request) throws BridgeError {
        int windowId = windowId(request);
        if (!windows.containsKey(windowId)) {
            throw BridgeError.invalidWindow("windowId " + windowId + " is not open in this session");
        }
        return windowId;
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
