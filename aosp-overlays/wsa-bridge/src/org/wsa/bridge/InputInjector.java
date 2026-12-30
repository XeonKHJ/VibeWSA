package org.wsa.bridge;

import android.content.Context;
import android.hardware.input.InputManager;
import android.os.InputEventInjectionSync;
import android.os.SystemClock;
import android.view.Display;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.MotionEvent;

import org.json.JSONException;
import org.json.JSONObject;

/** Injects host pointer, scroll, keyboard, and IME UTF-8 text input into one window's display and UID. */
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

    void inject(JSONObject request, int displayId, int targetUid, String targetPackage,
            int width, int height, State state, boolean fastPointerMoves) throws BridgeError {
        String kind = request.optString("kind", "");
        if ("text".equals(kind)) {
            injectText(request, displayId, targetUid, targetPackage);
            return;
        }
        long previousDownTime = state.downTime;
        boolean previousPointerDown = state.pointerDown;
        InputEvent event;
        boolean pointer = "pointer".equals(kind);
        boolean scroll = "scroll".equals(kind);
        if (pointer) {
            event = pointerEvent(request, displayId, width, height, state);
        } else if (scroll) {
            event = scrollEvent(request, displayId, width, height);
        } else if ("key".equals(kind)) {
            event = keyEvent(request, displayId);
        } else {
            throw BridgeError.badRequest("input kind must be pointer, scroll, key or text");
        }
        try {
            int syncMode = (scroll || (fastPointerMoves && pointer
                    && "move".equals(request.optString("action", ""))))
                    ? InputEventInjectionSync.WAIT_FOR_RESULT
                    : InputEventInjectionSync.WAIT_FOR_FINISHED;
            // Each WHP window owns an exclusive hardware displayId != DEFAULT_DISPLAY.
            // Display-scoped injection guarantees zero cross-window leakage while allowing
            // legitimate cross-UID child activities/dialogs inside the window (e.g. Settings Search,
            // PermissionController, DocumentsUI). Keep targetUid scoping on DEFAULT_DISPLAY.
            boolean injected = (displayId != Display.DEFAULT_DISPLAY)
                    ? inputManager.injectInputEvent(event, syncMode)
                    : inputManager.injectInputEvent(event, syncMode, targetUid);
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

    /** Protocol v1.6 zero-JSON fast pointer move (silent drop if pointer is not down or out of bounds). */
    void injectFastPointerMove(int displayId, int targetUid, int width, int height,
            float x, float y, float pressure, int metaState, State state) {
        if (!state.pointerDown || !Float.isFinite(x) || !Float.isFinite(y)
                || x < 0f || y < 0f || x > width || y > height) {
            return;
        }
        long now = SystemClock.uptimeMillis();
        float clampedPressure = (Float.isFinite(pressure) && pressure > 0f)
                ? Math.min(pressure, 1.0f) : 1.0f;
        MotionEvent event = MotionEvent.obtain(
                state.downTime,
                now,
                MotionEvent.ACTION_MOVE,
                x,
                y,
                clampedPressure,
                1.0f,
                metaState,
                1.0f,
                1.0f,
                0,
                0,
                InputDevice.SOURCE_TOUCHSCREEN,
                displayId);
        try {
            if (displayId != Display.DEFAULT_DISPLAY) {
                inputManager.injectInputEvent(event, InputEventInjectionSync.WAIT_FOR_RESULT);
            } else {
                inputManager.injectInputEvent(
                        event, InputEventInjectionSync.WAIT_FOR_RESULT, targetUid);
            }
        } finally {
            event.recycle();
        }
    }

    /** Protocol v1.6 zero-JSON fast scroll wheel event. */
    void injectFastScroll(int displayId, int targetUid, int width, int height,
            float x, float y, float vScroll, float hScroll, int metaState) {
        if (!Float.isFinite(x) || !Float.isFinite(y) || x < 0f || y < 0f
                || x > width || y > height) {
            return;
        }
        if (!Float.isFinite(vScroll) || !Float.isFinite(hScroll)
                || Math.abs(vScroll) > 100f || Math.abs(hScroll) > 100f
                || (vScroll == 0f && hScroll == 0f)) {
            return;
        }
        MotionEvent.PointerProperties prop = new MotionEvent.PointerProperties();
        prop.id = 0;
        prop.toolType = MotionEvent.TOOL_TYPE_MOUSE;
        MotionEvent.PointerCoords coord = new MotionEvent.PointerCoords();
        coord.x = x;
        coord.y = y;
        coord.pressure = 0.0f;
        coord.size = 0.0f;
        coord.setAxisValue(MotionEvent.AXIS_VSCROLL, vScroll);
        coord.setAxisValue(MotionEvent.AXIS_HSCROLL, hScroll);
        long now = SystemClock.uptimeMillis();
        MotionEvent event = MotionEvent.obtain(
                now,
                now,
                MotionEvent.ACTION_SCROLL,
                1,
                new MotionEvent.PointerProperties[] {prop},
                new MotionEvent.PointerCoords[] {coord},
                metaState,
                0,
                1.0f,
                1.0f,
                0,
                0,
                InputDevice.SOURCE_MOUSE,
                displayId,
                0);
        try {
            if (displayId != Display.DEFAULT_DISPLAY) {
                inputManager.injectInputEvent(event, InputEventInjectionSync.WAIT_FOR_RESULT);
            } else {
                inputManager.injectInputEvent(
                        event, InputEventInjectionSync.WAIT_FOR_RESULT, targetUid);
            }
        } finally {
            event.recycle();
        }
    }

    private void injectText(JSONObject request, int displayId, int targetUid, String targetPackage)
            throws BridgeError {
        String text = request.optString("text", "");
        if (text.isEmpty() || text.length() > Protocol.MAX_INPUT_TEXT_LENGTH) {
            throw BridgeError.badRequest(
                    "text must be 1.." + Protocol.MAX_INPUT_TEXT_LENGTH + " characters");
        }
        // Primary path: headless WsaImeService commits full Unicode (Chinese, emoji, symbols) directly.
        if (WsaImeService.commitText(displayId, targetPackage, text)) {
            return;
        }
        // Fallback when no Android InputConnection is active (e.g. non-text custom canvas):
        // synthesize physical KeyEvents for ASCII characters routed to (displayId, targetUid).
        KeyCharacterMap kcm = KeyCharacterMap.load(KeyCharacterMap.VIRTUAL_KEYBOARD);
        KeyEvent[] events = kcm.getEvents(text.toCharArray());
        if (events == null || events.length == 0) {
            throw new BridgeError(
                    "INPUT_REJECTED",
                    "no active text InputConnection for non-ASCII text on display " + displayId,
                    false);
        }
        long now = SystemClock.uptimeMillis();
        for (KeyEvent src : events) {
            KeyEvent ev = KeyEvent.obtain(
                    now,
                    now,
                    src.getAction(),
                    src.getKeyCode(),
                    src.getRepeatCount(),
                    src.getMetaState(),
                    src.getDeviceId(),
                    src.getScanCode(),
                    src.getFlags(),
                    InputDevice.SOURCE_KEYBOARD,
                    displayId,
                    null);
            try {
                boolean ok = (displayId != Display.DEFAULT_DISPLAY)
                        ? inputManager.injectInputEvent(
                                ev, InputEventInjectionSync.WAIT_FOR_FINISHED)
                        : inputManager.injectInputEvent(
                                ev, InputEventInjectionSync.WAIT_FOR_FINISHED, targetUid);
                if (!ok) {
                    throw new BridgeError("INPUT_REJECTED",
                            "InputManager rejected text key fallback on display " + displayId,
                            false);
                }
            } catch (SecurityException | IllegalArgumentException | IllegalStateException e) {
                throw new BridgeError("INPUT_REJECTED",
                        "cannot inject text fallback on display " + displayId + ": "
                                + e.getMessage(),
                        false);
            } finally {
                ev.recycle();
            }
        }
    }

    private static MotionEvent scrollEvent(JSONObject request, int displayId, int width,
            int height) throws BridgeError {
        double x;
        double y;
        try {
            x = request.getDouble("x");
            y = request.getDouble("y");
        } catch (JSONException e) {
            throw BridgeError.badRequest("scroll x and y are required");
        }
        if (!Double.isFinite(x) || !Double.isFinite(y) || x < 0 || y < 0
                || x > width || y > height) {
            throw BridgeError.badRequest(
                    "scroll coordinate must be within 0..width and 0..height");
        }
        double vScroll = request.optDouble("vScroll", 0.0);
        double hScroll = request.optDouble("hScroll", 0.0);
        if (!Double.isFinite(vScroll) || !Double.isFinite(hScroll)
                || Math.abs(vScroll) > 100.0 || Math.abs(hScroll) > 100.0
                || (vScroll == 0.0 && hScroll == 0.0)) {
            throw BridgeError.badRequest(
                    "scroll requires finite non-zero vScroll or hScroll within -100..100");
        }
        MotionEvent.PointerProperties prop = new MotionEvent.PointerProperties();
        prop.id = 0;
        prop.toolType = MotionEvent.TOOL_TYPE_MOUSE;
        MotionEvent.PointerCoords coord = new MotionEvent.PointerCoords();
        coord.x = (float) x;
        coord.y = (float) y;
        coord.pressure = 0.0f;
        coord.size = 0.0f;
        coord.setAxisValue(MotionEvent.AXIS_VSCROLL, (float) vScroll);
        coord.setAxisValue(MotionEvent.AXIS_HSCROLL, (float) hScroll);
        long now = SystemClock.uptimeMillis();
        return MotionEvent.obtain(
                now,
                now,
                MotionEvent.ACTION_SCROLL,
                1,
                new MotionEvent.PointerProperties[] {prop},
                new MotionEvent.PointerCoords[] {coord},
                request.optInt("metaState", 0),
                0,
                1.0f,
                1.0f,
                0,
                0,
                InputDevice.SOURCE_MOUSE,
                displayId,
                0);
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
