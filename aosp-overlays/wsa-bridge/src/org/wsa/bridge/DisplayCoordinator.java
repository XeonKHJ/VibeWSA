package org.wsa.bridge;

import org.json.JSONException;
import org.json.JSONObject;

/** Validates hardware display geometry specifications and coordinates in-place WHP resizes. */
final class DisplayCoordinator {
    HardwareDisplayWindow.DisplaySpec parseDisplaySpecForOpen(
            JSONObject request, int protocolMinor) throws BridgeError {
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

    JSONObject updateGeometry(JSONObject request, int protocolMinor, WindowRegistry registry)
            throws BridgeError {
        if (protocolMinor < 2) {
            throw new BridgeError(
                    "NOT_IMPLEMENTED",
                    "UpdateGeometry requires negotiated protocol minor 2",
                    false);
        }
        int windowId = TaskController.windowId(request);
        WindowRegistry.WindowRecord record = registry.require(windowId);
        if (record.displayWindow == null) {
            throw BridgeError.badRequest("geometry requires a WHP hardware display window");
        }
        int expected = intField(request, "expectedGeometryVersion");
        if (expected < 1) {
            throw BridgeError.badRequest("expectedGeometryVersion must be positive");
        }
        registry.verifyGeometryVersion(record, expected);

        int width = validatedDimension(request, "width");
        int height = validatedDimension(request, "height");
        if ((long) width * height > Protocol.MAX_DISPLAY_PIXELS) {
            throw BridgeError.badRequest("display dimensions exceed pixel limit");
        }
        int densityDpi = validatedDensity(request);

        HardwareDisplayWindow.GeometryState state =
                record.displayWindow.waitForGeometry(width, height, densityDpi);
        registry.applyGeometryState(record, state);
        try {
            return new JSONObject()
                    .put("windowId", windowId)
                    .put("width", state.spec.width)
                    .put("height", state.spec.height)
                    .put("densityDpi", state.spec.densityDpi)
                    .put("displayId", record.displayId)
                    .put("geometryVersion", state.geometryVersion)
                    .put("streamReset", state.streamReset);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    static int validatedDimension(JSONObject request, String name) throws BridgeError {
        int value = intField(request, name);
        if (value < Protocol.MIN_DISPLAY_DIMENSION || value > Protocol.MAX_DISPLAY_DIMENSION) {
            throw BridgeError.badRequest(name + " is out of range");
        }
        return value;
    }

    static int validatedDensity(JSONObject request) throws BridgeError {
        int densityDpi = intField(request, "densityDpi");
        if (densityDpi < Protocol.MIN_DISPLAY_DENSITY
                || densityDpi > Protocol.MAX_DISPLAY_DENSITY) {
            throw BridgeError.badRequest("densityDpi is out of range");
        }
        return densityDpi;
    }

    static int intField(JSONObject request, String name) throws BridgeError {
        Object value = request.opt(name);
        if (!(value instanceof Integer)) {
            throw BridgeError.badRequest(name + " must be an integer");
        }
        return (Integer) value;
    }
}
