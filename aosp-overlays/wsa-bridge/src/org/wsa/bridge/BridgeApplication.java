package org.wsa.bridge;

import android.app.Application;
import android.content.ContentResolver;
import android.provider.Settings;
import android.util.Log;

/** Persistent process entry point: starts the host bridge listener. */
public final class BridgeApplication extends Application {
    private static final String TAG = "WsaBridge";

    @Override
    public void onCreate() {
        super.onCreate();
        ensureProvisionedForLargeScreen();
        WsaImeService.ensureEnabledAndSelected(this);
        WsaNotificationListenerService.ensureEnabled(this);
        new BridgeServer(this).start();
    }

    /**
     * Ensures Settings.Global.DEVICE_PROVISIONED and Settings.Secure.USER_SETUP_COMPLETE are set
     * immediately on fresh userdata so large-screen ActivityEmbedding (which suppresses split mode
     * while SetupWizard / Provision is incomplete) works even on immediate secondary-display
     * window launches right after boot.
     */
    private void ensureProvisionedForLargeScreen() {
        try {
            ContentResolver cr = getContentResolver();
            if (Settings.Global.getInt(cr, Settings.Global.DEVICE_PROVISIONED, 0) == 0) {
                Settings.Global.putInt(cr, Settings.Global.DEVICE_PROVISIONED, 1);
            }
            if (Settings.Secure.getInt(cr, Settings.Secure.USER_SETUP_COMPLETE, 0) == 0) {
                Settings.Secure.putInt(cr, Settings.Secure.USER_SETUP_COMPLETE, 1);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "ensureProvisionedForLargeScreen skipped: " + e.getMessage());
        }
    }
}
