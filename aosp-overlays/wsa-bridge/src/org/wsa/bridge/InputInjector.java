package org.wsa.bridge;

import android.content.Context;
import android.hardware.input.InputManager;
import android.os.InputEventInjectionSync;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyEvent;
import android.view.MotionEvent;

import org.json.JSONException;
import org.json.JSONObject;

/** Injects host keyboard and pointer input into one window's target display and UID. */
final class InputInjector {
    static final class State {
        private long downTime;
        private boolean pointerDown;

        void reset() {
            downTime = 0;
            pointerDown = false;
        }
    }

    private final InputManager inputManager;

    InputInjector(Context context) {
        inputManager = context.getSystemService(InputManager.class);
        if (inputManager == null) {
            throw new IllegalStateException("InputManager is unavailable");
        }
    }

    void inject(JSONObject request, int displayId, int targetUid, int width, int height,
            State state, boolean fastPointerMoves) throws BridgeError {
        long previousDownTime = state.downTime;
        boolean previousPointerDown = state.pointerDown;
        String kind = request.optString("kind", "");
        InputEvent event;
        boolean pointer = "pointer".equals(kind);
        if ("pointer".equals(kind)) {
            event = pointerEvent(request, displayId, width, height, state);
        } else if ("key".equals(kind)) {
            event = keyEvent(request, displayId);
        } else {
            throw BridgeError.badRequest("input kind must be pointer or key");
        }
        try {
            int syncMode = fastPointerMoves && pointer
                    && "move".equals(request.optString("action", ""))
                    ? InputEventInjectionSync.WAIT_FOR_RESULT
                    : InputEventInjectionSync.WAIT_FOR_FINISHED;
            boolean injected = inputManager.injectInputEvent(
                    event, syncMode, targetUid);
            if (!injected) {
                throw new BridgeError("INPUT_REJECTED",
                        "InputManager rejected the event for display " + displayId, false);
            }
        } catch (BridgeError e) {
            if (pointer) {
                state.downTime = previousDownTime;
                state.pointerDown = previousPointerDown;
            }
            throw e;
        } catch (SecurityException | IllegalArgumentException | IllegalStateException e) {
            if (pointer) {
                state.downTime = previousDownTime;
                state.pointerDown = previousPointerDown;
            }
            throw new BridgeError("INPUT_REJECTED",
                    "cannot inject input for display " + displayId + ": " + e.getMessage(), false);
        } catch (RuntimeException e) {
            if (pointer) {
                state.downTime = previousDownTime;
                state.pointerDown = previousPointerDown;
            }
            throw e;
        } finally {
            event.recycle();
        }
    }

    private static MotionEvent pointerEvent(JSONObject request, int displayId, int width,
            int height, State state) throws BridgeError {
        String actionName = request.optString("action", "");
        int action;
        float pressure;
        long now = SystemClock.uptimeMillis();
        long downTime = state.downTime;
        switch (actionName) {
            case "down":
                if (state.pointerDown) {
                    throw BridgeError.badRequest("pointer is already down");
                }
                downTime = now;
                action = MotionEvent.ACTION_DOWN;
                pressure = 1.0f;
                break;
            case "move":
                if (!state.pointerDown) {
                    throw BridgeError.badRequest("pointer move requires a preceding down");
                }
                action = MotionEvent.ACTION_MOVE;
                pressure = 1.0f;
                break;
            case "up":
                if (!state.pointerDown) {
                    throw BridgeError.badRequest("pointer up requires a preceding down");
                }
                action = MotionEvent.ACTION_UP;
                pressure = 0.0f;
                break;
            case "cancel":
                if (!state.pointerDown) {
                    throw BridgeError.badRequest("pointer cancel requires a preceding down");
                }
                action = MotionEvent.ACTION_CANCEL;
                pressure = 0.0f;
                break;
            default:
                throw BridgeError.badRequest(
                        "pointer action must be down, move, up or cancel");
        }
        double x;
        double y;
        try {
            x = request.getDouble("x");
            y = request.getDouble("y");
        } catch (JSONException e) {
            throw BridgeError.badRequest("pointer x and y are required");
        }
        if (!Double.isFinite(x) || !Double.isFinite(y) || x < 0 || y < 0
                || x > width || y > height) {
            throw BridgeError.badRequest(
                    "pointer coordinate must be within 0..width and 0..height");
        }
        MotionEvent event = MotionEvent.obtain(
                downTime,
                now,
                action,
                (float) x,
                (float) y,
                pressure,
                pressure == 0 ? 0.0f : 1.0f,
                request.optInt("metaState", 0),
                1.0f,
                1.0f,
                0,
                0,
                InputDevice.SOURCE_TOUCHSCREEN,
                displayId);
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            state.pointerDown = false;
            state.downTime = 0;
        } else if (action == MotionEvent.ACTION_DOWN) {
            state.pointerDown = true;
            state.downTime = now;
        }
        return event;
    }

    private static KeyEvent keyEvent(JSONObject request, int displayId) throws BridgeError {
        String actionName = request.optString("action", "");
        int action;
        if ("down".equals(actionName)) {
            action = KeyEvent.ACTION_DOWN;
        } else if ("up".equals(actionName)) {
            action = KeyEvent.ACTION_UP;
        } else {
            throw BridgeError.badRequest("key action must be down or up");
        }
        int keyCode;
        try {
            keyCode = request.getInt("keyCode");
        } catch (JSONException e) {
            throw BridgeError.badRequest("keyCode is required");
        }
        if (keyCode <= KeyEvent.KEYCODE_UNKNOWN || keyCode > KeyEvent.getMaxKeyCode()) {
            throw BridgeError.badRequest("keyCode is out of range");
        }
        long now = SystemClock.uptimeMillis();
        return KeyEvent.obtain(
                now,
                now,
                action,
                keyCode,
                Math.max(0, request.optInt("repeatCount", 0)),
                request.optInt("metaState", 0),
                0,
                request.optInt("scanCode", 0),
                0,
                InputDevice.SOURCE_KEYBOARD,
                displayId,
                request.optString("characters", null));
    }
}
