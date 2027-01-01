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

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.nio.ByteBuffer;
import java.util.HashSet;
import java.util.Set;

/** Injects host pointer, multi-touch/stylus, scroll, keyboard, and IME UTF-8 text input into one window's display and UID. */
final class InputInjector {
    static final class State {
        private long downTime;
        private boolean pointerDown;
        private long touchDownTime;
        private boolean touchDown;

        void reset() {
            downTime = 0;
            pointerDown = false;
            touchDownTime = 0;
            touchDown = false;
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
        long previousTouchDownTime = state.touchDownTime;
        boolean previousTouchDown = state.touchDown;
        InputEvent event;
        boolean pointer = "pointer".equals(kind);
        boolean touch = "touch".equals(kind);
        boolean scroll = "scroll".equals(kind);
        if (pointer) {
            event = pointerEvent(request, displayId, width, height, state);
        } else if (touch) {
            event = touchEvent(request, displayId, width, height, state);
        } else if (scroll) {
            event = scrollEvent(request, displayId, width, height);
        } else if ("key".equals(kind)) {
            event = keyEvent(request, displayId);
        } else if ("gamepad".equals(kind)) {
            event = gamepadEvent(request, displayId);
        } else {
            throw BridgeError.badRequest(
                    "input kind must be pointer, touch, scroll, key, text or gamepad");
        }
        try {
            int syncMode = (scroll || (fastPointerMoves && (pointer || touch)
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
            if (touch) {
                state.touchDownTime = previousTouchDownTime;
                state.touchDown = previousTouchDown;
            }
            throw e;
        } catch (SecurityException | IllegalArgumentException | IllegalStateException e) {
            if (pointer) {
                state.downTime = previousDownTime;
                state.pointerDown = previousPointerDown;
            }
            if (touch) {
                state.touchDownTime = previousTouchDownTime;
                state.touchDown = previousTouchDown;
            }
            throw new BridgeError("INPUT_REJECTED",
                    "cannot inject input for display " + displayId + ": " + e.getMessage(), false);
        } catch (RuntimeException e) {
            if (pointer) {
                state.downTime = previousDownTime;
                state.pointerDown = previousPointerDown;
            }
            if (touch) {
                state.touchDownTime = previousTouchDownTime;
                state.touchDown = previousTouchDown;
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
        MotionEvent.PointerProperties prop = new MotionEvent.PointerProperties();
        prop.id = 0;
        prop.toolType = MotionEvent.TOOL_TYPE_FINGER;
        MotionEvent.PointerCoords coord = new MotionEvent.PointerCoords();
        coord.x = x;
        coord.y = y;
        coord.pressure = clampedPressure;
        coord.size = 1.0f;
        MotionEvent event = MotionEvent.obtain(
                state.downTime,
                now,
                MotionEvent.ACTION_MOVE,
                1,
                new MotionEvent.PointerProperties[] {prop},
                new MotionEvent.PointerCoords[] {coord},
                KeyEvent.normalizeMetaState(metaState),
                0,
                1.0f,
                1.0f,
                0,
                0,
                InputDevice.SOURCE_TOUCHSCREEN,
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
                KeyEvent.normalizeMetaState(metaState),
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

    /** Protocol v1.7 zero-JSON multi-finger / stylus ACTION_MOVE fast input. */
    void injectFastTouchMove(int displayId, int targetUid, int width, int height,
            int sourceCode, int pointerCount, int metaState, ByteBuffer pointerData, State state) {
        if (!state.touchDown || pointerCount < 1 || pointerCount > Protocol.MAX_TOUCH_POINTERS) {
            return;
        }
        MotionEvent.PointerProperties[] props = new MotionEvent.PointerProperties[pointerCount];
        MotionEvent.PointerCoords[] coords = new MotionEvent.PointerCoords[pointerCount];
        for (int i = 0; i < pointerCount; i++) {
            int pointerId = pointerData.getShort() & 0xffff;
            int toolCode = pointerData.get() & 0xff;
            pointerData.get(); // reserved
            float x = pointerData.getFloat();
            float y = pointerData.getFloat();
            float pressure = pointerData.getFloat();
            float touchMajor = pointerData.getFloat();
            float touchMinor = pointerData.getFloat();
            float tilt = pointerData.getFloat();
            if (!Float.isFinite(x) || !Float.isFinite(y)
                    || x < 0f || y < 0f || x > width || y > height) {
                return;
            }
            MotionEvent.PointerProperties p = new MotionEvent.PointerProperties();
            p.id = pointerId;
            p.toolType = decodeBinaryToolType(toolCode);
            props[i] = p;

            MotionEvent.PointerCoords c = new MotionEvent.PointerCoords();
            c.x = x;
            c.y = y;
            c.pressure = (Float.isFinite(pressure) && pressure > 0f)
                    ? Math.min(pressure, 1.0f) : 1.0f;
            c.size = 1.0f;
            c.touchMajor = (Float.isFinite(touchMajor) && touchMajor >= 0f) ? touchMajor : 0f;
            c.touchMinor = (Float.isFinite(touchMinor) && touchMinor >= 0f) ? touchMinor : 0f;
            if (Float.isFinite(tilt) && tilt > 0f) {
                c.setAxisValue(MotionEvent.AXIS_TILT, Math.min(tilt, (float) (Math.PI / 2.0)));
            }
            coords[i] = c;
        }
        int source = (sourceCode == 1)
                ? (InputDevice.SOURCE_STYLUS | InputDevice.SOURCE_TOUCHSCREEN)
                : InputDevice.SOURCE_TOUCHSCREEN;
        long now = SystemClock.uptimeMillis();
        MotionEvent event = MotionEvent.obtain(
                state.touchDownTime,
                now,
                MotionEvent.ACTION_MOVE,
                pointerCount,
                props,
                coords,
                KeyEvent.normalizeMetaState(metaState),
                0,
                1.0f,
                1.0f,
                0,
                0,
                source,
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

    private static int decodeBinaryToolType(int toolCode) {
        switch (toolCode) {
            case 2:
                return MotionEvent.TOOL_TYPE_STYLUS;
            case 3:
                return MotionEvent.TOOL_TYPE_MOUSE;
            case 4:
                return MotionEvent.TOOL_TYPE_ERASER;
            default:
                return MotionEvent.TOOL_TYPE_FINGER;
        }
    }

    private static int parseToolType(String name) throws BridgeError {
        if (name == null || name.isEmpty() || "finger".equals(name)) {
            return MotionEvent.TOOL_TYPE_FINGER;
        }
        if ("stylus".equals(name)) {
            return MotionEvent.TOOL_TYPE_STYLUS;
        }
        if ("eraser".equals(name)) {
            return MotionEvent.TOOL_TYPE_ERASER;
        }
        if ("mouse".equals(name)) {
            return MotionEvent.TOOL_TYPE_MOUSE;
        }
        throw BridgeError.badRequest("touch toolType must be finger, stylus, eraser or mouse");
    }

    private static MotionEvent touchEvent(JSONObject request, int displayId, int width,
            int height, State state) throws BridgeError {
        JSONArray pointersJson = request.optJSONArray("pointers");
        if (pointersJson == null || pointersJson.length() < 1
                || pointersJson.length() > Protocol.MAX_TOUCH_POINTERS) {
            throw BridgeError.badRequest(
                    "touch pointers must be a JSON array of 1.." + Protocol.MAX_TOUCH_POINTERS);
        }
        int count = pointersJson.length();
        String actionName = request.optString("action", "");
        int actionIndex = request.optInt("actionIndex", 0);
        if (actionIndex < 0 || actionIndex >= count) {
            throw BridgeError.badRequest("touch actionIndex is out of range");
        }
        long now = SystemClock.uptimeMillis();
        long downTime = state.touchDownTime;
        int action;
        switch (actionName) {
            case "down":
                downTime = now;
                action = MotionEvent.ACTION_DOWN;
                break;
            case "pointer_down":
                if (!state.touchDown || count < 2) {
                    throw BridgeError.badRequest(
                            "touch pointer_down requires active touch and >= 2 pointers");
                }
                action = MotionEvent.ACTION_POINTER_DOWN
                        | (actionIndex << MotionEvent.ACTION_POINTER_INDEX_SHIFT);
                break;
            case "move":
                if (!state.touchDown) {
                    throw BridgeError.badRequest("touch move requires a preceding down");
                }
                action = MotionEvent.ACTION_MOVE;
                break;
            case "pointer_up":
                if (!state.touchDown || count < 2) {
                    throw BridgeError.badRequest(
                            "touch pointer_up requires active touch and >= 2 pointers");
                }
                action = MotionEvent.ACTION_POINTER_UP
                        | (actionIndex << MotionEvent.ACTION_POINTER_INDEX_SHIFT);
                break;
            case "up":
                if (!state.touchDown) {
                    throw BridgeError.badRequest("touch up requires a preceding down");
                }
                action = MotionEvent.ACTION_UP;
                break;
            case "cancel":
                if (!state.touchDown) {
                    throw BridgeError.badRequest("touch cancel requires a preceding down");
                }
                action = MotionEvent.ACTION_CANCEL;
                break;
            default:
                throw BridgeError.badRequest(
                        "touch action must be down, pointer_down, move, pointer_up, up or cancel");
        }

        String sourceName = request.optString("source", "touchscreen");
        int source;
        if ("stylus".equals(sourceName)) {
            source = InputDevice.SOURCE_STYLUS | InputDevice.SOURCE_TOUCHSCREEN;
        } else if ("touchscreen".equals(sourceName)) {
            source = InputDevice.SOURCE_TOUCHSCREEN;
        } else {
            throw BridgeError.badRequest("touch source must be touchscreen or stylus");
        }

        MotionEvent.PointerProperties[] props = new MotionEvent.PointerProperties[count];
        MotionEvent.PointerCoords[] coords = new MotionEvent.PointerCoords[count];
        Set<Integer> seenIds = new HashSet<>(count * 2);
        for (int i = 0; i < count; i++) {
            JSONObject item = pointersJson.optJSONObject(i);
            if (item == null) {
                throw BridgeError.badRequest("touch pointer entry must be an object");
            }
            int id;
            double x;
            double y;
            try {
                id = item.getInt("id");
                x = item.getDouble("x");
                y = item.getDouble("y");
            } catch (JSONException e) {
                throw BridgeError.badRequest("touch pointer id, x and y are required");
            }
            if (id < 0 || id > 65535 || !seenIds.add(id)) {
                throw BridgeError.badRequest("touch pointer ids must be unique within 0..65535");
            }
            if (!Double.isFinite(x) || !Double.isFinite(y)
                    || x < 0.0 || y < 0.0 || x > width || y > height) {
                throw BridgeError.badRequest(
                        "touch coordinate must be within 0..width and 0..height");
            }
            MotionEvent.PointerProperties p = new MotionEvent.PointerProperties();
            p.id = id;
            p.toolType = parseToolType(item.optString("toolType", "finger"));
            props[i] = p;

            double rawPressure = item.optDouble("pressure",
                    ("up".equals(actionName) || "cancel".equals(actionName)) ? 0.0 : 1.0);
            float pressure = Double.isFinite(rawPressure)
                    ? (float) Math.max(0.0, Math.min(1.0, rawPressure)) : 1.0f;
            double rawMajor = item.optDouble("touchMajor", 0.0);
            double rawMinor = item.optDouble("touchMinor", rawMajor);
            double rawOrientation = item.optDouble("orientation", 0.0);
            double rawTilt = item.optDouble("tilt", 0.0);

            MotionEvent.PointerCoords c = new MotionEvent.PointerCoords();
            c.x = (float) x;
            c.y = (float) y;
            c.pressure = pressure;
            c.size = pressure > 0f ? 1.0f : 0.0f;
            c.touchMajor = (Double.isFinite(rawMajor) && rawMajor >= 0.0) ? (float) rawMajor : 0f;
            c.touchMinor = (Double.isFinite(rawMinor) && rawMinor >= 0.0) ? (float) rawMinor : 0f;
            c.orientation = Double.isFinite(rawOrientation) ? (float) rawOrientation : 0f;
            if (Double.isFinite(rawTilt) && rawTilt > 0.0) {
                c.setAxisValue(
                        MotionEvent.AXIS_TILT,
                        (float) Math.min(rawTilt, Math.PI / 2.0));
            }
            coords[i] = c;
        }

        MotionEvent event = MotionEvent.obtain(
                downTime,
                now,
                action,
                count,
                props,
                coords,
                KeyEvent.normalizeMetaState(request.optInt("metaState", 0)),
                0,
                1.0f,
                1.0f,
                0,
                0,
                source,
                displayId,
                0);
        if ("down".equals(actionName)) {
            state.touchDown = true;
            state.touchDownTime = now;
        } else if ("up".equals(actionName) || "cancel".equals(actionName)) {
            state.touchDown = false;
            state.touchDownTime = 0;
        }
        return event;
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
                KeyEvent.normalizeMetaState(request.optInt("metaState", 0)),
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
        MotionEvent.PointerProperties prop = new MotionEvent.PointerProperties();
        prop.id = 0;
        prop.toolType = MotionEvent.TOOL_TYPE_FINGER;
        MotionEvent.PointerCoords coord = new MotionEvent.PointerCoords();
        coord.x = (float) x;
        coord.y = (float) y;
        coord.pressure = pressure;
        coord.size = pressure == 0 ? 0.0f : 1.0f;
        MotionEvent event = MotionEvent.obtain(
                downTime,
                now,
                action,
                1,
                new MotionEvent.PointerProperties[] {prop},
                new MotionEvent.PointerCoords[] {coord},
                KeyEvent.normalizeMetaState(request.optInt("metaState", 0)),
                0,
                1.0f,
                1.0f,
                0,
                0,
                InputDevice.SOURCE_TOUCHSCREEN,
                displayId,
                0);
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
                KeyEvent.normalizeMetaState(request.optInt("metaState", 0)),
                KeyCharacterMap.VIRTUAL_KEYBOARD,
                request.optInt("scanCode", 0),
                0,
                InputDevice.SOURCE_KEYBOARD,
                displayId,
                request.optString("characters", null));
    }

    /** Protocol v1.12 zero-JSON fast gamepad analog stick/trigger/hat motion event. */
    void injectFastGamepad(int displayId, int targetUid, int controllerId,
            float axisX, float axisY, float axisZ, float axisRz,
            float axisLTrigger, float axisRTrigger, float axisHatX, float axisHatY) {
        if (controllerId < 0 || controllerId > 3
                || !Float.isFinite(axisX) || !Float.isFinite(axisY)
                || !Float.isFinite(axisZ) || !Float.isFinite(axisRz)
                || !Float.isFinite(axisLTrigger) || !Float.isFinite(axisRTrigger)
                || !Float.isFinite(axisHatX) || !Float.isFinite(axisHatY)) {
            return;
        }
        MotionEvent event = buildGamepadMotionEvent(
                displayId,
                controllerId,
                clampUnitSigned(axisX),
                clampUnitSigned(axisY),
                clampUnitSigned(axisZ),
                clampUnitSigned(axisRz),
                clampUnitUnsigned(axisLTrigger),
                clampUnitUnsigned(axisRTrigger),
                clampUnitSigned(axisHatX),
                clampUnitSigned(axisHatY));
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

    private static float clampUnitSigned(float v) {
        return Math.max(-1.0f, Math.min(1.0f, v));
    }

    private static float clampUnitUnsigned(float v) {
        return Math.max(0.0f, Math.min(1.0f, v));
    }

    private static float readGamepadAxis(JSONObject request, String field, float min, float max)
            throws BridgeError {
        double v = request.optDouble(field, 0.0);
        if (!Double.isFinite(v) || v < min - 0.001 || v > max + 0.001) {
            throw BridgeError.badRequest(field + " must be finite in [" + min + ", " + max + "]");
        }
        return (float) Math.max(min, Math.min(max, v));
    }

    private static MotionEvent buildGamepadMotionEvent(int displayId, int controllerId,
            float axisX, float axisY, float axisZ, float axisRz,
            float axisLTrigger, float axisRTrigger, float axisHatX, float axisHatY) {
        MotionEvent.PointerProperties prop = new MotionEvent.PointerProperties();
        prop.id = 0;
        prop.toolType = MotionEvent.TOOL_TYPE_UNKNOWN;
        MotionEvent.PointerCoords coord = new MotionEvent.PointerCoords();
        coord.setAxisValue(MotionEvent.AXIS_X, axisX);
        coord.setAxisValue(MotionEvent.AXIS_Y, axisY);
        coord.setAxisValue(MotionEvent.AXIS_Z, axisZ);
        coord.setAxisValue(MotionEvent.AXIS_RZ, axisRz);
        coord.setAxisValue(MotionEvent.AXIS_LTRIGGER, axisLTrigger);
        coord.setAxisValue(MotionEvent.AXIS_RTRIGGER, axisRTrigger);
        coord.setAxisValue(MotionEvent.AXIS_BRAKE, axisLTrigger);
        coord.setAxisValue(MotionEvent.AXIS_GAS, axisRTrigger);
        coord.setAxisValue(MotionEvent.AXIS_HAT_X, axisHatX);
        coord.setAxisValue(MotionEvent.AXIS_HAT_Y, axisHatY);
        long now = SystemClock.uptimeMillis();
        return MotionEvent.obtain(
                now,
                now,
                MotionEvent.ACTION_MOVE,
                1,
                new MotionEvent.PointerProperties[] {prop},
                new MotionEvent.PointerCoords[] {coord},
                0,
                0,
                1.0f,
                1.0f,
                controllerId + 1,
                0,
                InputDevice.SOURCE_JOYSTICK | InputDevice.SOURCE_GAMEPAD,
                displayId,
                0);
    }

    private static InputEvent gamepadEvent(JSONObject request, int displayId) throws BridgeError {
        int controllerId = request.optInt("controllerId", 0);
        if (controllerId < 0 || controllerId > 3) {
            throw BridgeError.badRequest("gamepad controllerId must be 0..3");
        }
        String actionName = request.optString("action", "");
        if ("button_down".equals(actionName) || "button_up".equals(actionName)) {
            int keyCode;
            try {
                keyCode = request.getInt("keyCode");
            } catch (JSONException e) {
                throw BridgeError.badRequest("gamepad button event requires keyCode");
            }
            if (keyCode <= KeyEvent.KEYCODE_UNKNOWN || keyCode > KeyEvent.getMaxKeyCode()) {
                throw BridgeError.badRequest("gamepad keyCode is out of range");
            }
            int action = "button_down".equals(actionName)
                    ? KeyEvent.ACTION_DOWN : KeyEvent.ACTION_UP;
            int source = (keyCode >= KeyEvent.KEYCODE_DPAD_UP
                    && keyCode <= KeyEvent.KEYCODE_DPAD_CENTER)
                    ? (InputDevice.SOURCE_GAMEPAD | InputDevice.SOURCE_DPAD)
                    : InputDevice.SOURCE_GAMEPAD;
            long now = SystemClock.uptimeMillis();
            return KeyEvent.obtain(
                    now,
                    now,
                    action,
                    keyCode,
                    Math.max(0, request.optInt("repeatCount", 0)),
                    0,
                    controllerId + 1,
                    0,
                    0,
                    source,
                    displayId,
                    null);
        }
        if ("motion".equals(actionName)) {
            return buildGamepadMotionEvent(
                    displayId,
                    controllerId,
                    readGamepadAxis(request, "axisX", -1.0f, 1.0f),
                    readGamepadAxis(request, "axisY", -1.0f, 1.0f),
                    readGamepadAxis(request, "axisZ", -1.0f, 1.0f),
                    readGamepadAxis(request, "axisRz", -1.0f, 1.0f),
                    readGamepadAxis(request, "axisLTrigger", 0.0f, 1.0f),
                    readGamepadAxis(request, "axisRTrigger", 0.0f, 1.0f),
                    readGamepadAxis(request, "axisHatX", -1.0f, 1.0f),
                    readGamepadAxis(request, "axisHatY", -1.0f, 1.0f));
        }
        throw BridgeError.badRequest("gamepad action must be button_down, button_up or motion");
    }
}
