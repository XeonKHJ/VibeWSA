package org.wsa.bridge;

import android.content.Context;
import android.content.pm.PackageManager;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.VmSocketAddress;
import android.util.Log;

import java.io.FileDescriptor;
import java.net.SocketException;

/** Accepts host connections on the bridge AF_VSOCK control port and keeps one active session. */
final class BridgeServer {
    private static final String TAG = "WsaBridge";

    private final AppOperations operations;
    private final String serverName;
    private BridgeSession active;
    private int liveConnections;

    BridgeServer(Context context) {
        operations = new AppOperations(context);
        String version = "?";
        try {
            version = context.getPackageManager()
                    .getPackageInfo(context.getPackageName(), 0).versionName;
        } catch (PackageManager.NameNotFoundException ignored) {
            // Own package is always present.
        }
        serverName = context.getPackageName() + "/" + version;
    }

    void start() {
        Thread controlThread = new Thread(this::acceptLoop, "wsa-bridge-accept");
        controlThread.setDaemon(true);
        controlThread.start();
    }

    synchronized void activate(BridgeSession session) {
        if (active != null && active != session) {
            active.replace();
        }
        active = session;
    }

    synchronized void sessionEnded(BridgeSession session) {
        if (active == session) {
            active = null;
        }
        liveConnections--;
    }

    private void acceptLoop() {
        FileDescriptor listener = null;
        while (listener == null) {
            try {
                listener = listen(Protocol.VSOCK_PORT);
            } catch (ErrnoException | SocketException e) {
                Log.w(TAG, "cannot listen on vsock port " + Protocol.VSOCK_PORT + ": "
                        + e.getMessage() + "; retrying");
                SystemClock.sleep(2000);
            }
        }
        Log.i(TAG, "listening on vsock port " + Protocol.VSOCK_PORT + " as " + serverName);
        while (true) {
            FileDescriptor client;
            try {
                client = Os.accept(listener, null);
            } catch (ErrnoException | SocketException e) {
                Log.w(TAG, "accept failed: " + e.getMessage());
                SystemClock.sleep(200);
                continue;
            }
            synchronized (this) {
                if (liveConnections >= Protocol.MAX_CONNECTIONS) {
                    Log.w(TAG, "rejecting connection: " + liveConnections + " already open");
                    closeQuietly(client);
                    continue;
                }
                liveConnections++;
            }
            try {
                Connection connection = new Connection(client);
                new Thread(new BridgeSession(this, connection, operations, serverName),
                        "wsa-bridge-session").start();
            } catch (ErrnoException e) {
                Log.w(TAG, "cannot configure connection: " + e.getMessage());
                closeQuietly(client);
                synchronized (this) {
                    liveConnections--;
                }
            }
        }
    }

    private static FileDescriptor listen(int port) throws ErrnoException, SocketException {
        FileDescriptor fd = Os.socket(OsConstants.AF_VSOCK,
                OsConstants.SOCK_STREAM | OsConstants.SOCK_CLOEXEC, 0);
        boolean listening = false;
        try {
            Os.bind(fd, new VmSocketAddress(port, OsConstants.VMADDR_CID_ANY));
            Os.listen(fd, Protocol.MAX_CONNECTIONS);
            listening = true;
            return fd;
        } finally {
            if (!listening) {
                closeQuietly(fd);
            }
        }
    }

    private static void closeQuietly(FileDescriptor fd) {
        try {
            Os.close(fd);
        } catch (ErrnoException ignored) {
            // Nothing to release.
        }
    }
}
