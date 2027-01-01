package org.wsa.bridge;

import android.os.SystemClock;
import android.util.Log;

import org.json.JSONException;
import org.json.JSONObject;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** Routes both JSON TYPE_INPUT (v1.2-v1.5) and binary one-way TYPE_FAST_INPUT (v1.6+) events. */
final class InputRouter {
    private static final String TAG = "WsaBridge";
    private final AppOperations operations;

    InputRouter(AppOperations operations) {
        this.operations = operations;
    }

    JSONObject handleInput(JSONObject request, int protocolMinor, WindowRegistry registry)
            throws BridgeError {
        if (request.has("coalesced") && !(request.opt("coalesced") instanceof Boolean)) {
            throw BridgeError.badRequest("coalesced must be a boolean");
        }
        String kind = request.optString("kind", "");
        if (("scroll".equals(kind) || "text".equals(kind)) && protocolMinor < 5) {
            throw BridgeError.badRequest("input kind " + kind + " requires protocol minor 5");
        }
        if ("touch".equals(kind) && protocolMinor < 7) {
            throw BridgeError.badRequest("input kind touch requires protocol minor 7");
        }
        if ("gamepad".equals(kind) && protocolMinor < 12) {
            throw BridgeError.badRequest("input kind gamepad requires protocol minor 12");
        }
        int windowId = TaskController.windowId(request);
        WindowRegistry.WindowRecord record;
        int width;
        int height;
        synchronized (registry) {
            record = registry.require(windowId);
            if (record.displayWindow == null) {
                throw BridgeError.badRequest("input requires a WHP hardware display window");
            }
            if (!record.focused) {
                throw new BridgeError(
                        "INPUT_REJECTED", "window " + windowId + " is not focused", false);
            }
            if (protocolMinor >= 2) {
                int geometryVersion = DisplayCoordinator.intField(request, "geometryVersion");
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
            width = record.width;
            height = record.height;
        }
        for (int attempt = 0; ; attempt++) {
            try {
                operations.injectInput(
                        request,
                        record.displayId,
                        record.targetUid,
                        record.packageName,
                        width,
                        height,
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
            return new JSONObject()
                    .put("windowId", windowId)
                    .put("accepted", true)
                    .put("kind", kind);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /**
     * Protocol v1.6/v1.7 one-way fire-and-forget binary fast input (0 JSON allocations, 0 reply).
     * - v1.6: 32-byte fixed struct (kind=1 pointer_move, kind=2 scroll)
     * - v1.7: 16 + N*28 byte multi-touch move (kind=3 touch_move, N in 1..10)
     * Silently drops stale geometryVersion or unfocused packets.
     */
    void handleFastInput(byte[] payload, int protocolMinor, WindowRegistry registry) {
        if (protocolMinor < 6 || payload == null || payload.length < Protocol.FAST_TOUCH_HEADER_SIZE) {
            return;
        }
        ByteBuffer buf = ByteBuffer.wrap(payload).order(ByteOrder.LITTLE_ENDIAN);
        int windowId = buf.getInt();
        int geometryVersion = buf.getInt();
        int kind = buf.get() & 0xff;

        WindowRegistry.WindowRecord record;
        int width;
        int height;
        synchronized (registry) {
            record = registry.get(windowId);
            if (record == null || record.displayWindow == null || !record.focused
                    || record.geometryVersion != geometryVersion) {
                return;
            }
            width = record.width;
            height = record.height;
        }
        try {
            if (kind == Protocol.FAST_INPUT_TOUCH_MOVE) {
                if (protocolMinor < 7) {
                    return;
                }
                int sourceCode = buf.get() & 0xff;
                int pointerCount = buf.get() & 0xff;
                buf.get(); // reserved
                int metaState = buf.getInt();
                if (pointerCount < 1 || pointerCount > Protocol.MAX_TOUCH_POINTERS) {
                    return;
                }
                int expectedBytes = Protocol.FAST_TOUCH_HEADER_SIZE
                        + pointerCount * Protocol.FAST_TOUCH_POINTER_SIZE;
                if (payload.length != expectedBytes) {
                    return;
                }
                operations.injectFastTouchMove(
                        record.displayId,
                        record.targetUid,
                        width,
                        height,
                        sourceCode,
                        pointerCount,
                        metaState,
                        buf,
                        record.inputState);
                return;
            }
            if (kind == Protocol.FAST_INPUT_GAMEPAD) {
                if (protocolMinor < 12 || payload.length != Protocol.FAST_GAMEPAD_SIZE) {
                    return;
                }
                int controllerId = buf.get() & 0xff;
                buf.getShort(); // reserved
                float axisX = buf.getFloat();
                float axisY = buf.getFloat();
                float axisZ = buf.getFloat();
                float axisRz = buf.getFloat();
                float axisLTrigger = buf.getFloat();
                float axisRTrigger = buf.getFloat();
                float axisHatX = buf.getFloat();
                float axisHatY = buf.getFloat();
                operations.injectFastGamepad(
                        record.displayId,
                        record.targetUid,
                        controllerId,
                        axisX,
                        axisY,
                        axisZ,
                        axisRz,
                        axisLTrigger,
                        axisRTrigger,
                        axisHatX,
                        axisHatY);
                return;
            }
            if (payload.length != Protocol.FAST_INPUT_SIZE) {
                return;
            }
            buf.position(12); // skip 3 reserved bytes
            float x = buf.getFloat();
            float y = buf.getFloat();
            float vScrollOrPressure = buf.getFloat();
            float hScroll = buf.getFloat();
            int metaState = buf.getInt();
            if (kind == Protocol.FAST_INPUT_POINTER_MOVE) {
                operations.injectFastPointerMove(
                        record.displayId,
                        record.targetUid,
                        width,
                        height,
                        x,
                        y,
                        vScrollOrPressure,
                        metaState,
                        record.inputState);
            } else if (kind == Protocol.FAST_INPUT_SCROLL) {
                operations.injectFastScroll(
                        record.displayId,
                        record.targetUid,
                        width,
                        height,
                        x,
                        y,
                        vScrollOrPressure,
                        hScroll,
                        metaState);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "fast-input drop kind=" + kind + " window=" + windowId + ": "
                    + e.getMessage());
        }
    }
}
