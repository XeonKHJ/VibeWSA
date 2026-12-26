package org.wsa.bridge;

import java.io.IOException;
import java.util.concurrent.atomic.AtomicBoolean;

/** Lifetime wrapper for one guest-to-host video stream connection. */
final class MediaStream implements AutoCloseable {
    final Connection connection;
    private final Runnable onClosed;
    private final AtomicBoolean closed = new AtomicBoolean();

    MediaStream(Connection connection, Runnable onClosed) {
        this.connection = connection;
        this.onClosed = onClosed;
    }

    boolean isClosed() {
        return closed.get();
    }

    void writeFrame(int requestId, byte[] payload) throws IOException {
        if (closed.get()) {
            throw new IOException("video stream closed");
        }
        connection.writeFrame(Protocol.VIDEO_FRAME, requestId, payload);
    }

    @Override
    public void close() {
        if (!closed.compareAndSet(false, true)) {
            return;
        }
        connection.shutdown();
        connection.close();
        onClosed.run();
    }
}
