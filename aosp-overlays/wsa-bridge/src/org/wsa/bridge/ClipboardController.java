package org.wsa.bridge;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

import org.json.JSONException;
import org.json.JSONObject;

import java.nio.charset.StandardCharsets;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * Bidirectional host-guest plain-text clipboard controller (Protocol v1.9).
 *
 * <p>Runs all {@link ClipboardManager} interactions on the main looper, suppresses asynchronous
 * self-echo callbacks when applying host clipboard updates, and bounds text size so JSON frames
 * never exceed {@link Protocol#MAX_JSON}.
 */
final class ClipboardController {
    private static final String TAG = "WsaBridge";
    static final int MAX_CLIPBOARD_CHARS = 16_384;
    static final int MAX_CLIPBOARD_UTF8_BYTES = 32_768;
    private static final long HOST_ECHO_WINDOW_MS = 2_500L;
    private static final long MAIN_CALL_TIMEOUT_MS = 2_500L;

    private final Context context;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final Object lock = new Object();

    private ClipboardManager clipboardManager;
    private boolean initialized;
    private long seq;
    private String currentText = "";
    private boolean hasText;
    private String origin = "none";
    private String pendingHostEchoText;
    private long pendingHostEchoDeadlineMs;
    private long lastPollUptimeMs;

    ClipboardController(Context context) {
        this.context = context.getApplicationContext();
        runOnMainSync(this::initOnMain, MAIN_CALL_TIMEOUT_MS);
    }

    private void initOnMain() {
        if (initialized) {
            return;
        }
        clipboardManager = context.getSystemService(ClipboardManager.class);
        if (clipboardManager == null) {
            Log.w(TAG, "ClipboardManager unavailable during init");
            return;
        }
        clipboardManager.addPrimaryClipChangedListener(this::onPrimaryClipChangedOnMain);
        initialized = true;
        sampleGuestClipboardOnMain(true);
    }

    private void onPrimaryClipChangedOnMain() {
        sampleGuestClipboardOnMain(false);
    }

    private void sampleGuestClipboardOnMain(boolean initialSeed) {
        if (clipboardManager == null) {
            clipboardManager = context.getSystemService(ClipboardManager.class);
            if (clipboardManager == null) {
                return;
            }
        }
        String extracted = "";
        boolean present = false;
        try {
            if (clipboardManager.hasPrimaryClip()) {
                ClipData clip = clipboardManager.getPrimaryClip();
                if (clip != null && clip.getItemCount() > 0) {
                    ClipData.Item item = clip.getItemAt(0);
                    CharSequence cs = item.getText();
                    if (cs == null && item.getHtmlText() != null) {
                        cs = item.coerceToText(context);
                    }
                    if (cs != null && cs.length() > 0) {
                        extracted = truncateSafe(cs.toString());
                        present = !extracted.isEmpty();
                    }
                }
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "sampleGuestClipboardOnMain failed: " + e.getMessage());
            return;
        }

        long now = SystemClock.uptimeMillis();
        synchronized (lock) {
            lastPollUptimeMs = now;
            if (pendingHostEchoText != null && now <= pendingHostEchoDeadlineMs
                    && extracted.equals(pendingHostEchoText)) {
                pendingHostEchoText = null;
                return;
            }
            if (now > pendingHostEchoDeadlineMs) {
                pendingHostEchoText = null;
            }
            if (initialSeed) {
                if (present) {
                    currentText = extracted;
                    hasText = true;
                    origin = "guest";
                    seq = 1L;
                }
                return;
            }
            if (!extracted.equals(currentText) || (present != hasText)) {
                currentText = extracted;
                hasText = present;
                origin = "guest";
                seq++;
            }
        }
    }

    JSONObject getClipboard(JSONObject request) throws BridgeError {
        long knownSeq = 0L;
        if (request.has("knownSeq")) {
            try {
                knownSeq = request.getLong("knownSeq");
            } catch (JSONException e) {
                throw BridgeError.badRequest("knownSeq must be an integer");
            }
            if (knownSeq < 0L) {
                throw BridgeError.badRequest("knownSeq must be >= 0");
            }
        }

        long now = SystemClock.uptimeMillis();
        boolean shouldSample;
        synchronized (lock) {
            shouldSample = !initialized || (now - lastPollUptimeMs >= 350L);
        }
        if (shouldSample) {
            runOnMainSync(() -> {
                if (!initialized) {
                    initOnMain();
                } else {
                    sampleGuestClipboardOnMain(false);
                }
            }, MAIN_CALL_TIMEOUT_MS);
        }

        long snapSeq;
        boolean changed;
        boolean snapHasText;
        String snapOrigin;
        String snapText;
        synchronized (lock) {
            snapSeq = seq;
            changed = (snapSeq != knownSeq);
            snapHasText = hasText;
            snapOrigin = origin;
            snapText = (changed && snapHasText) ? currentText : "";
        }

        try {
            return new JSONObject()
                    .put("changed", changed)
                    .put("seq", snapSeq)
                    .put("origin", snapOrigin)
                    .put("hasText", snapHasText)
                    .put("text", snapText);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    JSONObject setClipboard(JSONObject request) throws BridgeError {
        if (!request.has("text") || request.isNull("text")) {
            throw BridgeError.badRequest("text is required");
        }
        final String rawText;
        try {
            Object rawObj = request.get("text");
            if (!(rawObj instanceof String)) {
                throw BridgeError.badRequest("text must be a string");
            }
            rawText = (String) rawObj;
        } catch (JSONException e) {
            throw BridgeError.badRequest("text must be a string");
        }
        final String sanitized = truncateSafe(rawText);

        final BridgeError[] failure = new BridgeError[1];
        final long[] outSeq = new long[1];
        final boolean[] outUnchanged = new boolean[1];

        boolean completed = runOnMainSync(() -> {
            if (!initialized) {
                initOnMain();
            }
            if (clipboardManager == null) {
                failure[0] = new BridgeError("INTERNAL", "ClipboardManager unavailable", false);
                return;
            }
            boolean wantHasText = !sanitized.isEmpty();
            synchronized (lock) {
                if (sanitized.equals(currentText) && wantHasText == hasText) {
                    outSeq[0] = seq;
                    outUnchanged[0] = true;
                    return;
                }
                pendingHostEchoText = sanitized;
                pendingHostEchoDeadlineMs = SystemClock.uptimeMillis() + HOST_ECHO_WINDOW_MS;
                currentText = sanitized;
                hasText = wantHasText;
                origin = "host";
                seq++;
                outSeq[0] = seq;
            }
            try {
                if (sanitized.isEmpty()) {
                    clipboardManager.clearPrimaryClip();
                } else {
                    clipboardManager.setPrimaryClip(ClipData.newPlainText("WSA Host", sanitized));
                }
            } catch (RuntimeException e) {
                failure[0] = new BridgeError(
                        "INTERNAL", "setPrimaryClip failed: " + e.getMessage(), false);
            }
        }, MAIN_CALL_TIMEOUT_MS);

        if (!completed) {
            throw new BridgeError("INTERNAL", "timed out updating guest clipboard", false);
        }
        if (failure[0] != null) {
            throw failure[0];
        }

        try {
            return new JSONObject()
                    .put("seq", outSeq[0])
                    .put("length", sanitized.length())
                    .put("unchanged", outUnchanged[0]);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    static String truncateSafe(String input) {
        if (input == null || input.isEmpty()) {
            return "";
        }
        String s = input;
        if (s.length() > MAX_CLIPBOARD_CHARS) {
            int end = MAX_CLIPBOARD_CHARS;
            if (Character.isHighSurrogate(s.charAt(end - 1))) {
                end--;
            }
            s = s.substring(0, end);
        }
        byte[] utf8 = s.getBytes(StandardCharsets.UTF_8);
        if (utf8.length <= MAX_CLIPBOARD_UTF8_BYTES) {
            return s;
        }
        int hi = s.length();
        int lo = 0;
        while (lo < hi) {
            int mid = (lo + hi + 1) >>> 1;
            int adj = mid;
            if (adj > 0 && adj < s.length() && Character.isHighSurrogate(s.charAt(adj - 1))) {
                adj--;
            }
            if (s.substring(0, adj).getBytes(StandardCharsets.UTF_8).length
                    <= MAX_CLIPBOARD_UTF8_BYTES) {
                lo = mid;
            } else {
                hi = mid - 1;
            }
        }
        if (lo > 0 && lo < s.length() && Character.isHighSurrogate(s.charAt(lo - 1))) {
            lo--;
        }
        return s.substring(0, lo);
    }

    private boolean runOnMainSync(Runnable task, long timeoutMs) {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            task.run();
            return true;
        }
        CountDownLatch latch = new CountDownLatch(1);
        mainHandler.post(() -> {
            try {
                task.run();
            } finally {
                latch.countDown();
            }
        });
        try {
            return latch.await(timeoutMs, TimeUnit.MILLISECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return false;
        }
    }
}
