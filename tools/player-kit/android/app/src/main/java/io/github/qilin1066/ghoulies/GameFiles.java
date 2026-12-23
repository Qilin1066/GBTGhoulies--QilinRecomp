package io.github.qilin1066.ghoulies;

import android.database.Cursor;
import android.database.MatrixCursor;
import android.os.CancellationSignal;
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

// The game's data folder in Android's Files app: the saves and their history, the settings file,
// texture packs, controller mappings, captures and the log. Apps have no other way to a folder of
// this one's. A document's name here is its path in the folder; the folder's own is ".".
public final class GameFiles extends DocumentsProvider {
    private static final String TOP = ".";
    private static final String[] ROOT_COLUMNS = { Root.COLUMN_ROOT_ID, Root.COLUMN_DOCUMENT_ID, Root.COLUMN_TITLE,
        Root.COLUMN_ICON, Root.COLUMN_FLAGS, Root.COLUMN_AVAILABLE_BYTES };
    private static final String[] COLUMNS = { Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME,
        Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE, Document.COLUMN_LAST_MODIFIED, Document.COLUMN_FLAGS };

    @Override public boolean onCreate() { return true; }

    private File folder() { return Saves.dataFolder(getContext()); }

    private File file(String id) throws FileNotFoundException {
        try {
            File top = folder().getCanonicalFile();
            File file = id.equals(TOP) ? top : new File(top, id).getCanonicalFile();
            if (!file.equals(top) && !file.getPath().startsWith(top.getPath() + File.separator)) throw new FileNotFoundException(id);
            return file;
        } catch (FileNotFoundException e) {
            throw e;
        } catch (IOException e) {
            throw new FileNotFoundException(id);
        }
    }

    private String id(File file) throws FileNotFoundException {
        String top = file(TOP).getPath();
        return file.getPath().equals(top) ? TOP : file.getPath().substring(top.length() + 1);
    }

    @Override public Cursor queryRoots(String[] projection) {
        MatrixCursor roots = new MatrixCursor(projection != null ? projection : ROOT_COLUMNS);
        File folder = folder();
        if (!folder.isDirectory()) return roots;  // nothing there before the game's first start
        roots.newRow().add(Root.COLUMN_ROOT_ID, "data").add(Root.COLUMN_DOCUMENT_ID, TOP)
            .add(Root.COLUMN_TITLE, getContext().getString(R.string.app_name))
            .add(Root.COLUMN_ICON, R.mipmap.ic_launcher)
            .add(Root.COLUMN_FLAGS, Root.FLAG_LOCAL_ONLY | Root.FLAG_SUPPORTS_CREATE | Root.FLAG_SUPPORTS_IS_CHILD)
            .add(Root.COLUMN_AVAILABLE_BYTES, folder.getUsableSpace());
        return roots;
    }

    private void add(MatrixCursor cursor, File file) throws FileNotFoundException {
        String id = id(file);
        int flags = id.equals(TOP) ? 0 : Document.FLAG_SUPPORTS_DELETE | Document.FLAG_SUPPORTS_RENAME;
        flags |= file.isDirectory() ? Document.FLAG_DIR_SUPPORTS_CREATE : Document.FLAG_SUPPORTS_WRITE;
        cursor.newRow().add(Document.COLUMN_DOCUMENT_ID, id)
            .add(Document.COLUMN_DISPLAY_NAME, id.equals(TOP) ? getContext().getString(R.string.app_name) : file.getName())
            .add(Document.COLUMN_MIME_TYPE, type(file)).add(Document.COLUMN_SIZE, file.isDirectory() ? null : file.length())
            .add(Document.COLUMN_LAST_MODIFIED, file.lastModified()).add(Document.COLUMN_FLAGS, flags);
    }

    private static String type(File file) {
        if (file.isDirectory()) return Document.MIME_TYPE_DIR;
        String name = file.getName().toLowerCase(Locale.ROOT);
        String end = name.substring(name.lastIndexOf('.') + 1);
        if (end.equals("ini") || end.equals("log")) return "text/plain";
        String type = MimeTypeMap.getSingleton().getMimeTypeFromExtension(end);
        return type != null ? type : "application/octet-stream";
    }

    @Override public Cursor queryDocument(String id, String[] projection) throws FileNotFoundException {
        File file = file(id);
        if (!file.exists()) throw new FileNotFoundException(id);
        MatrixCursor cursor = new MatrixCursor(projection != null ? projection : COLUMNS);
        add(cursor, file);
        return cursor;
    }

    @Override public Cursor queryChildDocuments(String parent, String[] projection, String order) throws FileNotFoundException {
        MatrixCursor cursor = new MatrixCursor(projection != null ? projection : COLUMNS);
        File[] files = file(parent).listFiles();
        if (files != null) for (File file : files) add(cursor, file);
        cursor.setNotificationUri(getContext().getContentResolver(), children(parent));
        return cursor;
    }

    private android.net.Uri children(String parent) {
        return DocumentsContract.buildChildDocumentsUri(getContext().getPackageName() + ".files", parent);
    }

    private void changed(File folder) throws FileNotFoundException {
        getContext().getContentResolver().notifyChange(children(id(folder)), null);
    }

    @Override public boolean isChildDocument(String parent, String id) {
        try {
            String top = file(parent).getPath(), path = file(id).getPath();
            return path.equals(top) || path.startsWith(top + File.separator);
        } catch (FileNotFoundException e) {
            return false;
        }
    }

    @Override public ParcelFileDescriptor openDocument(String id, String mode, CancellationSignal signal) throws FileNotFoundException {
        return ParcelFileDescriptor.open(file(id), ParcelFileDescriptor.parseMode(mode));
    }

    private static void checkName(String name) throws FileNotFoundException {
        if (name.isEmpty() || name.equals(".") || name.equals("..") || name.contains("/")) throw new FileNotFoundException(name);
    }

    @Override public String createDocument(String parent, String type, String name) throws FileNotFoundException {
        checkName(name);
        File folder = file(parent), file = new File(folder, name);
        // A name that is taken: "name (2).ext", as Android's own storage does.
        int dot = name.lastIndexOf('.');
        for (int n = 2; file.exists(); ++n)
            file = new File(folder, dot > 0 ? name.substring(0, dot) + " (" + n + ")" + name.substring(dot) : name + " (" + n + ")");
        try {
            if (!(Document.MIME_TYPE_DIR.equals(type) ? file.mkdir() : file.createNewFile())) throw new FileNotFoundException(name);
        } catch (FileNotFoundException e) {
            throw e;
        } catch (IOException e) {
            throw new FileNotFoundException(name + ": " + e.getMessage());
        }
        changed(folder);
        return id(file);
    }

    @Override public String renameDocument(String id, String name) throws FileNotFoundException {
        checkName(name);
        File file = file(id), to = new File(file.getParentFile(), name);
        if (id.equals(TOP) || to.exists() || !file.renameTo(to)) throw new FileNotFoundException(name);
        changed(to.getParentFile());
        return id(to);
    }

    @Override public void deleteDocument(String id) throws FileNotFoundException {
        File file = file(id);
        if (id.equals(TOP)) throw new FileNotFoundException(id);
        try {
            DeviceBuild.clearTree(file.toPath());
        } catch (IOException e) {
            throw new FileNotFoundException(id + ": " + e.getMessage());
        }
        changed(file.getParentFile());
    }
}
