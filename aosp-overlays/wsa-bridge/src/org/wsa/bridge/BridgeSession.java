package org.wsa.bridge;

import android.os.Build;
import android.os.SELinux;
import android.os.SystemProperties;
import android.util.Log;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.regex.Pattern;

/** Thin per-connection frame dispatcher; delegates window, display, task, and input logic. */
final class BridgeSession implements Runnable {
    private static final String TAG = "WsaBridge";
    private static final Pattern SHA256_HEX = Pattern.compile("[0-9a-fA-F]{64}");
    private static final SecureRandom RANDOM = new SecureRandom();

    private final BridgeServer server;
    private final Connection connection;
    private final AppOperations operations;
    private final String serverName;
    private final long acceptedAt = System.currentTimeMillis();

    private final WindowRegistry registry = new WindowRegistry();
    private final DisplayCoordinator displayCoordinator = new DisplayCoordinator();
    private final TaskController taskController;
    private final InputRouter inputRouter;

    private String sessionId;
    private int protocolMinor;
    private AppOperations.PendingInstall install;
    private SharedFolderController.PendingPut sharedPut;
    private boolean sessionConfiguredProxy;
    private volatile boolean replaced;

    BridgeSession(BridgeServer server, Connection connection, AppOperations operations,
            String serverName) {
        this.server = server;
        this.connection = connection;
        this.operations = operations;
        this.serverName = serverName;
        this.taskController = new TaskController(operations, displayCoordinator);
        this.inputRouter = new InputRouter(operations);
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
            if (sharedPut != null) {
                sharedPut.abandon();
                sharedPut = null;
            }
            if (sessionConfiguredProxy) {
                operations.clearProxyTunnelQuietly();
                sessionConfiguredProxy = false;
            }
            registry.releaseAll(taskController, label());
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
        if (frame.type == Protocol.FAST_INPUT) {
            inputRouter.handleFastInput(frame.payload, protocolMinor, registry);
            return;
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
            case Protocol.LIST_APPS:
                respond(frame, taskController.listApps(protocolMinor));
                return;
            case Protocol.UNINSTALL_APP:
                requireMinor(10, "UninstallApp");
                respond(frame, operations.uninstallApp(TaskController.packageName(json(frame))));
                return;
            case Protocol.GET_APP_ICON:
                requireMinor(10, "GetAppIcon");
                connection.writeResponse(
                        frame.type, frame.requestId, operations.getAppIconPng(json(frame)));
                return;
            case Protocol.OPEN_APP:
                respond(frame, taskController.openApp(
                        json(frame), protocolMinor, registry, label()));
                return;
            case Protocol.CLOSE_WINDOW:
                respond(frame, taskController.closeWindow(json(frame), registry, label()));
                return;
            case Protocol.UPDATE_GEOMETRY:
                respond(frame, displayCoordinator.updateGeometry(
                        json(frame), protocolMinor, registry));
                return;
            case Protocol.SET_FOCUS:
                setFocus(frame);
                return;
            case Protocol.INPUT:
                respond(frame, inputRouter.handleInput(json(frame), protocolMinor, registry));
                return;
            case Protocol.SET_NETWORK_CONFIG:
                if (protocolMinor < 8) {
                    throw BridgeError.badRequest("SetNetworkConfig requires protocol minor 8");
                }
                JSONObject netResp = operations.setNetworkConfig(json(frame));
                sessionConfiguredProxy = netResp.optBoolean("httpProxyEnabled", false);
                respond(frame, netResp);
                return;
            case Protocol.GET_CLIPBOARD:
                requireMinor(9, "GetClipboard");
                respond(frame, operations.getClipboard(json(frame)));
                return;
            case Protocol.SET_CLIPBOARD:
                requireMinor(9, "SetClipboard");
                respond(frame, operations.setClipboard(json(frame)));
                return;
            case Protocol.SHARED_LIST:
                requireMinor(9, "SharedList");
                respond(frame, operations.sharedList(
                        frame.payload.length == 0 ? new JSONObject() : json(frame)));
                return;
            case Protocol.SHARED_PUT_BEGIN:
                sharedPutBegin(frame);
                return;
            case Protocol.SHARED_PUT_DATA:
                sharedPutData(frame);
                return;
            case Protocol.SHARED_PUT_COMMIT:
                sharedPutCommit(frame);
                return;
            case Protocol.SHARED_GET:
                requireMinor(9, "SharedGet");
                connection.writeResponse(
                        frame.type, frame.requestId, operations.sharedGetChunk(json(frame)));
                return;
            case Protocol.SHARED_DELETE:
                requireMinor(9, "SharedDelete");
                respond(frame, operations.sharedDelete(json(frame)));
                return;
            case Protocol.GET_NOTIFICATIONS:
                requireMinor(10, "GetNotifications");
                respond(frame, operations.getNotifications(
                        frame.payload.length == 0 ? new JSONObject() : json(frame)));
                return;
            case Protocol.NOTIFICATION_ACTION:
                requireMinor(10, "NotificationAction");
                respond(frame, operations.notificationAction(json(frame)));
                return;
            case Protocol.GET_GMS_STATUS:
                requireMinor(11, "GetGmsStatus");
                respond(frame, operations.getGmsStatus(
                        frame.payload.length == 0 ? new JSONObject() : json(frame)));
                return;
            case Protocol.SET_GMS_CONTROL:
                requireMinor(11, "SetGmsControl");
                respond(frame, operations.setGmsControl(json(frame)));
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
            major = DisplayCoordinator.intField(request, "major");
            minor = request.has("minor") ? DisplayCoordinator.intField(request, "minor") : 0;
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
                    .put("adbTcpPort", SystemProperties.getInt("persist.adb.tcp.port", -1))
                    .put("characteristics", SystemProperties.get("ro.build.characteristics", ""))
                    .put("largeScreenOpt", SystemProperties.getBoolean(
                            "persist.settings.large_screen_opt.enabled", false))
                    .put("windowExtensionsEnabled", SystemProperties.getBoolean(
                            "persist.wm.extensions.enabled", false))
                    .put("supportedAbis", String.join(",", Build.SUPPORTED_ABIS))
                    .put("nativeBridge", SystemProperties.get(
                            "ro.dalvik.vm.native.bridge", "0"))
                    .put("gmsInstalled", operations.gmsGovernor().isGmsInstalled())
                    .put("gmsState", operations.gmsGovernor().currentState())
                    .put("cameraSupported", operations.isCameraSupported())
                    .put("hwVideoDecoders", operations.listHwVideoDecoders()));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private void installBegin(Connection.Frame frame) throws BridgeError, IOException {
        if (install != null) {
            throw BridgeError.badRequest("an install is already in progress");
        }
        JSONObject request = json(frame);
        String packageName;
        if (protocolMinor >= 10
                && (!request.has("packageName")
                        || request.isNull("packageName")
                        || request.optString("packageName", "").trim().isEmpty())) {
            packageName = "";
        } else {
            packageName = TaskController.packageName(request);
        }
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
        AppOperations.InstallResult committed = pending.commit();
        Log.i(TAG, label() + " install #" + frame.requestId + " committed: "
                + committed.packageName + " versionCode=" + committed.versionCode
                + " label=" + committed.label);
        try {
            JSONObject resp = new JSONObject()
                    .put("packageName", committed.packageName)
                    .put("versionCode", committed.versionCode);
            if (protocolMinor >= 10) {
                resp.put("label", committed.label);
            }
            respond(frame, resp);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private void requireMinor(int minMinor, String opName) throws BridgeError {
        if (protocolMinor < minMinor) {
            throw BridgeError.badRequest(
                    opName + " requires protocol minor " + minMinor);
        }
    }

    private void sharedPutBegin(Connection.Frame frame) throws BridgeError, IOException {
        requireMinor(9, "SharedPutBegin");
        if (sharedPut != null) {
            throw BridgeError.badRequest("a SharedPut is already in progress");
        }
        JSONObject[] immediateDirOut = new JSONObject[1];
        SharedFolderController.PendingPut pending =
                operations.sharedBeginPut(frame.requestId, json(frame), immediateDirOut);
        if (pending == null) {
            respond(frame, immediateDirOut[0] != null ? immediateDirOut[0] : new JSONObject());
            return;
        }
        sharedPut = pending;
        respond(frame, new JSONObject());
    }

    private void sharedPutData(Connection.Frame frame) throws BridgeError {
        requireMinor(9, "SharedPutData");
        if (sharedPut == null || sharedPut.requestId != frame.requestId) {
            throw BridgeError.badRequest("no SharedPut in progress for this requestId");
        }
        sharedPut.write(frame.payload);
    }

    private void sharedPutCommit(Connection.Frame frame) throws BridgeError, IOException {
        requireMinor(9, "SharedPutCommit");
        JSONObject req = frame.payload.length == 0 ? new JSONObject() : json(frame);
        boolean abort = req.optBoolean("abort", false);
        if (sharedPut == null || sharedPut.requestId != frame.requestId) {
            if (abort) {
                try {
                    respond(frame, new JSONObject().put("aborted", true));
                } catch (JSONException e) {
                    throw new IllegalStateException(e);
                }
                return;
            }
            throw BridgeError.badRequest("no SharedPut in progress for this requestId");
        }
        SharedFolderController.PendingPut pending = sharedPut;
        sharedPut = null;
        if (abort) {
            pending.abandon();
            try {
                respond(frame, new JSONObject()
                        .put("path", pending.relPath)
                        .put("aborted", true));
            } catch (JSONException e) {
                throw new IllegalStateException(e);
            }
            return;
        }
        respond(frame, pending.commit());
    }

    private void setFocus(Connection.Frame frame) throws BridgeError, IOException {
        JSONObject request = json(frame);
        int windowId = TaskController.windowId(request);
        registry.require(windowId);
        boolean focused;
        try {
            focused = request.getBoolean("focused");
        } catch (JSONException e) {
            throw BridgeError.badRequest("focused must be a boolean");
        }
        registry.setFocus(windowId, focused);
        try {
            respond(frame, new JSONObject().put("windowId", windowId).put("focused", focused));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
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
