package org.wsa.bridge;

import android.content.Context;
import android.content.pm.PackageManager;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.VmSocketAddress;
import android.util.Log;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.FileDescriptor;
import java.io.IOException;
import java.net.SocketException;
import java.nio.charset.StandardCharsets;

/** Accepts host connections on the bridge vsock port and keeps one active session. */
final class BridgeServer {
    private static final String TAG = "WsaBridge";

    private final AppOperations operations;
    private final String serverName;
    private BridgeSession active;
    private int liveConnections;
    private int liveVideoConnections;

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
        Thread videoThread = new Thread(this::videoAcceptLoop, "wsa-bridge-video-accept");
        videoThread.setDaemon(true);
        videoThread.start();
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

    WindowOutput videoOutput(String requestedSessionId, int windowId) throws BridgeError {
        BridgeSession session;
        synchronized (this) {
            session = active;
        }
        if (session == null) {
            throw BridgeError.invalidWindow("no active host session");
        }
        return session.videoOutput(requestedSessionId, windowId);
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

    private void videoAcceptLoop() {
        FileDescriptor listener = null;
        while (listener == null) {
            try {
                listener = listen(Protocol.VIDEO_VSOCK_PORT);
            } catch (ErrnoException | SocketException e) {
                Log.w(TAG, "cannot listen on video vsock port " + Protocol.VIDEO_VSOCK_PORT
                        + ": " + e.getMessage() + "; retrying");
                SystemClock.sleep(2000);
            }
        }
        Log.i(TAG, "listening on video vsock port " + Protocol.VIDEO_VSOCK_PORT);
        while (true) {
            FileDescriptor client;
            try {
                client = Os.accept(listener, null);
            } catch (ErrnoException | SocketException e) {
                Log.w(TAG, "video accept failed: " + e.getMessage());
                SystemClock.sleep(200);
                continue;
            }
            synchronized (this) {
                if (liveVideoConnections >= Protocol.MAX_CONNECTIONS) {
                    Log.w(TAG, "rejecting video connection: " + liveVideoConnections
                            + " already open");
                    closeQuietly(client);
                    continue;
                }
                liveVideoConnections++;
            }
            MediaStream stream = null;
            try {
                Connection connection = new Connection(client);
                stream = new MediaStream(connection, this::videoConnectionEnded);
                MediaStream attached = stream;
                new Thread(() -> serveVideo(attached), "wsa-bridge-video-session").start();
            } catch (ErrnoException e) {
                Log.w(TAG, "cannot configure video connection: " + e.getMessage());
                closeQuietly(client);
                if (stream != null) {
                    stream.close();
                } else {
                    videoConnectionEnded();
                }
            }
        }
    }

    private void serveVideo(MediaStream stream) {
        int requestId = 0;
        try {
            long deadline = System.currentTimeMillis() + Protocol.HELLO_TIMEOUT_MS;
            Connection.Frame frame = stream.connection.read(deadline);
            if (frame == null) {
                return;
            }
            requestId = frame.requestId;
            if (frame.type != Protocol.STREAM_HELLO || frame.requestId == 0) {
                throw new BridgeError("BAD_REQUEST",
                        "the first video message must be StreamHello with a non-zero requestId",
                        true).withRequestId(frame.requestId);
            }
            String requestedSessionId;
            int windowId;
            Integer expectedGeometryVersion = null;
            try {
                JSONObject request = new JSONObject(
                        new String(frame.payload, StandardCharsets.UTF_8));
                requestedSessionId = request.getString("sessionId");
                windowId = request.getInt("windowId");
                if (request.has("expectedGeometryVersion")) {
                    expectedGeometryVersion = request.getInt("expectedGeometryVersion");
                    if (expectedGeometryVersion < 1) {
                        throw new JSONException("expectedGeometryVersion must be positive");
                    }
                }
            } catch (JSONException e) {
                throw new BridgeError("BAD_REQUEST", "invalid StreamHello: " + e.getMessage(), true)
                        .withRequestId(frame.requestId);
            }
            WindowOutput output = videoOutput(requestedSessionId, windowId);
            output.attachStream(stream, frame.requestId, expectedGeometryVersion);
            Log.i(TAG, "video stream ready for window " + windowId + " display "
                    + output.displayId());
        } catch (BridgeError e) {
            e.withRequestId(e.requestId != 0 ? e.requestId : requestId);
            try {
                stream.connection.writeError(e);
            } catch (IOException ignored) {
                // The stream is about to close.
            }
            stream.close();
        } catch (IOException | JSONException | RuntimeException e) {
            Log.i(TAG, "video connection ended: " + e.getMessage());
            stream.close();
        }
    }

    private synchronized void videoConnectionEnded() {
        liveVideoConnections--;
        if (liveVideoConnections < 0) {
            liveVideoConnections = 0;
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
