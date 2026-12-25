package io.github.qilin1066.ghoulies;

import android.app.ActivityManager;
import android.content.Context;
import android.os.PowerManager;
import android.os.storage.StorageManager;
import android.os.storage.StorageVolume;
import android.os.SystemClock;
import android.util.Log;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.FileVisitResult;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.UUID;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.locks.ReentrantLock;
import java.util.stream.Collectors;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

final class DeviceBuild {
    // The CPU the app's libraries were installed for: ARM64 on a phone, x86_64 in CI's emulator
    // (the self-test APK). Everything the build compiles and links is for that CPU.
    private static final boolean X86_64 = System.getProperty("os.arch", "").contains("x86_64");
    private static final String TRIPLE = X86_64 ? "x86_64-linux-android" : "aarch64-linux-android";
    private static final String PLATFORM = TRIPLE + "33";

    private DeviceBuild() {}

    static File tool(Context context, String name) {
        return new File(context.getApplicationInfo().nativeLibraryDir, "lib" + name + ".so");
    }

    static boolean installed(Context context) { return context.getPackageName().endsWith(".device"); }

    static File log(Context context) { return new File(context.getFilesDir(), "device-build.log"); }

    private static Path work(Context context) {
        return context.getDir("recompile", Context.MODE_PRIVATE).toPath();
    }

    static File library(Context context) { return work(context).resolve("libmain.so").toFile(); }

    private static String kitId(Context context) {
        File apk = new File(context.getApplicationInfo().sourceDir);
        return apk.getPath() + ":" + apk.length() + ":" + apk.lastModified();
    }

    private static String inputId(Context context) throws IOException {
        String selection = imageSelection(context);
        String apk = kitId(context);
        File disc = DeviceRecipe.identityFile(context);
        // Each copy has an id of its own, which it keeps when it is moved. (Not its file's time: a
        // card's file system keeps that in local time, and a journey would ask for a new build.)
        if (!selection.isEmpty()) return apk + ":" + copyId(selection) + ":" + disc.length();
        return apk + ":" + disc.length() + ":" + disc.lastModified();
    }

    private static String readText(Path file) throws IOException {
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
    }

    private static void writeText(Path file, String contents) throws IOException {
        Files.write(file, contents.getBytes(StandardCharsets.UTF_8));
    }

    // What `complete` says: what the library was made from, and its size. One cut short (the battery ended just after
    // the build) counted as built, and the game ended as it started.
    private static String receipt(String input, File library) { return input + ":" + library.length(); }

    static boolean ready(Context context) {
        if (!installed(context)) return true;
        try {
            File built = library(context);
            return DeviceRecipe.identityFile(context).exists() && built.isFile() && built.length() > 0 &&
                   readText(work(context).resolve("complete")).equals(receipt(inputId(context), built));
        } catch (IOException e) {
            return false;
        }
    }

    enum State { NO_DISC, CARD_OUT, IMAGE_GONE, NOT_BUILT, UNFINISHED, UPDATED, READY }

    // What there is to play or build: UNFINISHED after a build that was stopped or ended with the
    // app (it goes on from the files it had compiled), UPDATED when the app is newer than the game,
    // CARD_OUT while the storage the disc was copied to isn't there, IMAGE_GONE while the image it is
    // played from isn't (it can be built without, but not played).
    static State state(Context context) {
        if (!DeviceRecipe.identityFile(context).isFile()) return cardOut(context) ? State.CARD_OUT : State.NO_DISC;
        if (ready(context)) return PlayedImage.missing(context, DeviceRecipe.input(context)) ? State.IMAGE_GONE : State.READY;
        if (Files.exists(work(context).resolve("unfinished"))) return State.UNFINISHED;
        return library(context).isFile() ? State.UPDATED : State.NOT_BUILT;
    }

    private static boolean cardOut(Context context) {
        try {
            File folder = selectedFolder(imageSelection(context));
            return folder != null && !folder.isDirectory();
        } catch (IOException e) {
            return false;
        }
    }

    // What can still be written to a folder's storage, with what Android would clear for it (on the
    // device's own: a card has nothing of that).
    static long freeBytes(Context context, File folder) {
        StorageManager storage = context.getSystemService(StorageManager.class);
        StorageVolume volume = storage.getStorageVolume(folder);
        if (volume != null && volume.isRemovable()) return folder.getUsableSpace();
        try {
            return storage.getAllocatableBytes(storage.getUuidForPath(folder));
        } catch (IOException e) {
            return folder.getUsableSpace();
        }
    }

    // The same for a new disc and, on the device's own storage, the build that follows: said before
    // gigabytes are copied, not after. A copy there is already goes only once the new one is whole.
    static void makeRoomFor(Context context, File target, long needed, boolean build) throws IOException {
        long building = build ? buildRoom(work(context).resolve("kit")) : 0;
        boolean elsewhere = onCard(context, target);
        try {
            if (elsewhere && building > 0) makeRoom(context, context.getFilesDir(), building);
            makeRoom(context, target, elsewhere ? needed : needed + building);
        } catch (IOException e) {
            long old = treeBytes(DeviceRecipe.input(context).toPath());
            if (old < 256L << 20) throw e;
            throw new IOException(e.getMessage() + "\n\n" + context.getString(R.string.old_copy_room, DiscImport.megabytes(old)), e);
        }
    }

    // On a card or a stick: the build goes to the device's own storage.
    static boolean onCard(Context context, File target) {
        StorageVolume volume = context.getSystemService(StorageManager.class).getStorageVolume(target);
        return volume != null && volume.isRemovable();
    }

    private static long buildRoom(Path kit) { return BUILD_ROOM + (kitComplete(kit) ? 0 : KIT_ROOM); }

    // What a first build and a copy of the disc need, for the first screen.
    static long roomToBuild(Context context) { return buildRoom(work(context).resolve("kit")); }

    // Room for `needed` bytes in a folder's storage, other apps' caches cleared for it where it takes
    // that: Android counts them as free but clears them only when asked. Says so when there isn't.
    static void makeRoom(Context context, File folder, long needed) throws IOException {
        long free = freeBytes(context, folder);
        if (free >= needed) {
            if (folder.getUsableSpace() >= needed) return;
            StorageManager storage = context.getSystemService(StorageManager.class);
            try {
                storage.allocateBytes(storage.getUuidForPath(folder), needed);
                return;
            } catch (IOException e) {
                free = folder.getUsableSpace();
                if (free >= needed) return;
            }
        }
        throw new IOException(context.getString(R.string.no_room, DiscImport.megabytes(needed), DiscImport.megabytes(free),
            storageName(context, folder)));
    }

    // As Android's settings call it. (The app's private folders are in no volume: the device's own.)
    private static String storageName(Context context, File folder) {
        StorageManager storage = context.getSystemService(StorageManager.class);
        StorageVolume volume = storage.getStorageVolume(folder);
        return (volume != null ? volume : storage.getPrimaryStorageVolume()).getDescription(context);
    }

    // A failure in words that say what to do, where it is one the player can do something about.
    static Exception explained(Context context, Exception error) {
        switch (Trouble.of(error)) {
        case ROOM: return new IOException(context.getString(R.string.storage_full), error);
        case GONE: return new IOException(context.getString(R.string.storage_gone), error);
        default: return error;
        }
    }

    private static boolean kitComplete(Path kit) {
        return presentFile(kit.resolve("runtime.a")) && presentFile(kit.resolve("toolchain-id")) && presentFile(kit.resolve("builtins.a")) &&
               presentFile(kit.resolve("sysroot/usr/lib").resolve(TRIPLE).resolve("33/crtbegin_so.o")) &&
               Files.isDirectory(kit.resolve("sysroot/usr/include/c++/v1")) &&
               Files.isDirectory(kit.resolve("clang/include")) && Files.isDirectory(kit.resolve("include"));
    }

    private static boolean presentFile(Path path) {
        File file = path.toFile();
        return file.isFile() && file.length() > 0;
    }

    private static void unpack(Context context, Path kit) throws IOException, InterruptedException {
        Path marker = kit.resolve("apk-version");
        String version = kitId(context);
        if (presentFile(marker) && readText(marker).equals(version) && kitComplete(kit)) return;
        // An interrupted extraction or an APK update can leave files the new kit no longer supplies.
        clearTree(kit);
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(
                context.getAssets().open("device-kit.zip")))) {
            for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                if (Thread.interrupted()) throw new InterruptedException();
                Path output = kit.resolve(entry.getName()).normalize();
                if (!output.startsWith(kit) || output.equals(marker) || output.equals(kit))
                    throw new IOException("Invalid path in the compiler kit");
                if (entry.isDirectory()) Files.createDirectories(output);
                else {
                    Files.createDirectories(output.getParent());
                    Files.copy(zip, output, StandardCopyOption.REPLACE_EXISTING);
                    if (Files.size(output) >= 1 << 20) toStorage(output);  // (a small one that is spoilt stops the compiler: buildLocked)
                }
            }
        }
        if (!kitComplete(kit)) throw new IOException("The compiler kit is incomplete. Reinstall the app.");
        writeText(marker, version);
    }

    // Everything in a copy of the disc, a file or a folder.
    private static void allToStorage(Path root) throws IOException {
        List<Path> files;
        try (Stream<Path> all = Files.walk(root)) {
            files = all.filter(Files::isRegularFile).collect(Collectors.toList());
        }
        for (Path file : files) toStorage(file);
    }

    // A program that ran and said no, not one that memory or room ran out for.
    private static final class StepFailed extends IOException {
        StepFailed(String message) { super(message); }
    }

    // One the system ended, which it does when memory runs out.
    private static final class KilledException extends IOException {
        KilledException(String message) { super(message); }
    }

    interface Before { void run() throws IOException; }

    private static final int PAUSE = Integer.getInteger("qilin.pause", 5000);  // (shorter in tools/tests/android)

    // `run` for a step a build can't do without: one Android ended is started again a little later, twice at most.
    // `before` clears what the one before had begun to write.
    static void runAgain(Context context, Path directory, String stage, List<String> args, Before before)
            throws IOException, InterruptedException {
        for (int left = 2;; --left) {
            before.run();
            try {
                run(context, directory, stage, args);
                return;
            } catch (KilledException e) {
                if (left == 0) throw e;
                Files.write(log(context).toPath(), (stage + ": ended by Android; again\n").getBytes(StandardCharsets.UTF_8), StandardOpenOption.APPEND);
                Thread.sleep(PAUSE);
            }
        }
    }

    // An empty folder for a program to write to.
    static void emptyFolder(Path folder) throws IOException {
        clearTree(folder);
        Files.createDirectories(folder);
    }

    static void run(Context context, Path directory, String stage, List<String> args)
            throws IOException, InterruptedException {
        // The self-test APK runs each program under its tracer (selftest-trace.c): a call the system
        // call filter refuses is named in the log.
        File tracer = tool(context, "qilin_trace");
        if (BuildConfig.DEBUG && tracer.exists()) {
            List<String> traced = new ArrayList<>(args);
            traced.add(0, tracer.getPath());
            args = traced;
        }
        ProcessBuilder process = new ProcessBuilder(args);
        process.directory(directory.toFile());
        process.environment().put("TMPDIR", directory.toString());
        // An app has no home folder; zig's compiler wants one, and its caches, somewhere it can write.
        String home = context.getFilesDir().getPath();
        process.environment().put("HOME", home);
        process.environment().put("ZIG_GLOBAL_CACHE_DIR", home + "/zig-cache");
        process.environment().put("ZIG_LOCAL_CACHE_DIR", home + "/zig-cache");
        process.redirectErrorStream(true);
        process.redirectOutput(ProcessBuilder.Redirect.appendTo(log(context)));
        Files.write(log(context).toPath(), ("\n" + stage + "\n").getBytes(StandardCharsets.UTF_8),
            StandardOpenOption.CREATE, StandardOpenOption.APPEND);
        Process child;
        try {
            child = process.start();
        } catch (IOException e) {
            throw new IOException(stage + " could not start: " + e.getMessage(), e);
        }
        try {
            int code = child.waitFor();
            if (code == 0) return;
            if (code == 137) throw new KilledException(context.getString(R.string.memory_out));
            if (context.getFilesDir().getUsableSpace() < 32 << 20) throw new IOException(context.getString(R.string.storage_full));
            throw new StepFailed(context.getString(R.string.step_failed, stage, code));
        } catch (InterruptedException e) {
            child.destroyForcibly();
            // Keep the job directory and lock until the native process has actually stopped.
            for (;;) {
                try {
                    child.waitFor();
                    break;
                } catch (InterruptedException repeated) {
                    e.addSuppressed(repeated);
                }
            }
            Thread.currentThread().interrupt();
            throw e;
        }
    }

    static void checkDisc(Context context, File disc) throws IOException, InterruptedException {
        DeviceRecipe.checkDisc(context, work(context), disc);
    }

    private static final ReentrantLock IN_USE = new ReentrantLock();

    interface LockedOperation {
        void run() throws IOException, InterruptedException;
    }

    private static void withBuildLock(Context context, LockedOperation operation) throws IOException, InterruptedException {
        Path root = work(context);
        IN_USE.lockInterruptibly();  // this app's own (tidy): waited for
        try (FileChannel channel = FileChannel.open(root.resolve("build.lock"),
                StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             FileLock lock = channel.tryLock()) {
            if (lock == null) throw new IOException("A build or game import is already running.");
            operation.run();
        } catch (OverlappingFileLockException e) {
            throw new IOException("A build or game import is already running.", e);
        } finally {
            IN_USE.unlock();
        }
    }

    // Which copy of the disc is played: its place of two, its id, and the folder it is in where that
    // isn't the usual one (another storage's).
    private static String imageSelection(Context context) throws IOException {
        try {
            String selection = readText(work(context).resolve("image-selection"));
            if (!selection.matches("[01]:[0-9a-f-]{36}(:/.+)?")) throw new IOException("Invalid imported game selection.");
            return selection;
        } catch (NoSuchFileException e) {
            return "";  // An image installed before imports used two destinations.
        }
    }

    private static String copyId(String selection) { return selection.substring(2, 38); }

    private static File selectedFolder(String selection) {
        return selection.length() > 39 ? new File(selection.substring(39)) : null;
    }

    private static Path imagePath(File original, String selection) {
        File folder = selectedFolder(selection);
        Path primary = folder == null ? original.toPath() : folder.toPath().resolve(original.getName());
        return selection.startsWith("1:") ? primary.resolveSibling(".qilin-alternate").resolve(primary.getFileName()) : primary;
    }

    static File importedImage(Context context, File original) {
        try {
            return imagePath(original, imageSelection(context)).toFile();
        } catch (IOException e) {
            Log.w("QilinImport", "Cannot read the imported game selection", e);
            return work(context).resolve("unavailable-image").toFile();
        }
    }

    interface ImportCopy {
        void copy(File temporary) throws IOException, InterruptedException;
    }

    // `folder`: where the copy goes, null for the usual place. `moved`: it is the copy there is, which
    // what was built from it still fits.
    static void importImage(Context context, File original, File folder, boolean moved, String stagingName, ImportCopy copy)
            throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(context, () -> {
            String selection = imageSelection(context);
            Path active = imagePath(original, selection);
            String nextSelection = (selection.startsWith("1:") ? "0:" : "1:") +
                (moved && !selection.isEmpty() ? copyId(selection) : UUID.randomUUID().toString()) + (folder == null ? "" : ":" + folder);
            Path next = imagePath(original, nextSelection);
            Path staged = next.resolveSibling(stagingName);
            Path receipt = root.resolve("image-selection.pending");
            Files.createDirectories(next.getParent());
            clearTree(staged);
            clearTree(next);

            boolean copied = false;
            try {
                copy.copy(staged.toFile());
                if (!Files.isDirectory(staged) && !presentFile(staged))
                    throw new IOException("The game copy is empty or missing.");
                allToStorage(staged);
                Files.move(staged, next, StandardCopyOption.ATOMIC_MOVE);
                copied = true;
                writeText(receipt, nextSelection);
                toStorage(receipt);
                Files.move(receipt, root.resolve("image-selection"), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (IOException | InterruptedException | RuntimeException error) {
                discardFailedImport(staged, error);
                discardFailedImport(receipt, error);
                if (copied) discardFailedImport(next, error);
                throw error;
            }
            try {
                if (!moved) Files.deleteIfExists(root.resolve("unfinished"));  // (that was the other copy's build)
                clearTree(active);
            } catch (IOException e) {
                Log.w("QilinImport", "Cannot remove the previous game copy", e);
            }
        });
    }

    // What an app ended in the middle of its work left: a half-made copy of the disc (gigabytes),
    // the copy a finished import replaced, a build's folder. Quietly nothing when work is going on.
    static void tidy(Context context, File original, String stagingName) {
        try {
            withBuildLock(context, () -> {
                Path root = work(context);
                String selection = imageSelection(context);
                Path active = imagePath(original, selection);
                Set<File> places = new HashSet<>(List.of(original));  // on every storage there is
                for (File folder : context.getExternalFilesDirs(null))
                    if (folder != null) places.add(new File(folder, original.getName()));
                for (File place : places) {
                    for (String slot : new String[] { "0:", "1:" }) {
                        Path copy = imagePath(place, slot);
                        clearTree(copy.resolveSibling(stagingName));
                        // (Nothing imported yet: a "disc" beside the app's own folders is one the player put there.)
                        if (!copy.equals(active) && !(selection.isEmpty() && slot.equals("0:"))) clearTree(copy);
                    }
                }
                clearTree(root.resolve("job"));
            });
        } catch (IOException e) {
            Log.w("QilinBuild", "Cannot tidy up", e);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    static long treeBytes(Path root) throws IOException {
        long[] total = { 0 };
        if (Files.exists(root)) Files.walkFileTree(root, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) {
                total[0] += attributes.size();
                return FileVisitResult.CONTINUE;
            }
        });
        return total[0];
    }

    // The compiler's unpacked files and the compiled ones: only the next build needs them, and
    // makes them again.
    static long spareBytes(Context context) throws IOException {
        return treeBytes(work(context).resolve("kit")) + treeBytes(work(context).resolve("objects"));
    }

    static void freeSpare(Context context) throws IOException, InterruptedException {
        withBuildLock(context, () -> {
            clearTree(work(context).resolve("kit"));
            clearTree(work(context).resolve("objects"));
        });
    }

    static void removeDisc(Context context, File original) throws IOException, InterruptedException {
        withBuildLock(context, () -> clearTree(imagePath(original, imageSelection(context))));
    }

    private static void discardFailedImport(Path file, Exception failure) {
        try {
            clearTree(file);
        } catch (IOException error) {
            failure.addSuppressed(error);
        }
    }

    static void build(Context context, Job.Progress progress) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(context, () -> {
            if (!ready(context)) buildLocked(context, root, progress);
        });
    }

    static void clearTree(Path root) throws IOException {
        if (Files.notExists(root, LinkOption.NOFOLLOW_LINKS)) return;
        Files.walkFileTree(root, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                Files.delete(file);
                return FileVisitResult.CONTINUE;
            }

            @Override public FileVisitResult postVisitDirectory(Path directory, IOException error) throws IOException {
                if (error != null) throw error;
                Files.delete(directory);
                return FileVisitResult.CONTINUE;
            }
        });
    }

    private static final class BuildJob implements AutoCloseable {
        private final Path stage;

        BuildJob(Path stage) throws IOException {
            clearTree(stage);
            this.stage = Files.createDirectory(stage);
        }

        @Override public void close() throws IOException {
            clearTree(stage);
        }
    }

    // How many compilers may run now, `running` of them already: half the processor's cores and at
    // most four, no more than the memory free now holds at 512 MB each (the largest files take about
    // 100 to 200), one when the device is hot, none while it is about to shut itself down (then each waits, five minutes at most).
    private static int allowedJobs(Context context, int most, int running) {
        int heat = context.getSystemService(PowerManager.class).getCurrentThermalStatus();
        if (heat >= PowerManager.THERMAL_STATUS_CRITICAL) return 0;
        if (heat >= PowerManager.THERMAL_STATUS_SEVERE) return 1;
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        context.getSystemService(ActivityManager.class).getMemoryInfo(memory);
        long room = running + ((memory.availMem - memory.threshold) >> 29);
        return (int) Math.max(1, Math.min(room, most));
    }

    // One source to compile, and the object it makes, kept under a name made from all that went
    // into it: the source, the headers, the flags and the compiler. A build that was stopped goes
    // on where it was, and an app update compiles only the files it changed.
    private static final class Unit {
        final List<String> command;
        final Path object, kept;
        final long size;

        Unit(List<String> command, Path object, Path kept, long size) {
            this.command = command;
            this.object = object;
            this.kept = kept;
            this.size = size;
        }
    }

    private static MessageDigest sha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);  // every Android has it
        }
    }

    private static String hex(byte[] bytes) {
        StringBuilder text = new StringBuilder();
        for (byte b : bytes) text.append(Character.forDigit(b >> 4 & 15, 16)).append(Character.forDigit(b & 15, 16));
        return text.toString();
    }

    private static void addHeaders(MessageDigest digest, Path folder) throws IOException {
        List<Path> headers;
        try (Stream<Path> files = Files.walk(folder)) {
            headers = files.filter(file -> file.toString().endsWith(".hpp")).sorted().collect(Collectors.toList());
        }
        for (Path header : headers) {
            byte[] contents = Files.readAllBytes(header);
            digest.update((folder.relativize(header) + ":" + contents.length + "\n").getBytes(StandardCharsets.UTF_8));
            digest.update(contents);
        }
    }

    // On the storage itself before it gets its name: a phone that switches off leaves no half file.
    private static void toStorage(Path file) throws IOException {
        try (FileChannel written = FileChannel.open(file, StandardOpenOption.WRITE)) {
            written.force(true);
        }
    }

    private static void compileUnit(Context context, Path stage, Unit unit) throws IOException, InterruptedException {
        run(context, stage, "Native compilation", unit.command);
        toStorage(unit.object);
        Files.move(unit.object, unit.kept, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
    }

    // The compiling itself, shared by its threads: how many run, and how far it is by the size of
    // the sources done, which is also what the time left is reckoned from.
    private static final class Compiling {
        private final Context context;
        private final Job.Progress progress;
        private final int files, most;
        private final long bytes, already, started = SystemClock.elapsedRealtime();
        private int done, running;
        private long doneBytes;

        Compiling(Context context, Job.Progress progress, List<Unit> all, List<Unit> left, int most) {
            this.context = context;
            this.progress = progress;
            this.most = most;
            files = all.size();
            done = files - left.size();
            bytes = Math.max(1, all.stream().mapToLong(unit -> unit.size).sum());
            already = doneBytes = bytes - left.stream().mapToLong(unit -> unit.size).sum();
            say();
        }

        // Between FIRST and LAST percent of the whole build.
        private void say() {
            String text = context.getString(R.string.compiling, done, files);
            long spent = SystemClock.elapsedRealtime() - started, made = doneBytes - already;
            if (made > 0 && spent > 60_000) {
                long minutes = Math.max(1, Math.round((double) spent / made * (bytes - doneBytes) / 60_000));
                text += " · " + context.getResources().getQuantityString(R.plurals.minutes_left, (int) minutes, (int) minutes);
            }
            progress.show(text, FIRST + (int) (doneBytes * (LAST - FIRST) / bytes));
        }

        synchronized void begin() throws InterruptedException {
            long giveUp = SystemClock.elapsedRealtime() + 5 * 60_000;
            boolean waiting = false;
            for (int allowed; running >= (allowed = allowedJobs(context, most, running)); wait(1000)) {
                if (allowed > 0) continue;
                if (running == 0 && SystemClock.elapsedRealtime() > giveUp) break;
                if (!waiting) progress.show(context.getString(R.string.cooling), FIRST + (int) (doneBytes * (LAST - FIRST) / bytes));
                waiting = true;
            }
            ++running;
            if (waiting) say();
        }

        synchronized void end(Unit unit, boolean compiled) {
            --running;
            if (compiled) {
                ++done;
                doneBytes += unit.size;
                say();
            }
            notifyAll();
        }

        void compile(Path stage, Unit unit) throws IOException, InterruptedException {
            boolean compiled = false;
            begin();
            try {
                compileUnit(context, stage, unit);
                compiled = true;
            } finally {
                end(unit, compiled);
            }
        }
    }

    private static final int FIRST = 5, LAST = 97;  // the compiling's part of the build, in percent

    private static void compileAll(Context context, Path stage, List<Unit> all, Job.Progress progress)
            throws IOException, InterruptedException {
        List<Unit> left = new ArrayList<>();
        for (Unit unit : all) if (!presentFile(unit.kept)) left.add(unit);
        // The largest first, so that no thread is left alone with one at the end.
        left.sort((a, b) -> Long.compare(b.size, a.size));
        int most = Math.max(1, Math.min(4, Runtime.getRuntime().availableProcessors() / 2));
        Compiling compiling = new Compiling(context, progress, all, left, most);
        ConcurrentLinkedQueue<Unit> failed = new ConcurrentLinkedQueue<>();
        if (most < 2 || left.size() < 2) failed.addAll(left);
        else {
            ExecutorService pool = Executors.newFixedThreadPool(most);
            try {
                for (Unit unit : left) pool.execute(() -> {
                    try {
                        compiling.compile(stage, unit);
                    } catch (IOException e) {
                        failed.add(unit);
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();  // the build was stopped
                    }
                });
                pool.shutdown();
                while (!pool.awaitTermination(1, TimeUnit.HOURS)) {}
            } catch (InterruptedException e) {
                // The stage folder stays until every compiler has stopped (run waits for its own).
                pool.shutdownNow();
                for (;;) {
                    try {
                        if (pool.awaitTermination(1, TimeUnit.HOURS)) break;
                    } catch (InterruptedException repeated) {
                        e.addSuppressed(repeated);
                    }
                }
                Thread.currentThread().interrupt();
                throw e;
            }
        }
        // One at a time: all of them on a small device, else those that failed side by side (the
        // system ends a compiler when memory runs out). One that fails here fails the build.
        for (Unit unit : failed) compiling.compile(stage, unit);
    }

    // The sources compiled and linked with the runtime into libmain.so in the stage folder: the same
    // steps for the game's generated code and for the self-test.
    private static Path compileAndLink(Context context, Path kit, Path stage, Path generated, List<Path> sources,
            Job.Progress progress) throws IOException, InterruptedException {
        String clang = tool(context, "qilin_clang").getPath();
        Path include = kit.resolve("sysroot/usr/include");
        List<String> flags = new ArrayList<>(List.of("--target=" + PLATFORM,
            "-std=c++23", "-O2", "-DNDEBUG", "-fPIC", "-ffp-contract=off", "-w", "-nostdinc",
            "-isystem", include.resolve("c++/v1").toString(),
            "-isystem", kit.resolve("clang/include").toString(),
            "-isystem", include.resolve(TRIPLE).toString(), "-isystem", include.toString(),
            "-I", kit.resolve("include").toString(), "-I", generated.toString()));
        flags.addAll(DeviceRecipe.compilerFlags());
        Path cache = Files.createDirectories(work(context).resolve("objects"));
        MessageDigest common = sha256();
        // toolchain-id (package-android.py): the compiler and the system's and C++ library's headers.
        common.update((readText(kit.resolve("toolchain-id")) + "\n" + flags + "\n").getBytes(StandardCharsets.UTF_8));
        addHeaders(common, kit.resolve("include"));
        addHeaders(common, generated);
        byte[] shared = common.digest();
        List<Unit> units = new ArrayList<>();
        Set<String> used = new HashSet<>();
        for (int i = 0; i < sources.size(); ++i) {
            Path source = sources.get(i);
            Path object = stage.resolve("chunk-" + i + ".o");
            List<String> compile = new ArrayList<>(List.of(clang, "clang"));
            compile.addAll(flags);
            compile.addAll(List.of("-c", source.toString(), "-o", object.toString()));
            MessageDigest digest = sha256();
            digest.update(shared);
            digest.update(Files.readAllBytes(source));
            String name = hex(digest.digest()) + ".o";
            used.add(name);
            units.add(new Unit(compile, object, cache.resolve(name), Files.size(source)));
        }
        compileAll(context, stage, units, progress);
        progress.show(context.getString(R.string.linking), LAST);
        Path abiLib = kit.resolve("sysroot/usr/lib").resolve(TRIPLE);
        Path apiLib = abiLib.resolve("33");
        Path output = stage.resolve("libmain.so");
        List<String> link = new ArrayList<>(List.of(clang, "ld.lld", "-m", X86_64 ? "elf_x86_64" : "aarch64linux",
            "-shared", "--no-undefined", "--eh-frame-hdr"));
        if (!X86_64) link.add("--fix-cortex-a53-843419");
        link.addAll(List.of("-z", "now", "-z", "relro", "-z", "max-page-size=16384", "-soname", "libmain.so",
            "-o", output.toString(), apiLib.resolve("crtbegin_so.o").toString()));
        for (Unit unit : units) link.add(unit.kept.toString());
        link.addAll(List.of("--whole-archive", kit.resolve("runtime.a").toString(),
            "--no-whole-archive", "-L" + apiLib, "-L" + abiLib,
            "-landroid", "-llog", "-lOpenSLES", "--start-group", "-l:libc++_static.a",
            "-l:libc++abi.a", "-l:libunwind.a", kit.resolve("builtins.a").toString(),
            "--end-group", "-ldl", "-lm", "-lc", apiLib.resolve("crtend_so.o").toString()));
        // A kept object that is damaged after all would fail every build from now on: linking that
        // fails twice running starts from nothing. (Not one that ran out of memory or room: they are good.)
        Path failedBefore = work(context).resolve("link-failed");
        try {
            runAgain(context, stage, "Native linker", link, () -> Files.deleteIfExists(output));
        } catch (StepFailed e) {
            if (Files.deleteIfExists(failedBefore)) clearTree(cache);
            else writeText(failedBefore, "");
            throw e;
        }
        Files.deleteIfExists(failedBefore);
        // What an earlier version of the app or another disc compiled.
        List<Path> old;
        try (Stream<Path> files = Files.list(cache)) {
            old = files.filter(file -> !used.contains(file.getFileName().toString())).collect(Collectors.toList());
        }
        for (Path file : old) Files.delete(file);
        return output;
    }

    // The toolchain on this device, end to end, on a program that isn't the game: the recompiler and
    // the compiler started from this app's process (Android's system call filter applies to it, not
    // to a debugging shell's), then the kit's stand-in for the generated code (link_check.cpp, which
    // CI also links) compiled and linked with the runtime as a build does it. CI runs it in an
    // emulator (a debug APK, LauncherActivity's qilin.selftest extra); no game data is needed.
    static void selfTest(Context context, Job.Progress progress) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(context, () -> {
            writeText(log(context).toPath(), "Self-test\n");
            Path kit = root.resolve("kit");
            unpack(context, kit);
            try (BuildJob job = new BuildJob(root.resolve("selftest"))) {
                run(context, job.stage, "Self-test compiler version", List.of(tool(context, "qilin_clang").getPath(), "version"));
                run(context, job.stage, "Self-test recompiler version", List.of(tool(context, "qilin_lift").getPath(), "--version"));
                Path generated = Files.createDirectory(job.stage.resolve("generated"));
                Path source = generated.resolve("link_check.cpp");
                Files.copy(kit.resolve("selftest/link_check.cpp"), source);
                Path output = compileAndLink(context, kit, job.stage, generated, List.of(source), progress);
                if (Files.size(output) == 0) throw new IOException("The self-test linked an empty library.");
                // Again, as a build that goes on after it was stopped: from the object kept.
                compileAndLink(context, kit, job.stage, generated, List.of(source), progress);
                long compiled = readLog(context).stream().filter("Native compilation"::equals).count();
                if (compiled != 1) throw new IOException("The self-test compiled its file " + compiled + " times, not once.");
            }
        });
    }

    static List<String> readLog(Context context) throws IOException {
        // (A compiler's message may hold bytes that aren't UTF-8, which readAllLines refuses.)
        return List.of(readText(log(context).toPath()).split("\\R"));
    }

    private static final long BUILD_ROOM = 400L << 20, KIT_ROOM = 500L << 20;  // more than each was seen to need

    private static void buildLocked(Context context, Path root, Job.Progress progress)
            throws IOException, InterruptedException {
        Path kit = root.resolve("kit");
        Path done = root.resolve("complete");
        String input = inputId(context);
        writeText(log(context).toPath(), "Preparing the game on this device\n");
        File disc = DeviceRecipe.input(context);
        makeRoom(context, root.toFile(), buildRoom(kit));
        Path unfinished = root.resolve("unfinished");
        writeText(unfinished, "");
        progress.show(context.getString(R.string.checking_disc), 0);
        checkDisc(context, disc);
        progress.show(context.getString(R.string.unpacking), 1);
        unpack(context, kit);
        try (BuildJob job = new BuildJob(root.resolve("job"))) {
            Path stage = job.stage;
            Path generated = Files.createDirectory(stage.resolve("generated"));
            progress.show(context.getString(R.string.recompiling), 3);
            DeviceRecipe.generate(context, disc, kit, stage, generated);
            List<Path> sources;
            try (Stream<Path> entries = Files.walk(generated)) {
                sources = entries.filter(file -> file.toString().endsWith(".cpp")).sorted()
                    .collect(Collectors.toList());
            }
            if (sources.size() < 2) throw new IOException("The recompiler did not generate game code.");
            Path output;
            try {
                output = compileAndLink(context, kit, stage, generated, sources, progress);
            } catch (StepFailed e) {
                // The kit's own files may have been spoilt (the phone switched off just after they were unpacked): anew next time.
                Files.deleteIfExists(kit.resolve("apk-version"));
                throw e;
            }
            if (!input.equals(inputId(context))) throw new IOException("The game image changed during compilation.");
            toStorage(output);  // (before it is read-only)
            if (Files.size(output) == 0 || !output.toFile().setReadOnly())
                throw new IOException("Could not make the game runtime read-only.");
            Path receipt = stage.resolve("complete");
            writeText(receipt, receipt(input, output.toFile()));
            toStorage(receipt);
            Files.deleteIfExists(done);
            Files.move(output, library(context).toPath(), StandardCopyOption.REPLACE_EXISTING,
                StandardCopyOption.ATOMIC_MOVE);
            Files.move(receipt, done, StandardCopyOption.ATOMIC_MOVE);
            Files.deleteIfExists(unfinished);
        }
    }
}
