package org.wsa.bridge;

import android.content.ContentResolver;
import android.content.Context;
import android.inputmethodservice.InputMethodService;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.util.Log;
import android.view.Display;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;

import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;

/**
 * Headless guest InputMethodService inside WsaBridge so Windows host IME (Chinese Pinyin,
 * Unicode symbols, emoji) commits UTF-8 text directly into Android EditText / WebView / Compose
 * via InputConnection.commitText() without showing an on-screen Android keyboard.
 */
public final class WsaImeService extends InputMethodService {
    private static final String TAG = "WsaBridge";
    static final String IME_ID = "org.wsa.bridge/.WsaImeService";

    private static volatile WsaImeService sInstance;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());

    @Override
    public void onCreate() {
        super.onCreate();
        sInstance = this;
        Log.i(TAG, "WsaImeService created");
    }

    @Override
    public void onDestroy() {
        if (sInstance == this) {
            sInstance = null;
        }
        super.onDestroy();
    }

    @Override
    public boolean onEvaluateInputViewShown() {
        // Host provides physical keyboard + native Windows IME; never cover the app with a soft keyboard.
        return false;
    }

    @Override
    public boolean onEvaluateFullscreenMode() {
        return false;
    }

    static void ensureEnabledAndSelected(Context context) {
        try {
            ContentResolver cr = context.getContentResolver();
            String enabled = Settings.Secure.getString(cr, Settings.Secure.ENABLED_INPUT_METHODS);
            if (enabled == null || enabled.isEmpty()) {
                Settings.Secure.putString(cr, Settings.Secure.ENABLED_INPUT_METHODS, IME_ID);
            } else if (!containsImeId(enabled, IME_ID)) {
                Settings.Secure.putString(
                        cr, Settings.Secure.ENABLED_INPUT_METHODS, enabled + ":" + IME_ID);
            }
            String currentDefault =
                    Settings.Secure.getString(cr, Settings.Secure.DEFAULT_INPUT_METHOD);
            if (!IME_ID.equals(currentDefault)) {
                Settings.Secure.putString(cr, Settings.Secure.DEFAULT_INPUT_METHOD, IME_ID);
            }
            Log.i(TAG, "WsaImeService enabled and selected as default IME");
        } catch (RuntimeException e) {
            Log.w(TAG, "cannot auto-select WsaImeService: " + e.getMessage());
        }
    }

    private static boolean containsImeId(String enabledList, String imeId) {
        for (String entry : enabledList.split(":")) {
            int semi = entry.indexOf(';');
            String component = semi >= 0 ? entry.substring(0, semi) : entry;
            if (imeId.equals(component)) {
                return true;
            }
        }
        return false;
    }

    /**
     * Commits UTF-8 text into the currently active InputConnection for the focused window display.
     * On dedicated hardware displays (displayId != DEFAULT_DISPLAY), allows cross-UID child
     * activities inside that display (e.g. Settings Search, PermissionController, DocumentsUI)
     * while still refusing cross-display commits when the IME is attached to a different secondary
     * display. On DEFAULT_DISPLAY, enforces exact targetPackageName matching.
     */
    static boolean commitText(int displayId, String targetPackageName, String text) {
        WsaImeService service = sInstance;
        if (service == null || text == null || text.isEmpty()) {
            return false;
        }
        CompletableFuture<Boolean> result = new CompletableFuture<>();
        service.mainHandler.post(() -> {
            try {
                InputConnection ic = service.getCurrentInputConnection();
                if (ic == null) {
                    result.complete(false);
                    return;
                }
                EditorInfo ei = service.getCurrentInputEditorInfo();
                int imeDisplayId = Display.DEFAULT_DISPLAY;
                try {
                    imeDisplayId = service.getDisplayId();
                } catch (RuntimeException ignored) {
                    // Service context may not be attached to a display yet.
                }
                if (displayId != Display.DEFAULT_DISPLAY) {
                    if (imeDisplayId != Display.DEFAULT_DISPLAY && imeDisplayId != displayId) {
                        Log.w(TAG, "WsaImeService refused cross-display text commit: imeDisplay="
                                + imeDisplayId + " targetDisplay=" + displayId);
                        result.complete(false);
                        return;
                    }
                } else if (targetPackageName != null && !targetPackageName.isEmpty()
                        && ei != null && ei.packageName != null
                        && !targetPackageName.equals(ei.packageName)) {
                    Log.w(TAG, "WsaImeService refused cross-package text commit: active="
                            + ei.packageName + " target=" + targetPackageName);
                    result.complete(false);
                    return;
                }
                boolean committed = ic.commitText(text, 1);
                result.complete(committed);
            } catch (RuntimeException e) {
                Log.w(TAG, "WsaImeService commitText failed: " + e.getMessage());
                result.complete(false);
            }
        });
        try {
            return Boolean.TRUE.equals(result.get(2000, TimeUnit.MILLISECONDS));
        } catch (Exception e) {
            return false;
        }
    }
}
