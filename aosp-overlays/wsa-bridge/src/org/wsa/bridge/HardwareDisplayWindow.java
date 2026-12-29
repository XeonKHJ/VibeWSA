package org.wsa.bridge;

import android.content.Context;
import android.graphics.Point;
import android.hardware.display.DisplayManager;
import android.os.RemoteException;
import android.os.SystemClock;
import android.os.UserHandle;
import android.util.Log;
import android.view.Display;
import android.view.DisplayAddress;
import android.view.IWindowManager;
import android.view.WindowManagerGlobal;

/**
 * Binds a host window to a hotplugged virtio-gpu hardware display (scanoutId 1..15)
 * whose pixels flow directly out of gfxstream via cross-process zero-copy NT Handles.
 */
final class HardwareDisplayWindow implements AutoCloseable {
    private static final String TAG = "WsaBridge";

    static final class DisplaySpec {
        final int scanoutId;
        final int width;
        final int height;
        final int densityDpi;
        final int frameRate;

        DisplaySpec(int scanoutId, int width, int height, int densityDpi, int frameRate) {
            this.scanoutId = scanoutId;
            this.width = width;
            this.height = height;
            this.densityDpi = densityDpi;
            this.frameRate = frameRate;
        }
    }

    static final class GeometryState {
        final DisplaySpec spec;
        final int geometryVersion;
        final boolean streamReset;

        GeometryState(DisplaySpec spec, int geometryVersion, boolean streamReset) {
            this.spec = spec;
            this.geometryVersion = geometryVersion;
            this.streamReset = streamReset;
        }
    }

    private final DisplayManager displayManager;
    private final int windowId;
    private final int scanoutId;
    private final int displayId;
    private final Object stateLock = new Object();

    private DisplaySpec currentSpec;
    private int geometryVersion = 1;
    private boolean closed;

    HardwareDisplayWindow(Context context, int windowId, DisplaySpec spec) throws BridgeError {
        this.displayManager = context.getSystemService(DisplayManager.class);
        if (this.displayManager == null) {
            throw new BridgeError("INTERNAL", "DisplayManager is unavailable", false);
        }
        this.windowId = windowId;
        this.scanoutId = spec.scanoutId;
        Display matched = waitForHardwareDisplay(spec.scanoutId, spec.width, spec.height,
                Protocol.DISPLAY_HOTPLUG_TIMEOUT_MS);
        this.displayId = matched.getDisplayId();
        applyForcedDensity(this.displayId, spec.densityDpi);
        this.currentSpec = spec;
        Log.i(TAG, "bound window " + windowId + " to hardware displayId=" + displayId
                + " scanoutId=" + scanoutId + " geometry=" + spec.width + "x" + spec.height
                + "@" + spec.densityDpi + "dpi " + spec.frameRate + "Hz (zero-copy)");
    }

    int displayId() {
        return displayId;
    }

    int scanoutId() {
        return scanoutId;
    }

    int geometryVersion() {
        synchronized (stateLock) {
            return geometryVersion;
        }
    }

    GeometryState waitForGeometry(int width, int height, int densityDpi) throws BridgeError {
        DisplaySpec current;
        synchronized (stateLock) {
            if (closed) {
                throw BridgeError.invalidWindow("hardware display window has been closed");
            }
            current = currentSpec;
            if (current.width == width
                    && current.height == height
                    && current.densityDpi == densityDpi) {
                return new GeometryState(current, geometryVersion, false);
            }
        }

        // Host has already issued crosvm WSA_DISPLAY_CTRL_PIPE resize; wait for Android
        // SurfaceFlinger / DisplayManager to apply the in-place HWC3 reconnect resize.
        long deadline = SystemClock.uptimeMillis() + Protocol.DISPLAY_HOTPLUG_TIMEOUT_MS;
        Point actual = new Point();
        boolean matchedSize = false;
        while (SystemClock.uptimeMillis() < deadline) {
            Display display = displayManager.getDisplay(displayId);
            if (display != null) {
                display.getRealSize(actual);
                if (actual.x == width && actual.y == height) {
                    matchedSize = true;
                    break;
                }
            }
            SystemClock.sleep(50);
        }
        if (!matchedSize) {
            throw new BridgeError(
                    "INTERNAL",
                    "hardware display " + displayId + " (scanout " + scanoutId
                            + ") did not reach " + width + "x" + height
                            + " within " + Protocol.DISPLAY_HOTPLUG_TIMEOUT_MS
                            + "ms (last=" + actual.x + "x" + actual.y + ")",
                    false);
        }
        applyForcedDensity(displayId, densityDpi);

        synchronized (stateLock) {
            if (closed) {
                throw BridgeError.invalidWindow("hardware display window closed during resize");
            }
            currentSpec = new DisplaySpec(
                    scanoutId, width, height, densityDpi, currentSpec.frameRate);
            geometryVersion++;
            Log.i(TAG, "window " + windowId + " hardware displayId=" + displayId
                    + " synced geometry=" + width + "x" + height + "@" + densityDpi
                    + " version=" + geometryVersion);
            return new GeometryState(currentSpec, geometryVersion, false);
        }
    }

    private Display waitForHardwareDisplay(int targetScanoutId, int expectedWidth,
            int expectedHeight, long timeoutMs) throws BridgeError {
        long deadline = SystemClock.uptimeMillis() + timeoutMs;
        String lastSeen = "";
        Point size = new Point();
        while (SystemClock.uptimeMillis() < deadline) {
            Display[] displays = displayManager.getDisplays();
            StringBuilder summary = new StringBuilder();
            for (Display display : displays) {
                int id = display.getDisplayId();
                DisplayAddress address = display.getAddress();
                int port = (address != null) ? address.getPort() : DisplayAddress.INVALID_PORT;
                display.getRealSize(size);
                if (summary.length() > 0) {
                    summary.append("; ");
                }
                summary.append("id=").append(id)
                        .append(" port=").append(port)
                        .append(" size=").append(size.x).append("x").append(size.y);
                if (id != Display.DEFAULT_DISPLAY && port == targetScanoutId) {
                    if (expectedWidth <= 0 || expectedHeight <= 0
                            || (size.x == expectedWidth && size.y == expectedHeight)) {
                        return display;
                    }
                }
            }
            lastSeen = summary.toString();
            SystemClock.sleep(50);
        }
        throw new BridgeError(
                "LAUNCH_FAILED",
                "hardware display for scanoutId=" + targetScanoutId
                        + " (" + expectedWidth + "x" + expectedHeight
                        + ") did not appear within " + timeoutMs + "ms; displays=[" + lastSeen + "]",
                false);
    }

    private static void applyForcedDensity(int displayId, int densityDpi) {
        try {
            IWindowManager wm = WindowManagerGlobal.getWindowManagerService();
            if (wm != null) {
                wm.setForcedDisplayDensityForUser(displayId, densityDpi, UserHandle.myUserId());
            }
        } catch (RemoteException | RuntimeException e) {
            Log.w(TAG, "setForcedDisplayDensityForUser failed on display " + displayId
                    + " dpi=" + densityDpi + ": " + e.getMessage());
        }
    }

    @Override
    public void close() {
        synchronized (stateLock) {
            if (closed) {
                return;
            }
            closed = true;
        }
        try {
            IWindowManager wm = WindowManagerGlobal.getWindowManagerService();
            if (wm != null) {
                wm.clearForcedDisplayDensityForUser(displayId, UserHandle.myUserId());
            }
        } catch (RemoteException | RuntimeException e) {
            Log.w(TAG, "clearForcedDisplayDensityForUser failed on display " + displayId
                    + ": " + e.getMessage());
        }
    }
}
