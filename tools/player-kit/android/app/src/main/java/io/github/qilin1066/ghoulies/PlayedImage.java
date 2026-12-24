package io.github.qilin1066.ghoulies;

import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.UriPermission;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.List;

// The disc played from the player's own image, without the gigabytes of a copy: the app's folder
// for the disc then holds default.xbe (what the build reads), the disc's folders, empty, and a file
// that says which document the rest is read from (the runtime's --game-image-fd).
final class PlayedImage {
    private static final String NAME = "played-from.image";

    // Android's own providers of files on the device: their documents are plain files, which can be
    // read anywhere at any time. An online storage's may be neither.
    private static final List<String> LOCAL = List.of("com.android.externalstorage.documents",
        "com.android.providers.downloads.documents", "com.android.providers.media.documents");

    private PlayedImage() {}

    static boolean local(Uri uri) {
        return "file".equals(uri.getScheme()) || "content".equals(uri.getScheme()) && LOCAL.contains(uri.getAuthority());
    }

    // The document the disc in `folder` is read from; null for a disc that is all there.
    static Uri of(File folder) {
        Path file = folder.toPath().resolve(NAME);
        if (!Files.isRegularFile(file)) return null;
        try {
            return Uri.parse(new String(Files.readAllBytes(file), StandardCharsets.UTF_8));
        } catch (IOException e) {
            return Uri.EMPTY;  // (not a copy all the same)
        }
    }

    static ParcelFileDescriptor open(Context context, Uri uri) throws IOException {
        ParcelFileDescriptor file = openAny(context, uri);
        if (file.getStatSize() > 0) return file;
        file.close();
        throw new IOException(context.getString(R.string.image_unreadable));
    }

    // Also what turns out to be a stream.
    static ParcelFileDescriptor openAny(Context context, Uri uri) throws IOException {
        Exception why = null;
        try {
            ParcelFileDescriptor file = context.getContentResolver().openFileDescriptor(uri, "r");
            if (file != null) return file;
        } catch (IOException | RuntimeException e) {  // gone, the permission taken back, a provider that fell over
            why = e;
        }
        throw new Trouble.Told(context.getString(R.string.image_unreadable), why);
    }

    // Whether that image is gone: deleted, renamed, or on a drive that isn't there.
    static boolean missing(Context context, File folder) {
        Uri uri = of(folder);
        if (uri == null) return false;
        try (ParcelFileDescriptor file = open(context, uri)) {
            return false;
        } catch (IOException e) {
            return true;
        }
    }

    // The disc in an open image, within outside.source.
    static DiscSource disc(Outside outside, ParcelFileDescriptor image) throws IOException {
        outside.keep(image);
        return new XboxDisc(outside.keep(new FileInputStream(image.getFileDescriptor())).getChannel());
    }

    // DiscImport.copy's counterpart: default.xbe and the empty folders.
    static void link(Context context, Uri uri, File target, Job.Progress progress) throws IOException, InterruptedException {
        progress.show(context.getString(R.string.reading_disc), -1);
        try (Outside outside = new Outside()) {
            DiscImport.bootOnly(context, outside.source(() -> disc(outside, open(context, uri))), target, progress);
        }
        Files.write(target.toPath().resolve(NAME), uri.toString().getBytes(StandardCharsets.UTF_8), StandardOpenOption.CREATE_NEW);
    }

    // The right to read a document again after a restart is kept for the one played from and no
    // other: Android keeps a limited number of them. Not while a copy reads another. `asked`: one the
    // player is being asked about, or null.
    static void dropOthers(Context context, Uri asked) {
        File folder = LauncherActivity.gameFolder(context);
        // The card the disc's folder is on isn't there (it is found some seconds after a restart): which
        // image it is played from isn't known now, and a right let go never comes back by itself.
        if (!folder.isDirectory()) return;
        Uri used = of(folder);
        if (Uri.EMPTY.equals(used)) return;  // (nor when it can't be read)
        ContentResolver resolver = context.getContentResolver();
        for (UriPermission kept : resolver.getPersistedUriPermissions()) {
            if (kept.getUri().equals(used) || kept.getUri().equals(asked)) continue;
            try {
                resolver.releasePersistableUriPermission(kept.getUri(), Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException e) {
                // Gone already.
            }
        }
    }
}
