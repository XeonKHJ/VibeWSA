package org.wsa.bridge;

import org.json.JSONException;
import org.json.JSONObject;

/** A protocol error that is reported to the host as an Error frame. */
final class BridgeError extends Exception {
    final String code;
    final boolean fatal;
    int requestId;
    JSONObject extra;

    BridgeError(String code, String message, boolean fatal) {
        super(message);
        this.code = code;
        this.fatal = fatal;
    }

    static BridgeError badRequest(String message) {
        return new BridgeError("BAD_REQUEST", message, false);
    }

    static BridgeError invalidWindow(String message) {
        return new BridgeError("INVALID_WINDOW", message, false);
    }

    BridgeError withRequestId(int id) {
        requestId = id;
        return this;
    }

    JSONObject toJson() {
        JSONObject json = new JSONObject();
        try {
            if (extra != null) {
                for (java.util.Iterator<String> keys = extra.keys(); keys.hasNext(); ) {
                    String key = keys.next();
                    json.put(key, extra.get(key));
                }
            }
            json.put("code", code);
            json.put("message", getMessage());
            json.put("fatal", fatal);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
        return json;
    }
}
