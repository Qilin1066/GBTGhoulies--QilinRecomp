package io.github.qilin1066.ghoulies;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

// The extracted disc in a folder the player chose with Android's picker.
final class DocumentTree implements DiscSource {
    static final String BOOT = "default.xbe";
    private static final int LOOK_INSIDE = 3;  // folders deep, for a disc's folder inside the chosen one

    private static final class Child {
        final String id, name;
        final boolean folder;
        final long size;

        Child(String id, String name, boolean folder, long size) {
            this.id = id;
            this.name = name;
            this.folder = folder;
            this.size = size;
        }
    }

    private final Context context;
    private final ContentResolver resolver;
    private final Uri tree;

    DocumentTree(Context context, Uri tree) {
        this.context = context;
        this.tree = tree;
        resolver = context.getContentResolver();
    }

    private List<Child> children(String parent) throws IOException {
        List<Child> entries = new ArrayList<>();
        Set<String> names = new HashSet<>();
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        String[] columns = { Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE,
            Document.COLUMN_SIZE };
        try (Cursor cursor = resolver.query(children, columns, null, null, null)) {
            if (cursor == null) throw new IOException(context.getString(R.string.folder_unreadable));
            while (cursor.moveToNext()) {
                String id = cursor.getString(0), name = cursor.getString(1), mime = cursor.getString(2);
                if (name != null && name.startsWith(".") && !name.equals(".") && !name.equals("..")) continue;
                if (id == null || id.isEmpty() || mime == null || mime.isEmpty() || name == null || name.isEmpty() ||
                    name.equals(".") || name.equals("..") || name.contains("/") || name.contains("\\"))
                    throw new IOException("The chosen folder contains an invalid file or directory entry.");
                if (!names.add(name)) throw new IOException("The chosen folder contains duplicate entries named " + name + ".");
                entries.add(new Child(id, name, Document.MIME_TYPE_DIR.equals(mime), cursor.isNull(3) ? -1 : cursor.getLong(3)));
            }
        } catch (SecurityException | IllegalArgumentException | UnsupportedOperationException e) {
            throw new IOException(context.getString(R.string.folder_unreadable), e);
        }
        return entries;
    }

    // The disc's folder: the chosen one, or the only one inside it that holds default.xbe (the
    // folder above the disc's is an easy one to choose).
    private String discFolder() throws IOException {
        List<String> level = new ArrayList<>(), found = new ArrayList<>();
        level.add(DocumentsContract.getTreeDocumentId(tree));
        String image = null;
        for (int depth = 0; depth < LOOK_INSIDE && found.isEmpty(); ++depth) {
            List<String> next = new ArrayList<>();
            for (String folder : level) {
                for (Child entry : children(folder)) {
                    String name = entry.name.toLowerCase(Locale.ROOT);
                    if (entry.folder) next.add(entry.id);
                    else if (name.equals(BOOT)) found.add(folder);
                    else if (name.endsWith(".iso") || name.endsWith(".xiso")) image = entry.name;
                }
                if (next.size() > 500) throw new IOException(context.getString(R.string.no_disc_in_folder));
            }
            level = next;
        }
        if (found.size() == 1) return found.get(0);
        if (!found.isEmpty()) throw new IOException(context.getString(R.string.several_discs));
        throw new IOException(image != null ? context.getString(R.string.folder_has_image, image)
                                            : context.getString(R.string.no_disc_in_folder));
    }

    @Override public List<Entry> entries() throws IOException {
        List<Entry> all = new ArrayList<>();
        list(discFolder(), "", all, new HashSet<>());
        return all;
    }

    private void list(String folder, String prefix, List<Entry> into, Set<String> above) throws IOException {
        if (!above.add(folder)) throw new IOException("The chosen folder contains a directory loop.");
        for (Child entry : children(folder)) {
            into.add(new Entry(prefix + entry.name, entry.folder ? 0 : entry.size, entry.folder, entry.id));
            if (entry.folder) list(entry.id, prefix + entry.name + "/", into, above);
        }
        above.remove(folder);
    }

    @Override public InputStream open(Entry file) throws IOException {
        InputStream input = resolver.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, (String) file.place));
        if (input == null) throw new IOException("Cannot open " + file.path + ".");
        return input;
    }
}
