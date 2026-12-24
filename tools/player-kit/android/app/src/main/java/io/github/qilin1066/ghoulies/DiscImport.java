package io.github.qilin1066.ghoulies;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.List;

// Copies the player's disc into the app: what it is is checked before its gigabytes are copied,
// and that there is room for them.
final class DiscImport {
    private static final long STEP = 8L << 20;       // how often the progress is said
    private static final long SPARE = 256L << 20;    // left free beside the copy

    private DiscImport() {}

    // `build`: the game is built from it next, which takes room of its own.
    static void copy(Context context, DiscSource source, File target, boolean build, Job.Progress progress)
            throws IOException, InterruptedException {
        progress.show(context.getString(R.string.reading_disc), -1);
        DiscSource.Entry boot = null;
        long total = 0;
        List<DiscSource.Entry> files = new ArrayList<>();
        Path top = Files.createDirectory(target.toPath());
        for (DiscSource.Entry entry : source.entries()) {
            if (entry.folder) Files.createDirectory(top.resolve(entry.path));
            else if (entry.path.equalsIgnoreCase(DocumentTree.BOOT)) boot = entry;
            else files.add(entry);
            total += Math.max(entry.size, 0);
        }
        if (boot == null) throw new IOException(context.getString(R.string.no_disc_in_folder));
        DeviceBuild.makeRoomFor(context, target, total + SPARE, build);
        byte[] buffer = new byte[1 << 20];
        long copied = copyFile(context, source, boot, top.resolve(DocumentTree.BOOT), buffer, 0, total, progress);
        progress.show(context.getString(R.string.checking_disc), -1);
        DeviceBuild.checkDisc(context, target);
        for (DiscSource.Entry file : files)
            copied = copyFile(context, source, file, top.resolve(file.path), buffer, copied, total, progress);
    }

    // default.xbe and the folders, for a disc whose files stay in its image.
    static void bootOnly(Context context, DiscSource source, File target, Job.Progress progress)
            throws IOException, InterruptedException {
        DiscSource.Entry boot = null;
        Path top = Files.createDirectory(target.toPath());
        for (DiscSource.Entry entry : source.entries()) {
            if (entry.folder) Files.createDirectory(top.resolve(entry.path));
            else if (entry.path.equalsIgnoreCase(DocumentTree.BOOT)) boot = entry;
        }
        if (boot == null) throw new IOException(context.getString(R.string.no_disc_in_folder));
        DeviceBuild.makeRoomFor(context, target, boot.size + (16L << 20), true);
        copyFile(context, source, boot, top.resolve(DocumentTree.BOOT), new byte[1 << 16], 0, boot.size, progress);
        progress.show(context.getString(R.string.checking_disc), -1);
        DeviceBuild.checkDisc(context, target);
    }

    static long megabytes(long bytes) { return (bytes + (1 << 20) - 1) >> 20; }

    // A provider's own words (a path, a permission's name) say nothing to the player, and a card or
    // drive pulled out is the likeliest reason.
    private static Trouble.Told unreadable(Context context, DiscSource.Entry file, Exception why) {
        return new Trouble.Told(context.getString(R.string.file_unreadable, file.path), why);
    }

    private static InputStream open(Context context, DiscSource source, DiscSource.Entry file) throws IOException {
        try {
            return source.open(file);
        } catch (IOException | RuntimeException e) {
            throw unreadable(context, file, e);
        }
    }

    private static int read(Context context, InputStream input, DiscSource.Entry file, byte[] buffer) throws IOException {
        try {
            return input.read(buffer);
        } catch (IOException e) {
            throw unreadable(context, file, e);
        }
    }

    private static long copyFile(Context context, DiscSource source, DiscSource.Entry file, Path to, byte[] buffer,
            long copied, long total, Job.Progress progress) throws IOException, InterruptedException {
        long before = copied;
        try (InputStream input = open(context, source, file);
             OutputStream output = Files.newOutputStream(to, StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
            for (int size; (size = read(context, input, file, buffer)) != -1;) {
                if (Thread.interrupted()) throw new InterruptedException();
                output.write(buffer, 0, size);
                long said = copied / STEP;
                copied += size;
                if (copied / STEP != said)
                    progress.show(context.getString(R.string.copying_disc, megabytes(copied), megabytes(Math.max(total, copied))),
                        total <= 0 ? -1 : (int) Math.min(100, copied * 100 / total));
            }
        }
        if (file.size >= 0 && copied - before != file.size)
            throw new IOException(context.getString(R.string.file_cut_short, file.path));
        return copied;
    }
}
