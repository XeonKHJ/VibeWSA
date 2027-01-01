package org.wsa.bridge;

import android.util.Log;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/** Thread-safe per-session registry of host windows bound to guest tasks and hardware displays. */
final class WindowRegistry {
    private static final String TAG = "WsaBridge";

    static final class WindowRecord {
        final int windowId;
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

        WindowRecord(int windowId, String packageName, AppOperations.LaunchResult result,
                HardwareDisplayWindow.DisplaySpec displaySpec) {
            this.windowId = windowId;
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

    private final Map<Integer, WindowRecord> windows = new HashMap<>();

    synchronized boolean contains(int windowId) {
        return windows.containsKey(windowId);
    }

    synchronized WindowRecord get(int windowId) {
        return windows.get(windowId);
    }

    synchronized WindowRecord require(int windowId) throws BridgeError {
        WindowRecord record = windows.get(windowId);
        if (record == null) {
            throw BridgeError.invalidWindow(
                    "windowId " + windowId + " is not open in this session");
        }
        return record;
    }

    synchronized void register(int windowId, WindowRecord record) throws BridgeError {
        for (Map.Entry<Integer, WindowRecord> entry : windows.entrySet()) {
            if (entry.getValue().taskId == record.taskId) {
                throw new BridgeError("LAUNCH_FAILED", "task " + record.taskId
                        + " is already bound to window " + entry.getKey(), false);
            }
        }
        windows.put(windowId, record);
    }

    synchronized WindowRecord remove(int windowId) throws BridgeError {
        WindowRecord record = windows.remove(windowId);
        if (record == null) {
            throw BridgeError.invalidWindow(
                    "windowId " + windowId + " is not open in this session");
        }
        return record;
    }

    synchronized void setFocus(int windowId, boolean focused) throws BridgeError {
        WindowRecord record = require(windowId);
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

    synchronized void verifyGeometryVersion(WindowRecord record, int expectedVersion)
            throws BridgeError {
        if (expectedVersion != record.geometryVersion) {
            throw BridgeError.badRequest(
                    "expectedGeometryVersion "
                            + expectedVersion
                            + " does not match current "
                            + record.geometryVersion);
        }
    }

    synchronized void applyGeometryState(
            WindowRecord record, HardwareDisplayWindow.GeometryState state) {
        record.width = state.spec.width;
        record.height = state.spec.height;
        record.densityDpi = state.spec.densityDpi;
        record.geometryVersion = state.geometryVersion;
        record.inputState.reset();
    }

    void releaseAll(TaskController tasks, String sessionLabel) {
        List<WindowRecord> records;
        synchronized (this) {
            records = new ArrayList<>(windows.values());
            windows.clear();
        }
        int released = 0;
        for (WindowRecord record : records) {
            if (record.displayWindow != null) {
                tasks.closeWindowRecord(record, sessionLabel);
                released++;
            }
        }
        if (!records.isEmpty()) {
            Log.i(TAG, sessionLabel + " released " + released + " hardware window(s); dropped "
                    + records.size() + " window mapping(s)");
        }
    }
}
