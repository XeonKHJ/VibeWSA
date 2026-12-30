package org.wsa.bridge;

import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.media.MediaScannerConnection;
import android.net.Uri;
import android.os.CancellationSignal;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.provider.DocumentsContract.Root;
import android.provider.DocumentsProvider;
import android.webkit.MimeTypeMap;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.util.Locale;

/**
 * Exposes {@code /storage/emulated/0/Download/WindowsShared} as a native Android
 * {@link DocumentsProvider} ("Windows Shared") in Android's Files app and system file pickers.
 *
 * <p>Follows AOSP {@code ExternalStorageProvider}'s non-empty colon-prefixed document ID scheme
 * ({@code "shared:"} for root, {@code "shared:<relPath>"} for descendants) so
 * {@link DocumentsProvider}'s internal {@code UriMatcher} ({@code document/<id>} and
 * {@code document/<id>/children}) always receives a non-empty path segment and can never collide
 * with valid filenames ({@code ':'} is forbidden in relative paths).
 */
public final class WsaSharedDocumentsProvider extends DocumentsProvider {
    public static final String AUTHORITY = "org.wsa.bridge.shared";
    public static final String ROOT_ID = "wsa_windows_shared";
    public static final String ROOT_DOC_ID = "shared:";

    private static final String[] DEFAULT_ROOT_PROJECTION = new String[] {
            Root.COLUMN_ROOT_ID,
            Root.COLUMN_FLAGS,
            Root.COLUMN_ICON,
            Root.COLUMN_TITLE,
            Root.COLUMN_SUMMARY,
            Root.COLUMN_DOCUMENT_ID,
            Root.COLUMN_AVAILABLE_BYTES,
    };

    private static final String[] DEFAULT_DOCUMENT_PROJECTION = new String[] {
            Document.COLUMN_DOCUMENT_ID,
            Document.COLUMN_MIME_TYPE,
            Document.COLUMN_DISPLAY_NAME,
            Document.COLUMN_LAST_MODIFIED,
            Document.COLUMN_FLAGS,
            Document.COLUMN_SIZE,
    };

    private final Handler closeHandler = new Handler(Looper.getMainLooper());

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public Cursor queryRoots(String[] projection) {
        MatrixCursor result = new MatrixCursor(
                projection != null ? projection : DEFAULT_ROOT_PROJECTION);
        File rootDir = SharedFolderController.guestRootDir();
        if (SharedFolderController.isStorageReady() && !rootDir.exists()) {
            //noinspection ResultOfMethodCallIgnored
            rootDir.mkdirs();
        }
        MatrixCursor.RowBuilder row = result.newRow();
        row.add(Root.COLUMN_ROOT_ID, ROOT_ID);
        row.add(Root.COLUMN_FLAGS,
                Root.FLAG_LOCAL_ONLY
                        | Root.FLAG_SUPPORTS_CREATE
                        | Root.FLAG_SUPPORTS_IS_CHILD);
        row.add(Root.COLUMN_ICON, android.R.drawable.ic_menu_share);
        row.add(Root.COLUMN_TITLE, "Windows Shared");
        row.add(Root.COLUMN_SUMMARY, "Synced with Windows Downloads\\WSA");
        row.add(Root.COLUMN_DOCUMENT_ID, ROOT_DOC_ID);
        row.add(Root.COLUMN_AVAILABLE_BYTES,
                rootDir.exists() ? rootDir.getUsableSpace() : 0L);
        return result;
    }

    @Override
    public Cursor queryDocument(String documentId, String[] projection)
            throws FileNotFoundException {
        MatrixCursor result = new MatrixCursor(
                projection != null ? projection : DEFAULT_DOCUMENT_PROJECTION);
        String relPath = relPathForDocId(documentId);
        File file = fileForRelPath(relPath, true);
        includeFile(result, relPath, file);
        return result;
    }

    @Override
    public Cursor queryChildDocuments(String parentDocumentId, String[] projection,
            String sortOrder) throws FileNotFoundException {
        String parentRel = relPathForDocId(parentDocumentId);
        String canonicalParentDocId = docIdForRelPath(parentRel);
        MatrixCursor result = new MatrixCursor(
                projection != null ? projection : DEFAULT_DOCUMENT_PROJECTION);
        Context ctx = getContext();
        if (ctx != null) {
            Uri notifyUri = DocumentsContract.buildChildDocumentsUri(
                    AUTHORITY, canonicalParentDocId);
            result.setNotificationUri(ctx.getContentResolver(), notifyUri);
        }
        if (!SharedFolderController.isStorageReady()) {
            return result;
        }
        File parent = fileForRelPath(parentRel, true);
        File[] children = parent.listFiles();
        if (children == null) {
            return result;
        }
        for (File child : children) {
            String name = child.getName();
            if (name.startsWith(SharedFolderController.TEMP_PREFIX)) {
                continue;
            }
            if (SharedFolderController.isSymlink(child)) {
                continue;
            }
            try {
                SharedFolderController.validateSegment(name);
            } catch (BridgeError ignored) {
                continue;
            }
            String childRel = parentRel.isEmpty() ? name : (parentRel + "/" + name);
            includeFile(result, childRel, child);
        }
        return result;
    }

    @Override
    public boolean isChildDocument(String parentDocumentId, String documentId) {
        final String parentRel;
        final String childRel;
        try {
            parentRel = relPathForDocId(parentDocumentId);
            childRel = relPathForDocId(documentId);
        } catch (FileNotFoundException e) {
            return false;
        }
        if (childRel.isEmpty()) {
            return false;
        }
        try {
            SharedFolderController.validateRelativePath(childRel, false);
            if (!parentRel.isEmpty()) {
                SharedFolderController.validateRelativePath(parentRel, false);
            }
        } catch (BridgeError e) {
            return false;
        }
        if (parentRel.isEmpty()) {
            return true;
        }
        return childRel.equals(parentRel) || childRel.startsWith(parentRel + "/");
    }

    @Override
    public ParcelFileDescriptor openDocument(String documentId, String mode,
            CancellationSignal signal) throws FileNotFoundException {
        String relPath = relPathForDocId(documentId);
        if (relPath.isEmpty()) {
            throw new FileNotFoundException("Cannot open root directory as file");
        }
        File file = fileForRelPath(relPath, true);
        if (!file.isFile()) {
            throw new FileNotFoundException("Not a regular file: " + relPath);
        }
        int accessMode = ParcelFileDescriptor.parseMode(mode);
        boolean isWrite = (mode != null && (mode.indexOf('w') >= 0 || mode.indexOf('a') >= 0));
        if (!isWrite) {
            return ParcelFileDescriptor.open(file, accessMode);
        }
        try {
            return ParcelFileDescriptor.open(file, accessMode, closeHandler, e -> {
                Context ctx = getContext();
                if (ctx != null) {
                    try {
                        MediaScannerConnection.scanFile(
                                ctx, new String[] {file.getAbsolutePath()}, null, null);
                    } catch (RuntimeException ignored) {
                    }
                    notifyParentChanged(ctx, relPath);
                }
            });
        } catch (IOException e) {
            throw new FileNotFoundException("Failed to open for write: " + e.getMessage());
        }
    }

    @Override
    public String createDocument(String parentDocumentId, String mimeType, String displayName)
            throws FileNotFoundException {
        String parentRel = relPathForDocId(parentDocumentId);
        File parent = fileForRelPath(parentRel, true);
        if (!parent.isDirectory()) {
            throw new FileNotFoundException("Parent is not a directory: " + parentRel);
        }
        String cleanName = sanitizeDisplayName(displayName);
        boolean isDir = Document.MIME_TYPE_DIR.equals(mimeType);
        File target = deduplicateTarget(parent, cleanName, isDir);
        try {
            SharedFolderController.validateSegment(target.getName());
        } catch (BridgeError e) {
            throw new FileNotFoundException(e.getMessage());
        }

        boolean ok;
        try {
            ok = isDir ? target.mkdir() : target.createNewFile();
        } catch (IOException e) {
            throw new FileNotFoundException("Cannot create document: " + e.getMessage());
        }
        if (!ok) {
            throw new FileNotFoundException("Failed to create: " + target.getName());
        }
        String newRel = parentRel.isEmpty()
                ? target.getName()
                : (parentRel + "/" + target.getName());
        Context ctx = getContext();
        if (ctx != null) {
            notifyParentChanged(ctx, newRel);
        }
        return docIdForRelPath(newRel);
    }

    @Override
    public void deleteDocument(String documentId) throws FileNotFoundException {
        String relPath = relPathForDocId(documentId);
        if (relPath.isEmpty()) {
            throw new FileNotFoundException("Cannot delete shared root directory");
        }
        File file = fileForRelPath(relPath, true);
        if (!SharedFolderController.deleteRecursivelyNoFollow(file)) {
            throw new FileNotFoundException("Failed to delete: " + relPath);
        }
        Context ctx = getContext();
        if (ctx != null) {
            notifyParentChanged(ctx, relPath);
        }
    }

    @Override
    public String renameDocument(String documentId, String displayName)
            throws FileNotFoundException {
        String relPath = relPathForDocId(documentId);
        if (relPath.isEmpty()) {
            throw new FileNotFoundException("Cannot rename shared root directory");
        }
        File source = fileForRelPath(relPath, true);
        File parent = source.getParentFile();
        if (parent == null) {
            throw new FileNotFoundException("Missing parent directory");
        }
        String cleanName = sanitizeDisplayName(displayName);
        try {
            SharedFolderController.validateSegment(cleanName);
        } catch (BridgeError e) {
            throw new FileNotFoundException(e.getMessage());
        }
        boolean caseOnlySameFile = source.getName().equalsIgnoreCase(cleanName)
                && !source.getName().equals(cleanName);
        File dest = caseOnlySameFile
                ? new File(parent, cleanName)
                : deduplicateTarget(parent, cleanName, source.isDirectory());
        if (caseOnlySameFile) {
            File stage = new File(parent,
                    SharedFolderController.TEMP_PREFIX + "ren_" + System.nanoTime());
            if (!source.renameTo(stage) || !stage.renameTo(dest)) {
                throw new FileNotFoundException("Failed case-only rename " + relPath);
            }
        } else if (!source.renameTo(dest)) {
            throw new FileNotFoundException("Failed to rename " + relPath);
        }
        int slash = relPath.lastIndexOf('/');
        String parentRel = (slash >= 0) ? relPath.substring(0, slash) : "";
        String newRel = parentRel.isEmpty() ? dest.getName() : (parentRel + "/" + dest.getName());
        Context ctx = getContext();
        if (ctx != null) {
            notifyParentChanged(ctx, relPath);
            notifyParentChanged(ctx, newRel);
        }
        return docIdForRelPath(newRel);
    }

    static String docIdForRelPath(String relPath) {
        if (relPath == null || relPath.isEmpty()) {
            return ROOT_DOC_ID;
        }
        return ROOT_DOC_ID + relPath;
    }

    private static String relPathForDocId(String documentId) throws FileNotFoundException {
        if (documentId == null || ROOT_DOC_ID.equals(documentId) || ROOT_ID.equals(documentId)) {
            return "";
        }
        if (documentId.startsWith(ROOT_DOC_ID)) {
            return documentId.substring(ROOT_DOC_ID.length());
        }
        throw new FileNotFoundException("Unsupported documentId: " + documentId);
    }

    static void notifyParentChanged(Context context, String relPath) {
        if (context == null) {
            return;
        }
        String norm = (relPath == null) ? "" : relPath;
        if (norm.startsWith(ROOT_DOC_ID)) {
            norm = norm.substring(ROOT_DOC_ID.length());
        }
        int slash = norm.lastIndexOf('/');
        String parentRel = (slash >= 0) ? norm.substring(0, slash) : "";
        String parentDocId = docIdForRelPath(parentRel);
        try {
            Uri uri = DocumentsContract.buildChildDocumentsUri(AUTHORITY, parentDocId);
            context.getContentResolver().notifyChange(uri, null);
            if (!ROOT_DOC_ID.equals(parentDocId)) {
                Uri rootUri = DocumentsContract.buildChildDocumentsUri(AUTHORITY, ROOT_DOC_ID);
                context.getContentResolver().notifyChange(rootUri, null);
            }
        } catch (RuntimeException ignored) {
        }
    }

    private static File fileForRelPath(String relPath, boolean mustExist)
            throws FileNotFoundException {
        File root;
        try {
            root = SharedFolderController.ensureGuestRootReady();
        } catch (BridgeError e) {
            throw new FileNotFoundException(e.getMessage());
        }
        File target;
        try {
            target = SharedFolderController.resolveSafePath(root, relPath, true);
        } catch (BridgeError e) {
            throw new FileNotFoundException(e.getMessage());
        }
        if (mustExist && !target.exists()) {
            throw new FileNotFoundException("Document does not exist: " + relPath);
        }
        return target;
    }

    private static void includeFile(MatrixCursor result, String relPath, File file) {
        boolean isRoot = relPath.isEmpty();
        boolean isDir = file.isDirectory();
        int flags = 0;
        if (isDir) {
            flags |= Document.FLAG_DIR_SUPPORTS_CREATE;
        } else {
            flags |= Document.FLAG_SUPPORTS_WRITE;
        }
        if (!isRoot) {
            flags |= Document.FLAG_SUPPORTS_DELETE | Document.FLAG_SUPPORTS_RENAME;
        }

        String displayName = isRoot ? "Windows Shared" : file.getName();
        String mimeType = isDir ? Document.MIME_TYPE_DIR : guessMimeType(file.getName());

        MatrixCursor.RowBuilder row = result.newRow();
        row.add(Document.COLUMN_DOCUMENT_ID, docIdForRelPath(relPath));
        row.add(Document.COLUMN_DISPLAY_NAME, displayName);
        row.add(Document.COLUMN_SIZE, isDir ? 0L : file.length());
        row.add(Document.COLUMN_MIME_TYPE, mimeType);
        row.add(Document.COLUMN_LAST_MODIFIED, file.lastModified());
        row.add(Document.COLUMN_FLAGS, flags);
    }

    private static String guessMimeType(String name) {
        int dot = name.lastIndexOf('.');
        if (dot >= 0 && dot + 1 < name.length()) {
            String ext = name.substring(dot + 1).toLowerCase(Locale.ROOT);
            String mime = MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext);
            if (mime != null && !mime.isEmpty()) {
                return mime;
            }
        }
        return "application/octet-stream";
    }

    private static String sanitizeDisplayName(String displayName) throws FileNotFoundException {
        if (displayName == null) {
            throw new FileNotFoundException("Display name is required");
        }
        String trimmed = displayName.trim();
        while (trimmed.endsWith(".") || trimmed.endsWith(" ")) {
            trimmed = trimmed.substring(0, trimmed.length() - 1);
        }
        if (trimmed.isEmpty() || trimmed.indexOf('/') >= 0 || trimmed.indexOf('\\') >= 0) {
            throw new FileNotFoundException("Invalid display name: " + displayName);
        }
        return trimmed;
    }

    private static File deduplicateTarget(File parent, String name, boolean isDir) {
        File candidate = new File(parent, name);
        if (!candidate.exists()) {
            return candidate;
        }
        String stem = name;
        String ext = "";
        if (!isDir) {
            int dot = name.lastIndexOf('.');
            if (dot > 0) {
                stem = name.substring(0, dot);
                ext = name.substring(dot);
            }
        }
        for (int n = 1; n <= 999; n++) {
            File alt = new File(parent, stem + " (" + n + ")" + ext);
            if (!alt.exists()) {
                return alt;
            }
        }
        return new File(parent, stem + "_" + System.currentTimeMillis() + ext);
    }
}
