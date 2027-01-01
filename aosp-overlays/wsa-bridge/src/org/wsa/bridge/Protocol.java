package org.wsa.bridge;

/** Wire constants of the host bridge protocol, version 1.12 (docs/protocol.md). */
final class Protocol {
    static final int VSOCK_PORT = 0x5753;
    static final int PROXY_VSOCK_PORT = 0x5755; // 22357: scoped guest->host proxy tunnel
    static final int LOCAL_PROXY_PORT = 18080;
    static final int MAGIC = 0x42415357;
    static final int HEADER_SIZE = 16;
    static final int MAJOR = 1;
    static final int MINOR = 12;

    static final int MAX_JSON = 64 * 1024;
    static final int MAX_DATA = 1024 * 1024;
    static final int SHARED_GET_HEADER_SIZE = 20;
    static final int FAST_INPUT_SIZE = 32;
    static final int FAST_GAMEPAD_SIZE = 44;
    static final int MAX_TOUCH_POINTERS = 10;
    static final int FAST_TOUCH_HEADER_SIZE = 16;
    static final int FAST_TOUCH_POINTER_SIZE = 28;
    static final int FAST_INPUT_MAX_SIZE =
            FAST_TOUCH_HEADER_SIZE + MAX_TOUCH_POINTERS * FAST_TOUCH_POINTER_SIZE;
    static final long MAX_APK_SIZE = 1L << 30;
    static final long MAX_SHARED_FILE_SIZE = 512L * 1024L * 1024L;
    static final int MAX_CONNECTIONS = 4;

    static final int HELLO_TIMEOUT_MS = 10_000;
    static final int PAYLOAD_TIMEOUT_MS = 30_000;
    static final int WRITE_TIMEOUT_MS = 30_000;
    static final int INSTALL_COMMIT_TIMEOUT_MS = 170_000;
    static final int LAUNCH_TIMEOUT_MS = 25_000;
    static final int DISPLAY_HOTPLUG_TIMEOUT_MS = 15_000;
    static final int DEFAULT_FRAME_RATE = 60;
    static final int MIN_FRAME_RATE = 1;
    static final int MAX_FRAME_RATE = 240;
    static final int MIN_SCANOUT_ID = 1;
    static final int MAX_SCANOUT_ID = 15;
    static final int MIN_DISPLAY_DIMENSION = 64;
    static final int MAX_DISPLAY_DIMENSION = 4096;
    static final long MAX_DISPLAY_PIXELS = 4096L * 2160L;
    static final int MIN_DISPLAY_DENSITY = 72;
    static final int MAX_DISPLAY_DENSITY = 640;
    static final int MAX_INPUT_TEXT_LENGTH = 4096;

    static final int HELLO = 0x0001;
    static final int PING = 0x0002;
    static final int INSTALL_BEGIN = 0x0010;
    static final int INSTALL_DATA = 0x0011;
    static final int INSTALL_COMMIT = 0x0012;
    static final int LIST_APPS = 0x0013;
    static final int UNINSTALL_APP = 0x0014;
    static final int GET_APP_ICON = 0x0015;
    static final int OPEN_APP = 0x0020;
    static final int CLOSE_WINDOW = 0x0021;
    static final int UPDATE_GEOMETRY = 0x0022;
    static final int SET_FOCUS = 0x0023;
    static final int INPUT = 0x0024;
    static final int FAST_INPUT = 0x0025;
    static final int SET_NETWORK_CONFIG = 0x0026;
    static final int GET_CLIPBOARD = 0x0040;
    static final int SET_CLIPBOARD = 0x0041;
    static final int SHARED_LIST = 0x0042;
    static final int SHARED_PUT_BEGIN = 0x0043;
    static final int SHARED_PUT_DATA = 0x0044;
    static final int SHARED_PUT_COMMIT = 0x0045;
    static final int SHARED_GET = 0x0046;
    static final int SHARED_DELETE = 0x0047;
    static final int GET_NOTIFICATIONS = 0x0050;
    static final int NOTIFICATION_ACTION = 0x0051;
    static final int GET_GMS_STATUS = 0x0052;
    static final int SET_GMS_CONTROL = 0x0053;
    static final int RESPONSE = 0x8000;
    static final int ERROR = 0xFFFF;

    static final int FAST_INPUT_POINTER_MOVE = 1;
    static final int FAST_INPUT_SCROLL = 2;
    static final int FAST_INPUT_TOUCH_MOVE = 3;
    static final int FAST_INPUT_GAMEPAD = 4;

    static int maxPayload(int type) {
        if (type == INSTALL_DATA || type == SHARED_PUT_DATA) {
            return MAX_DATA;
        }
        if (type == FAST_INPUT) {
            return FAST_INPUT_MAX_SIZE;
        }
        return MAX_JSON;
    }

    private Protocol() {}
}
