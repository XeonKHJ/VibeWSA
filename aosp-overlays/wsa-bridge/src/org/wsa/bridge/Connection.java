package org.wsa.bridge;

import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructTimeval;

import java.io.EOFException;
import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

/** Framed I/O on one accepted vsock connection. */
final class Connection {
    /** One decoded frame. */
    static final class Frame {
        final int type;
        final int requestId;
        final byte[] payload;

        Frame(int type, int requestId, byte[] payload) {
            this.type = type;
            this.requestId = requestId;
            this.payload = payload;
        }
    }

    private final FileDescriptor fd;
    private final Object writeLock = new Object();
    private boolean closed;

    Connection(FileDescriptor fd) throws ErrnoException {
        this.fd = fd;
        Os.setsockoptTimeval(fd, OsConstants.SOL_SOCKET, OsConstants.SO_SNDTIMEO,
                StructTimeval.fromMillis(Protocol.WRITE_TIMEOUT_MS));
    }

    /**
     * Reads one frame. Returns null on a clean end of stream between frames.
     *
     * @param firstByteDeadline wall-clock deadline for the whole frame, or 0 to wait
     *     indefinitely for the first byte and then allow {@link Protocol#PAYLOAD_TIMEOUT_MS}.
     */
    Frame read(long firstByteDeadline) throws BridgeError, IOException {
        byte[] header = new byte[Protocol.HEADER_SIZE];
        long frameDeadline = readFully(header, firstByteDeadline, true);
        if (frameDeadline < 0) {
            return null;
        }
        ByteBuffer buffer = ByteBuffer.wrap(header).order(ByteOrder.LITTLE_ENDIAN);
        int magic = buffer.getInt();
        int type = buffer.getShort() & 0xffff;
        int flags = buffer.getShort() & 0xffff;
        int requestId = buffer.getInt();
        long length = buffer.getInt() & 0xffffffffL;
        if (magic != Protocol.MAGIC || flags != 0) {
            throw new BridgeError("BAD_FRAME", "bad magic or flags", true).withRequestId(requestId);
        }
        int limit = Protocol.maxPayload(type);
        if (length > limit) {
            throw new BridgeError("MESSAGE_TOO_LARGE",
                    "payload " + length + " exceeds limit " + limit + " for type 0x"
                            + Integer.toHexString(type), true).withRequestId(requestId);
        }
        byte[] payload = new byte[(int) length];
        readFully(payload, frameDeadline, false);
        return new Frame(type, requestId, payload);
    }

    void writeResponse(int requestType, int requestId, byte[] payload) throws IOException {
        write(Protocol.RESPONSE | requestType, requestId, payload);
    }

    void writeFrame(int type, int requestId, byte[] payload) throws IOException {
        write(type, requestId, payload);
    }

    void writeError(BridgeError error) throws IOException {
        write(Protocol.ERROR, error.requestId,
                error.toJson().toString().getBytes(StandardCharsets.UTF_8));
    }

    void shutdown() {
        try {
            Os.shutdown(fd, OsConstants.SHUT_RDWR);
        } catch (ErrnoException ignored) {
            // Already closed by the peer.
        }
    }

    void close() {
        synchronized (writeLock) {
            if (closed) {
                return;
            }
            closed = true;
        }
        try {
            Os.close(fd);
        } catch (ErrnoException ignored) {
            // Nothing else to release.
        }
    }

    private void write(int type, int requestId, byte[] payload) throws IOException {
        ByteBuffer header = ByteBuffer.allocate(Protocol.HEADER_SIZE).order(ByteOrder.LITTLE_ENDIAN);
        header.putInt(Protocol.MAGIC);
        header.putShort((short) type);
        header.putShort((short) 0);
        header.putInt(requestId);
        header.putInt(payload.length);
        synchronized (writeLock) {
            if (closed) {
                throw new IOException("connection closed");
            }
            writeAll(header.array());
            writeAll(payload);
        }
    }

    private void writeAll(byte[] bytes) throws IOException {
        int offset = 0;
        while (offset < bytes.length) {
            try {
                offset += Os.write(fd, bytes, offset, bytes.length - offset);
            } catch (ErrnoException e) {
                if (e.errno != OsConstants.EINTR) {
                    throw new IOException("write failed: " + e.getMessage(), e);
                }
            } catch (java.io.InterruptedIOException e) {
                throw new IOException("write interrupted", e);
            }
        }
    }

    /**
     * Fills {@code buffer}. Returns the deadline used for the rest of the frame, or -1 on
     * end of stream before the first byte when {@code eofAllowed}.
     */
    private long readFully(byte[] buffer, long deadline, boolean eofAllowed)
            throws BridgeError, IOException {
        int offset = 0;
        while (offset < buffer.length) {
            long timeoutMs = 0;
            if (deadline > 0) {
                timeoutMs = deadline - System.currentTimeMillis();
                if (timeoutMs <= 0) {
                    throw new BridgeError("TIMEOUT", "frame not received in time", true);
                }
            }
            int count;
            try {
                Os.setsockoptTimeval(fd, OsConstants.SOL_SOCKET, OsConstants.SO_RCVTIMEO,
                        StructTimeval.fromMillis(timeoutMs));
                count = Os.read(fd, buffer, offset, buffer.length - offset);
            } catch (ErrnoException e) {
                if (e.errno == OsConstants.EINTR) {
                    continue;
                }
                if (e.errno == OsConstants.EAGAIN) {
                    throw new BridgeError("TIMEOUT", "frame not received in time", true);
                }
                throw new IOException("read failed: " + e.getMessage(), e);
            } catch (java.io.InterruptedIOException e) {
                throw new IOException("read interrupted", e);
            }
            if (count == 0) {
                if (offset == 0 && eofAllowed) {
                    return -1;
                }
                throw new EOFException("connection closed inside a frame");
            }
            if (offset == 0 && deadline == 0) {
                deadline = System.currentTimeMillis() + Protocol.PAYLOAD_TIMEOUT_MS;
            }
            offset += count;
        }
        return deadline;
    }
}
