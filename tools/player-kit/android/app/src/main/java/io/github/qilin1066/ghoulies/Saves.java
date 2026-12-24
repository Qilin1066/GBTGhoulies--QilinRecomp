package io.github.qilin1066.ghoulies;

import android.app.ActivityManager;
import android.content.Context;
import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.EOFException;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Arrays;
import java.util.List;
import java.util.stream.Collectors;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

// The game's saves and settings as one .zip the player keeps where they like: uninstalling the
// app deletes its own copy, and a new phone starts without it.
final class Saves {
    // In the data folder: the Xbox hard disk's partition with the saves (its volume header beside
    // it), the disk's configuration area, and the settings. The other partitions are the game's caches.
    private static final String FOLDER = "partition1", HEADER = "partition1.fatx", AREA = "partition0.bin";
    // A backup's first entry: how many files follow, so that one cut short isn't taken for whole.
    private static final String COUNT = "backup.txt";
    private static final long MOST = 1L << 30;
    // Where the player put the on-screen controls. Not among the files counted: a version of the
    // app from before it was kept takes the backup too.
    private static final String CONTROLS = "touch-layout.txt";

    // What else the player has made, beside the settings: the goals reached, the scenes' best times, the runs,
    // the settings' three profiles and the keys from before the mouse. Not counted either.
    private static final String GOALS = "goals.txt", TIMES = "scene_times.txt", RUNS = "runs.txt";

    private Saves() {}

    static File dataFolder(Context context) {
        return new File(context.getFilesDir(), "qilin/" + context.getString(R.string.qilin_game));
    }

    private static String settings(Context context) { return context.getString(R.string.qilin_game) + ".ini"; }

    private static String[] extras(Context context) {
        String game = context.getString(R.string.qilin_game);
        return new String[] { GOALS, TIMES, RUNS, game + "-1.ini", game + "-2.ini", game + "-3.ini", game + "-before-mouse.ini" };
    }

    static boolean any(Context context) { return new File(dataFolder(context), FOLDER).isDirectory(); }

    // The game's own process, which holds its saves open and writes its settings.
    static boolean gameRuns(Context context) {
        List<ActivityManager.RunningAppProcessInfo> all =
            context.getSystemService(ActivityManager.class).getRunningAppProcesses();
        if (all == null) return false;
        for (ActivityManager.RunningAppProcessInfo process : all)
            if (process.processName.endsWith(":game")) return true;
        return false;
    }

    private static String[] names(Context context) {
        return Stream.concat(Stream.of(FOLDER, HEADER, AREA, settings(context)), Stream.of(extras(context))).toArray(String[]::new);
    }

    // A restore the app was ended in the middle of: what it had already replaced (kept in "replacing"
    // until it is through) goes back. Before a restore, a backup, and each start of the game, which
    // would make new, empty saves where they are missing.
    static void recover(Context context) throws IOException {
        Path data = dataFolder(context).toPath(), kept = data.resolve("replacing"), staged = data.resolve("restoring");
        if (!Files.isDirectory(kept)) return;
        DeviceBuild.clearTree(staged);
        Files.createDirectory(staged);
        for (String name : names(context)) {
            if (!Files.exists(kept.resolve(name))) continue;
            if (Files.exists(data.resolve(name))) Files.move(data.resolve(name), staged.resolve(name), StandardCopyOption.ATOMIC_MOVE);
            Files.move(kept.resolve(name), data.resolve(name), StandardCopyOption.ATOMIC_MOVE);
        }
        DeviceBuild.clearTree(kept);
        DeviceBuild.clearTree(staged);
    }

    static void backUp(Context context, OutputStream to) throws IOException {
        recover(context);
        Path data = dataFolder(context).toPath();
        List<Path> files;
        try (Stream<Path> all = Files.walk(data.resolve(FOLDER))) {
            files = all.filter(Files::isRegularFile).sorted().collect(Collectors.toList());
        }
        for (String name : new String[] { HEADER, AREA, settings(context) })
            if (Files.isRegularFile(data.resolve(name))) files.add(data.resolve(name));
        try (ZipOutputStream zip = new ZipOutputStream(new BufferedOutputStream(to))) {
            zip.putNextEntry(new ZipEntry(COUNT));
            zip.write(("files " + files.size() + "\n").getBytes(StandardCharsets.UTF_8));
            zip.closeEntry();
            Path controls = TouchEditor.file(context).toPath();
            if (Files.isRegularFile(controls)) {
                zip.putNextEntry(new ZipEntry(CONTROLS));
                Files.copy(controls, zip);
                zip.closeEntry();
            }
            for (String name : extras(context)) {
                if (!Files.isRegularFile(data.resolve(name))) continue;
                zip.putNextEntry(new ZipEntry(name));
                Files.copy(data.resolve(name), zip);
                zip.closeEntry();
            }
            for (Path file : files) {
                ZipEntry entry = new ZipEntry(data.relativize(file).toString());
                entry.setTime(Files.getLastModifiedTime(file).toMillis());
                zip.putNextEntry(entry);
                Files.copy(file, zip);
                zip.closeEntry();
            }
        }
    }

    // Unpacked whole beside the saves first: a file that isn't a backup, or is damaged, changes
    // nothing. The saves it replaces stay in the data folder as before-restore.
    static void restore(Context context, InputStream from) throws IOException {
        Path data = Files.createDirectories(dataFolder(context).toPath());
        Path staged = data.resolve("restoring"), before = data.resolve("before-restore"), kept = data.resolve("replacing");
        recover(context);
        DeviceBuild.clearTree(staged);
        Files.createDirectory(staged);
        try {
            boolean found = false;
            long room = MOST;
            int wanted = -1, had = 0;  // (-1: a backup from before they were counted)
            try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(from))) {
                byte[] buffer = new byte[65536];
                for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                    String name = entry.getName();
                    if (name.equals(COUNT)) {
                        byte[] said = new byte[32];
                        int size = 0;
                        for (int n; size < said.length && (n = zip.read(said, size, said.length - size)) > 0;) size += n;
                        wanted = Integer.parseInt(new String(said, 0, size, StandardCharsets.UTF_8).replace("files", "").trim());
                        continue;
                    }
                    boolean save = name.startsWith(FOLDER + "/");
                    Path file = staged.resolve(name).normalize();
                    boolean uncounted = name.equals(CONTROLS) || Arrays.asList(extras(context)).contains(name);
                    if (entry.isDirectory() || !save && !uncounted && !name.equals(HEADER) && !name.equals(AREA) && !name.equals(settings(context)))
                        continue;
                    if (!file.startsWith(save ? staged.resolve(FOLDER) : staged))
                        throw new IOException(context.getString(R.string.not_a_backup));
                    Files.createDirectories(file.getParent());
                    try (OutputStream output = Files.newOutputStream(file)) {
                        for (int size; (size = zip.read(buffer)) != -1;) {
                            if ((room -= size) < 0) throw new IOException(context.getString(R.string.not_a_backup));
                            output.write(buffer, 0, size);
                        }
                    }
                    found |= save;
                    if (!uncounted) ++had;
                }
            } catch (ZipException | EOFException | IllegalArgumentException e) {
                throw new IOException(context.getString(R.string.not_a_backup), e);
            }
            if (!found || wanted >= 0 && had != wanted) throw new IOException(context.getString(R.string.not_a_backup));
            // All of it or none: recover() undoes one that fails or is cut off here.
            Files.createDirectory(kept);
            try {
                for (String name : names(context)) {
                    Path now = data.resolve(name), then = staged.resolve(name);
                    if (!Files.exists(then)) continue;
                    if (Files.exists(now)) Files.move(now, kept.resolve(name), StandardCopyOption.ATOMIC_MOVE);
                    Files.move(then, now, StandardCopyOption.ATOMIC_MOVE);
                }
                DeviceBuild.clearTree(before);
                Files.move(kept, before, StandardCopyOption.ATOMIC_MOVE);
            } catch (IOException e) {
                recover(context);
                throw e;
            }
            // (The saves are what counts: controls that can't be put in place don't undo them.)
            if (Files.exists(staged.resolve(CONTROLS))) try {
                Files.move(staged.resolve(CONTROLS), TouchEditor.file(context).toPath(), StandardCopyOption.REPLACE_EXISTING);
            } catch (IOException e) {
                android.util.Log.w("QilinSaves", "Cannot restore the on-screen controls' places", e);
            }
        } finally {
            DeviceBuild.clearTree(staged);
        }
    }
}
