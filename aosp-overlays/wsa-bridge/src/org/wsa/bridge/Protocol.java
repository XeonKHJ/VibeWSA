package org.wsa.bridge;

/** Wire constants of the host bridge protocol, version 1 (docs/protocol.md). */
final class Protocol {
    static final int VSOCK_PORT = 0x5753;
    static final int VIDEO_VSOCK_PORT = 0x5754;
    static final int MAGIC = 0x42415357;
    static final int HEADER_SIZE = 16;
    static final int MAJOR = 1;
    static final int MINOR = 2;

    static final int MAX_JSON = 64 * 1024;
    static final int MAX_DATA = 1024 * 1024;
    static final long MAX_APK_SIZE = 1L << 30;
    static final long MAX_VIDEO_FRAME = 1024 * 1024;
    static final int MAX_CONNECTIONS = 4;

    static final int HELLO_TIMEOUT_MS = 10_000;
    static final int PAYLOAD_TIMEOUT_MS = 30_000;
    static final int WRITE_TIMEOUT_MS = 30_000;
    static final int INSTALL_COMMIT_TIMEOUT_MS = 170_000;
    static final int LAUNCH_TIMEOUT_MS = 10_000;
    static final int DEFAULT_FRAME_RATE = 30;
    static final int MIN_FRAME_RATE = 1;
    static final int MAX_FRAME_RATE = 60;
    static final int MIN_DISPLAY_DIMENSION = 64;
    static final int MAX_DISPLAY_DIMENSION = 4096;
    static final long MAX_DISPLAY_PIXELS = 4L * 1024 * 1024;
    static final int MIN_DISPLAY_DENSITY = 72;
    static final int MAX_DISPLAY_DENSITY = 640;

    static final int HELLO = 0x0001;
    static final int PING = 0x0002;
    static final int INSTALL_BEGIN = 0x0010;
    static final int INSTALL_DATA = 0x0011;
    static final int INSTALL_COMMIT = 0x0012;
    static final int OPEN_APP = 0x0020;
    static final int CLOSE_WINDOW = 0x0021;
    static final int UPDATE_GEOMETRY = 0x0022;
    static final int SET_FOCUS = 0x0023;
    static final int INPUT = 0x0024;
    static final int STREAM_HELLO = 0x0030;
    static final int VIDEO_FRAME = 0x0031;
    static final int RESPONSE = 0x8000;
    static final int ERROR = 0xFFFF;

    static int maxPayload(int type) {
        if (type == INSTALL_DATA) {
            return MAX_DATA;
        }
        if (type == VIDEO_FRAME) {
            return (int) MAX_VIDEO_FRAME;
        }
        return MAX_JSON;
    }

    private Protocol() {}
}
