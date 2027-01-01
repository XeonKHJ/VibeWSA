package org.wsa.bridge;

import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.regex.Pattern;

/** Handles OpenApp, CloseWindow, and ListApps lifecycle operations on behalf of BridgeSession. */
final class TaskController {
    private static final String TAG = "WsaBridge";
    private static final Pattern PACKAGE_NAME =
            Pattern.compile("[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+");
    private static final Pattern CLASS_NAME = Pattern.compile("[A-Za-z0-9_.$]+");

    private final AppOperations operations;
    private final DisplayCoordinator displayCoordinator;

    TaskController(AppOperations operations, DisplayCoordinator displayCoordinator) {
        this.operations = operations;
        this.displayCoordinator = displayCoordinator;
    }

    JSONObject listApps(int protocolMinor) throws BridgeError {
        if (protocolMinor < 6) {
            throw new BridgeError(
                    "NOT_IMPLEMENTED", "ListApps requires negotiated protocol minor 6", false);
        }
        JSONArray apps = operations.listLaunchableApps(protocolMinor);
        try {
            return new JSONObject().put("apps", apps);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    JSONObject openApp(
            JSONObject request,
            int protocolMinor,
            WindowRegistry registry,
            String sessionLabel) throws BridgeError {
        int windowId = windowId(request);
        if (registry.contains(windowId)) {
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
        HardwareDisplayWindow.DisplaySpec displaySpec =
                displayCoordinator.parseDisplaySpecForOpen(request, protocolMinor);
        Map<String, String> extras = stringExtras(request, protocolMinor);
        operations.gmsGovernor().onWindowOpening(windowId, packageName);
        AppOperations.LaunchResult result;
        try {
            result = operations.launch(windowId, packageName, activity, displaySpec, extras);
        } catch (BridgeError | RuntimeException e) {
            operations.gmsGovernor().onWindowClosed(windowId);
            throw e;
        }
        WindowRegistry.WindowRecord record =
                new WindowRegistry.WindowRecord(windowId, packageName, result, displaySpec);
        try {
            registry.register(windowId, record);
        } catch (BridgeError e) {
            operations.gmsGovernor().onWindowClosed(windowId);
            if (result.displayWindow != null) {
                result.displayWindow.close();
            }
            throw e;
        }
        Log.i(TAG, sessionLabel + " window " + windowId + " -> task " + result.taskId + " display "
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
            return response;
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    JSONObject closeWindow(JSONObject request, WindowRegistry registry, String sessionLabel)
            throws BridgeError {
        int windowId = windowId(request);
        WindowRegistry.WindowRecord record = registry.remove(windowId);
        boolean removed = closeWindowRecord(record, sessionLabel);
        Log.i(TAG, sessionLabel + " window " + windowId + " closed; task " + record.taskId
                + " removed=" + removed);
        try {
            return new JSONObject()
                    .put("windowId", windowId)
                    .put("taskRemoved", removed)
                    .put("streamClosed", false)
                    .put("displayReleased", record.displayWindow != null);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    boolean closeWindowRecord(WindowRegistry.WindowRecord record, String sessionLabel) {
        if (record.displayWindow != null) {
            record.inputState.reset();
        }
        boolean removed = false;
        try {
            removed = operations.removeTask(record.taskId);
        } catch (BridgeError e) {
            Log.w(TAG, sessionLabel + " cannot remove task " + record.taskId + ": "
                    + e.getMessage());
        } finally {
            if (record.displayWindow != null) {
                record.displayWindow.close();
            }
            operations.gmsGovernor().onWindowClosed(record.windowId);
        }
        return removed;
    }

    static int windowId(JSONObject request) throws BridgeError {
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

    static String packageName(JSONObject request) throws BridgeError {
        String name = request.optString("packageName", "");
        if (name.length() > 255 || !PACKAGE_NAME.matcher(name).matches()) {
            throw BridgeError.badRequest("invalid packageName");
        }
        return name;
    }

    private static Map<String, String> stringExtras(JSONObject request, int protocolMinor)
            throws BridgeError {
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
}
