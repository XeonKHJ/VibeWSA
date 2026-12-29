package org.wsa.bridge;

import android.app.Application;

/** Persistent process entry point: starts the host bridge listener. */
public final class BridgeApplication extends Application {
    @Override
    public void onCreate() {
        super.onCreate();
        WsaImeService.ensureEnabledAndSelected(this);
        new BridgeServer(this).start();
    }
}
