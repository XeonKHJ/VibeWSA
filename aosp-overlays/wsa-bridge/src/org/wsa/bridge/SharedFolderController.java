package org.wsa.bridge;

import android.content.Context;
import android.media.MediaScannerConnection;
import android.os.Environment;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructStat;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.regex.Pattern;

/**
 * Scoped shared-folder controller strictly isolated to
 * {@code /storage/emulated/0/Download/WindowsShared} (Protocol v1.9).
 *
 * <p>Rejects path traversal, symlinks, reserved Win32 filenames, and paths outside the dedicated
 * shared root. Never exposes arbitrary guest filesystem access.
 */
final class SharedFolderController {
    private static final String TAG = "WsaBridge";
    static final String SHARED_FOLDER_NAME = "WindowsShared";
    static final String TEMP_PREFIX = ".wsa_tmp_";
    static final int MAX_REL_PATH_LENGTH = 512;
    static final int MAX_SEGMENT_LENGTH = 128;
    static final int MAX_DEPTH = 16;
    private static final int MAX_LIST_JSON_BYTES = 52 * 1024;
    private static final Pattern SHA256_HEX = Pattern.compile("[0-9a-fA-F]{64}");
    private static final Set<String> WIN32_RESERVED_NAMES = Set.of(
            "CON", "PRN", "AUX", "NUL",
            "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
            "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9");

    private final Context context;

    SharedFolderController(Context context) {
        this.context = context.getApplicationContext();
    }

    static File guestRootDir() {
        File downloads = Environment.getExternalStoragePublicDirectory(
                Environment.DIRECTORY_DOWNLOADS);
        return new File(downloads, SHARED_FOLDER_NAME);
    }

    static boolean isStorageReady() {
        return Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState());
    }

    static File ensureGuestRootReady() throws BridgeError {
        if (!isStorageReady()) {
            throw new BridgeError(
                    "STORAGE_UNAVAILABLE",
                    "guest shared storage is not mounted yet",
                    false);
        }
        File downloads = Environment.getExternalStoragePublicDirectory(
                Environment.DIRECTORY_DOWNLOADS);
        rejectIfSymlink(downloads, "Downloads");
        if (!downloads.exists() && !downloads.mkdirs() && !downloads.isDirectory()) {
            throw new BridgeError(
                    "STORAGE_UNAVAILABLE",
                    "cannot create guest Downloads directory",
                    false);
        }
        File root = new File(downloads, SHARED_FOLDER_NAME);
        rejectIfSymlink(root, SHARED_FOLDER_NAME);
        if (!root.exists() && !root.mkdirs() && !root.isDirectory()) {
            throw new BridgeError(
                    "STORAGE_UNAVAILABLE",
                    "cannot create guest WindowsShared directory",
                    false);
        }
        if (!root.isDirectory()) {
            throw new BridgeError(
                    "BAD_REQUEST",
                    "WindowsShared path is not a directory",
                    false);
        }
        return root;
    }

    static String[] validateRelativePath(String relPath, boolean allowEmpty) throws BridgeError {
        if (relPath == null) {
            throw BridgeError.badRequest("path is required");
        }
        if (relPath.isEmpty()) {
            if (allowEmpty) {
                return new String[0];
            }
            throw BridgeError.badRequest("path must not be empty");
        }
        if (relPath.length() > MAX_REL_PATH_LENGTH
                || relPath.getBytes(StandardCharsets.UTF_8).length > MAX_REL_PATH_LENGTH) {
            throw BridgeError.badRequest("path exceeds maximum length");
        }
        if (relPath.startsWith("/") || relPath.endsWith("/") || relPath.indexOf('\\') >= 0) {
            throw BridgeError.badRequest("path must be normalized relative '/' without '\\'");
        }
        for (int i = 0; i < relPath.length(); i++) {
            char c = relPath.charAt(i);
            if (c < 0x20 || c == ':' || c == '*' || c == '?' || c == '"'
                    || c == '<' || c == '>' || c == '|') {
                throw BridgeError.badRequest("path contains forbidden character");
            }
        }
        String[] parts = relPath.split("/", -1);
        if (parts.length > MAX_DEPTH) {
            throw BridgeError.badRequest("path exceeds maximum directory depth " + MAX_DEPTH);
        }
        for (String seg : parts) {
            validateSegment(seg);
        }
        return parts;
    }

    static void validateSegment(String seg) throws BridgeError {
        if (seg == null || seg.isEmpty() || ".".equals(seg) || "..".equals(seg)) {
            throw BridgeError.badRequest("invalid path segment");
        }
        if (seg.length() > MAX_SEGMENT_LENGTH) {
            throw BridgeError.badRequest("path segment exceeds " + MAX_SEGMENT_LENGTH + " chars");
        }
        if (seg.startsWith(TEMP_PREFIX)) {
            throw BridgeError.badRequest("reserved staging prefix in path segment");
        }
        if (seg.endsWith(".") || seg.endsWith(" ")) {
            throw BridgeError.badRequest("path segment cannot end with '.' or space");
        }
        int dot = seg.indexOf('.');
        String stem = (dot >= 0 ? seg.substring(0, dot) : seg).toUpperCase(Locale.ROOT);
        if (WIN32_RESERVED_NAMES.contains(stem)) {
            throw BridgeError.badRequest("reserved Windows device name in path: " + seg);
        }
    }

    static File resolveSafePath(File root, String relPath, boolean allowEmpty) throws BridgeError {
        String[] segments = validateRelativePath(relPath, allowEmpty);
        String rootCanonical;
        try {
            rootCanonical = root.getCanonicalPath();
        } catch (IOException e) {
            throw new BridgeError("INTERNAL", "cannot canonicalize shared root: " + e, false);
        }
        File cur = root;
        for (String seg : segments) {
            cur = new File(cur, seg);
            rejectIfSymlink(cur, relPath);
        }
        try {
            String targetCanonical = cur.getCanonicalPath();
            if (!targetCanonical.equals(rootCanonical)
                    && !targetCanonical.startsWith(rootCanonical + File.separator)) {
                throw BridgeError.badRequest("path escapes shared folder root");
            }
        } catch (IOException e) {
            throw BridgeError.badRequest("cannot resolve canonical path: " + e.getMessage());
        }
        return cur;
    }

    static boolean isSymlink(File f) {
        try {
            StructStat st = Os.lstat(f.getAbsolutePath());
            return OsConstants.S_ISLNK(st.st_mode);
        } catch (ErrnoException e) {
            return false;
        }
    }

    private static void rejectIfSymlink(File f, String label) throws BridgeError {
        try {
            StructStat st = Os.lstat(f.getAbsolutePath());
            if (OsConstants.S_ISLNK(st.st_mode)) {
                throw BridgeError.badRequest("symlinks are forbidden in shared folder: " + label);
            }
        } catch (ErrnoException e) {
            if (e.errno != OsConstants.ENOENT) {
                throw new BridgeError(
                        "INTERNAL", "lstat failed on " + label + ": " + e.getMessage(), false);
            }
        }
    }

    JSONObject list(JSONObject req) throws BridgeError {
        String afterPath = (req != null) ? req.optString("afterPath", "") : "";
        File root = guestRootDir();
        if (!isStorageReady()) {
            try {
                return new JSONObject()
                        .put("storageReady", false)
                        .put("guestRoot", root.getAbsolutePath())
                        .put("truncated", false)
                        .put("nextAfterPath", "")
                        .put("entries", new JSONArray());
            } catch (JSONException e) {
                throw new IllegalStateException(e);
            }
        }
        root = ensureGuestRootReady();
        List<EntryInfo> collected = new ArrayList<>();
        collectEntries(root, "", 0, collected);
        collected.sort(Comparator.comparing(e -> e.relPath));

        JSONArray arr = new JSONArray();
        int approxBytes = 256;
        boolean truncated = false;
        String lastIncludedPath = "";
        for (EntryInfo info : collected) {
            if (!afterPath.isEmpty() && info.relPath.compareTo(afterPath) <= 0) {
                continue;
            }
            try {
                JSONObject item = new JSONObject()
                        .put("path", info.relPath)
                        .put("isDir", info.isDir)
                        .put("size", info.size)
                        .put("mtimeMs", info.mtimeMs);
                int itemBytes = item.toString().getBytes(StandardCharsets.UTF_8).length + 2;
                if (approxBytes + itemBytes > MAX_LIST_JSON_BYTES && arr.length() > 0) {
                    truncated = true;
                    break;
                }
                arr.put(item);
                approxBytes += itemBytes;
                lastIncludedPath = info.relPath;
            } catch (JSONException e) {
                throw new IllegalStateException(e);
            }
        }

        try {
            return new JSONObject()
                    .put("storageReady", true)
                    .put("guestRoot", root.getAbsolutePath())
                    .put("truncated", truncated)
                    .put("nextAfterPath", truncated ? lastIncludedPath : "")
                    .put("entries", arr);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    private void collectEntries(File dir, String prefix, int depth, List<EntryInfo> out) {
        if (depth >= MAX_DEPTH) {
            return;
        }
        File[] children = dir.listFiles();
        if (children == null) {
            return;
        }
        for (File child : children) {
            String name = child.getName();
            if (name.startsWith(TEMP_PREFIX) || ".".equals(name) || "..".equals(name)) {
                continue;
            }
            String rel = prefix.isEmpty() ? name : (prefix + "/" + name);
            try {
                validateSegment(name);
            } catch (BridgeError ignored) {
                continue;
            }
            StructStat st;
            try {
                st = Os.lstat(child.getAbsolutePath());
            } catch (ErrnoException e) {
                continue;
            }
            if (OsConstants.S_ISLNK(st.st_mode)) {
                continue;
            }
            long mtimeMs = child.lastModified();
            if (OsConstants.S_ISDIR(st.st_mode)) {
                out.add(new EntryInfo(rel, true, 0L, mtimeMs));
                collectEntries(child, rel, depth + 1, out);
            } else if (OsConstants.S_ISREG(st.st_mode)) {
                out.add(new EntryInfo(rel, false, st.st_size, mtimeMs));
            }
        }
    }

    private static final class EntryInfo {
        final String relPath;
        final boolean isDir;
        final long size;
        final long mtimeMs;

        EntryInfo(String relPath, boolean isDir, long size, long mtimeMs) {
            this.relPath = relPath;
            this.isDir = isDir;
            this.size = size;
            this.mtimeMs = mtimeMs;
        }
    }

    /**
     * Starts a shared put operation. If {@code isDir == true}, creates the directory immediately
     * and returns {@code null} (filling {@code immediateDirResponseOut[0]}). Otherwise returns a
     * streaming {@link PendingPut} awaiting chunks and {@code SharedPutCommit}.
     */
    PendingPut beginPut(int requestId, JSONObject req, JSONObject[] immediateDirResponseOut)
            throws BridgeError {
        File root = ensureGuestRootReady();
        String relPath = req.optString("path", null);
        File target = resolveSafePath(root, relPath, false);
        boolean isDir = req.optBoolean("isDir", false);
        long mtimeMs = req.optLong("mtimeMs", 0L);

        if (isDir) {
            if (target.exists() && !target.isDirectory()) {
                throw BridgeError.badRequest("cannot replace regular file with directory: " + relPath);
            }
            ensureDirectoriesSafe(root, target);
            if (mtimeMs > 0L) {
                target.setLastModified(mtimeMs);
            }
            WsaSharedDocumentsProvider.notifyParentChanged(context, relPath);
            try {
                immediateDirResponseOut[0] = new JSONObject()
                        .put("path", relPath)
                        .put("isDir", true)
                        .put("size", 0L)
                        .put("mtimeMs", target.lastModified());
            } catch (JSONException e) {
                throw new IllegalStateException(e);
            }
            return null;
        }

        long size;
        String sha256;
        try {
            size = req.getLong("size");
            sha256 = req.getString("sha256");
        } catch (JSONException e) {
            throw BridgeError.badRequest("file SharedPutBegin requires size and sha256");
        }
        if (size < 0L || size > Protocol.MAX_SHARED_FILE_SIZE) {
            throw BridgeError.badRequest("size must be 0.." + Protocol.MAX_SHARED_FILE_SIZE);
        }
        if (!SHA256_HEX.matcher(sha256).matches()) {
            throw BridgeError.badRequest("sha256 must be 64 hex digits");
        }
        if (target.exists() && target.isDirectory()) {
            throw BridgeError.badRequest("cannot overwrite directory with file: " + relPath);
        }
        File parent = target.getParentFile();
        if (parent == null) {
            throw BridgeError.badRequest("invalid target parent");
        }
        ensureDirectoriesSafe(root, parent);

        byte[] expectedDigest = new byte[32];
        for (int i = 0; i < 32; i++) {
            expectedDigest[i] = (byte) Integer.parseInt(sha256.substring(i * 2, i * 2 + 2), 16);
        }
        return new PendingPut(requestId, relPath, target, size, mtimeMs, expectedDigest);
    }

    private static void ensureDirectoriesSafe(File root, File dir) throws BridgeError {
        if (dir.equals(root)) {
            return;
        }
        List<File> chain = new ArrayList<>();
        File cur = dir;
        while (cur != null && !cur.equals(root)) {
            chain.add(cur);
            cur = cur.getParentFile();
        }
        for (int i = chain.size() - 1; i >= 0; i--) {
            File step = chain.get(i);
            rejectIfSymlink(step, step.getName());
            if (!step.exists()) {
                if (!step.mkdir() && !step.isDirectory()) {
                    throw new BridgeError(
                            "INTERNAL", "cannot create directory: " + step.getName(), false);
                }
            } else if (!step.isDirectory()) {
                throw BridgeError.badRequest(
                        "ancestor path is not a directory: " + step.getName());
            } else {
                // Inspect actual readdir dentry spelling (getCanonicalFile echoes input case on FUSE)
                File stepParent = step.getParentFile();
                File[] siblings = (stepParent != null) ? stepParent.listFiles() : null;
                if (siblings != null) {
                    for (File s : siblings) {
                        String sName = s.getName();
                        if (sName.equalsIgnoreCase(step.getName())
                                && !sName.equals(step.getName())
                                && s.isDirectory()) {
                            File stage = new File(
                                    stepParent, TEMP_PREFIX + "dircase_" + System.nanoTime());
                            try {
                                Os.rename(s.getAbsolutePath(), stage.getAbsolutePath());
                                Os.rename(stage.getAbsolutePath(), step.getAbsolutePath());
                            } catch (ErrnoException ignored) {
                                if (stage.exists()) {
                                    try {
                                        Os.rename(stage.getAbsolutePath(), s.getAbsolutePath());
                                    } catch (ErrnoException ignored2) {
                                    }
                                }
                            }
                            break;
                        }
                    }
                }
            }
        }
    }

    final class PendingPut {
        final int requestId;
        final String relPath;
        private final File target;
        private final File tempFile;
        private final long expectedSize;
        private final long mtimeMs;
        private final byte[] expectedSha256;
        private final MessageDigest digest;
        private FileOutputStream output;
        private long received;
        private BridgeError failure;

        private PendingPut(int requestId, String relPath, File target, long expectedSize,
                long mtimeMs, byte[] expectedSha256) throws BridgeError {
            this.requestId = requestId;
            this.relPath = relPath;
            this.target = target;
            this.expectedSize = expectedSize;
            this.mtimeMs = mtimeMs;
            this.expectedSha256 = expectedSha256;
            try {
                this.digest = MessageDigest.getInstance("SHA-256");
            } catch (NoSuchAlgorithmException e) {
                throw new BridgeError("INTERNAL", "SHA-256 unavailable", false);
            }
            this.tempFile = new File(
                    target.getParentFile(),
                    TEMP_PREFIX + requestId + "_" + System.nanoTime());
            try {
                this.output = new FileOutputStream(tempFile);
            } catch (IOException e) {
                throw new BridgeError(
                        "INTERNAL", "cannot open staging file: " + e.getMessage(), false);
            }
        }

        void write(byte[] chunk) {
            if (failure != null) {
                return;
            }
            if (received + chunk.length > expectedSize) {
                failure = BridgeError.badRequest("SharedPutData exceeded declared size");
                return;
            }
            try {
                output.write(chunk);
            } catch (IOException e) {
                failure = new BridgeError(
                        "INTERNAL", "staging write failed: " + e.getMessage(), false);
                return;
            }
            digest.update(chunk);
            received += chunk.length;
        }

        JSONObject commit() throws BridgeError {
            try {
                if (failure != null) {
                    throw failure;
                }
                if (received != expectedSize) {
                    throw BridgeError.badRequest(
                            "SharedPutCommit received " + received + " of " + expectedSize + " bytes");
                }
                if (!MessageDigest.isEqual(digest.digest(), expectedSha256)) {
                    throw BridgeError.badRequest("SharedPutCommit sha256 mismatch");
                }
                try {
                    output.flush();
                    output.getFD().sync();
                    output.close();
                    output = null;
                } catch (IOException e) {
                    throw new BridgeError(
                            "INTERNAL", "cannot sync staged file: " + e.getMessage(), false);
                }

                rejectIfSymlink(target, relPath);
                if (target.exists() && target.isDirectory()) {
                    throw BridgeError.badRequest(
                            "cannot overwrite directory with file: " + relPath);
                }
                // Inspect actual readdir siblings (on Android FUSE, getCanonicalFile() echoes
                // input path casing rather than the stored dentry name). Deleting a case-variant
                // sibling before Os.rename ensures FUSE creates a fresh dentry with exact casing.
                File targetParent = target.getParentFile();
                File[] siblings = (targetParent != null) ? targetParent.listFiles() : null;
                if (siblings != null) {
                    for (File s : siblings) {
                        String sName = s.getName();
                        if (sName.equalsIgnoreCase(target.getName())
                                && !sName.equals(target.getName())) {
                            if (s.isDirectory()) {
                                throw BridgeError.badRequest(
                                        "cannot overwrite directory with file: " + relPath);
                            }
                            //noinspection ResultOfMethodCallIgnored
                            s.delete();
                            break;
                        }
                    }
                }
                if (mtimeMs > 0L) {
                    tempFile.setLastModified(mtimeMs);
                }
                try {
                    Os.rename(tempFile.getAbsolutePath(), target.getAbsolutePath());
                } catch (ErrnoException e) {
                    throw new BridgeError(
                            "INTERNAL", "atomic rename failed: " + e.getMessage(), false);
                }
                if (mtimeMs > 0L) {
                    target.setLastModified(mtimeMs);
                }
                long actualMtime = target.lastModified();
                scanMediaQuietly(target.getAbsolutePath());
                WsaSharedDocumentsProvider.notifyParentChanged(context, relPath);
                try {
                    return new JSONObject()
                            .put("path", relPath)
                            .put("isDir", false)
                            .put("size", expectedSize)
                            .put("mtimeMs", actualMtime);
                } catch (JSONException e) {
                    throw new IllegalStateException(e);
                }
            } finally {
                abandon();
            }
        }

        void abandon() {
            if (output != null) {
                try {
                    output.close();
                } catch (IOException ignored) {
                }
                output = null;
            }
            if (tempFile.exists()) {
                //noinspection ResultOfMethodCallIgnored
                tempFile.delete();
            }
        }
    }

    byte[] getChunk(JSONObject req) throws BridgeError {
        File root = ensureGuestRootReady();
        String relPath = req.optString("path", null);
        File target = resolveSafePath(root, relPath, false);

        long offset = req.optLong("offset", 0L);
        int maxBytes = req.optInt(
                "maxBytes", Protocol.MAX_DATA - Protocol.SHARED_GET_HEADER_SIZE);
        int maxAllowed = Protocol.MAX_DATA - Protocol.SHARED_GET_HEADER_SIZE;
        if (offset < 0L) {
            throw BridgeError.badRequest("offset must be >= 0");
        }
        if (maxBytes < 1 || maxBytes > maxAllowed) {
            throw BridgeError.badRequest("maxBytes must be 1.." + maxAllowed);
        }

        StructStat st;
        try {
            st = Os.lstat(target.getAbsolutePath());
        } catch (ErrnoException e) {
            if (e.errno == OsConstants.ENOENT) {
                throw BridgeError.badRequest("shared file not found: " + relPath);
            }
            throw new BridgeError("INTERNAL", "lstat failed: " + e.getMessage(), false);
        }
        if (OsConstants.S_ISLNK(st.st_mode) || !OsConstants.S_ISREG(st.st_mode)) {
            throw BridgeError.badRequest("shared path is not a regular file: " + relPath);
        }

        long mtimeMs = target.lastModified();
        try (RandomAccessFile raf = new RandomAccessFile(target, "r")) {
            long totalSize = raf.length();
            if (offset > totalSize) {
                offset = totalSize;
            }
            int toRead = (int) Math.min((long) maxBytes, totalSize - offset);
            byte[] payload = new byte[Protocol.SHARED_GET_HEADER_SIZE + toRead];
            int read = 0;
            if (toRead > 0) {
                raf.seek(offset);
                while (read < toRead) {
                    int n = raf.read(
                            payload, Protocol.SHARED_GET_HEADER_SIZE + read, toRead - read);
                    if (n <= 0) {
                        break;
                    }
                    read += n;
                }
            }
            if (read != toRead) {
                byte[] trimmed = new byte[Protocol.SHARED_GET_HEADER_SIZE + read];
                System.arraycopy(payload, Protocol.SHARED_GET_HEADER_SIZE,
                        trimmed, Protocol.SHARED_GET_HEADER_SIZE, read);
                payload = trimmed;
            }
            boolean eof = (offset + read) >= totalSize;
            ByteBuffer hdr = ByteBuffer.wrap(payload, 0, Protocol.SHARED_GET_HEADER_SIZE)
                    .order(ByteOrder.LITTLE_ENDIAN);
            hdr.putInt(eof ? 1 : 0);
            hdr.putLong(totalSize);
            hdr.putLong(mtimeMs);
            return payload;
        } catch (IOException e) {
            throw new BridgeError("INTERNAL", "read failed: " + e.getMessage(), false);
        }
    }

    JSONObject delete(JSONObject req) throws BridgeError {
        File root = ensureGuestRootReady();
        String relPath = req.optString("path", null);
        String[] segments = validateRelativePath(relPath, false);
        File cur = root;
        for (int i = 0; i < segments.length - 1; i++) {
            cur = new File(cur, segments[i]);
            rejectIfSymlink(cur, relPath);
        }
        File target = new File(cur, segments[segments.length - 1]);
        boolean deleted = deleteRecursivelyNoFollow(target);
        if (deleted) {
            scanMediaQuietly(target.getAbsolutePath());
            WsaSharedDocumentsProvider.notifyParentChanged(context, relPath);
        }
        try {
            return new JSONObject()
                    .put("path", relPath)
                    .put("deleted", deleted);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    static boolean deleteRecursivelyNoFollow(File target) {
        StructStat st;
        try {
            st = Os.lstat(target.getAbsolutePath());
        } catch (ErrnoException e) {
            return false;
        }
        if (OsConstants.S_ISDIR(st.st_mode) && !OsConstants.S_ISLNK(st.st_mode)) {
            File[] children = target.listFiles();
            if (children != null) {
                for (File child : children) {
                    deleteRecursivelyNoFollow(child);
                }
            }
        }
        return target.delete();
    }

    private void scanMediaQuietly(String absPath) {
        try {
            MediaScannerConnection.scanFile(context, new String[] {absPath}, null, null);
        } catch (RuntimeException e) {
            Log.w(TAG, "MediaScannerConnection.scanFile skipped: " + e.getMessage());
        }
    }
}
