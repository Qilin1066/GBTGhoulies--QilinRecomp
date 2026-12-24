package io.github.qilin1066.ghoulies;

import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayDeque;
import java.util.List;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;

// Files that another app gives (a cloud's folder, a drive's). Nothing ends a call to an app that
// doesn't answer, nor a read of what it never sends: they are made on a thread of their own, which
// is waited for until the work is stopped, and then left with whatever it had open. The work's own
// files are never touched there, so the next work can begin while it still hangs.
// Nothing of Android's is used, so tools/tests/android_check.py runs it on a computer.
final class Outside implements Closeable {
    private final ExecutorService thread = Executors.newSingleThreadExecutor(work -> {
        Thread made = new Thread(work, "qilin-outside");
        made.setDaemon(true);
        return made;
    });
    private final ArrayDeque<Closeable> open = new ArrayDeque<>();  // that thread's alone; the last one first
    private boolean left;                                           // the work's thread's

    <T> T ask(Callable<T> what) throws IOException {
        if (left) throw new InterruptedIOException("stopped");
        Future<T> answer = thread.submit(what);
        try {
            return answer.get();
        } catch (InterruptedException e) {
            left = true;
            answer.cancel(true);
            throw new InterruptedIOException("stopped");
        } catch (ExecutionException e) {
            Throwable why = e.getCause();
            if (why instanceof IOException) throw (IOException) why;
            if (why instanceof RuntimeException) throw (RuntimeException) why;
            if (why instanceof Error) throw (Error) why;
            throw new IOException(why);
        }
    }

    // Done there when it can be, and not waited for; what goes wrong in it is nobody's concern.
    private void later(Callable<?> what) { thread.submit(what); }

    interface Step { void run() throws IOException; }

    // A file made by `makes` (whole, the app's own) written over another app's, which may hold something already: the
    // player's last backup. Opened for writing it is empty at once, so what it held is kept in `before` until this is
    // through, and put back if it fails or is stopped. One that was new and empty is deleted then: half a file would be
    // taken for a whole one. One that can't be read is left as it is.
    void replace(File before, File whole, Step makes, Callable<InputStream> held, Callable<OutputStream> opened,
                 Callable<?> deletes) throws IOException {
        long had = -1;  // bytes; -1: it can't be read
        boolean begun = false, done = false;
        try {
            try (InputStream old = input(held)) {
                had = Files.copy(old, before.toPath(), StandardCopyOption.REPLACE_EXISTING);
            } catch (IOException | RuntimeException e) {
                if (left || Trouble.of(e) == Trouble.ROOM) throw e;
            }
            makes.run();
            begun = true;
            try (OutputStream to = output(opened)) {
                Files.copy(whole.toPath(), to);
            }
            done = true;
        } finally {
            boolean failed = !done, putBack = failed && begun && had > 0, isNew = had == 0;
            whole.delete();
            later(() -> {
                shutAll();
                try {
                    if (failed && isNew) deletes.call();
                    else if (putBack) try (OutputStream to = opened.call()) {
                        Files.copy(before.toPath(), to);
                    }
                } finally {
                    before.delete();
                }
                return null;
            });
        }
    }

    // Within ask: closed at the end, if not before.
    <T extends Closeable> T keep(T file) {
        open.push(file);
        return file;
    }

    private Void shut(Closeable file) throws IOException {
        open.remove(file);
        file.close();
        return null;
    }

    private Void shutAll() {
        while (!open.isEmpty()) try {
            open.pop().close();
        } catch (IOException | RuntimeException e) {
            // The others still are.
        }
        return null;
    }

    DiscSource source(Callable<DiscSource> opened) throws IOException {
        DiscSource from = ask(opened);
        return new DiscSource() {
            @Override public List<Entry> entries() throws IOException { return ask(from::entries); }

            @Override public InputStream open(Entry file) throws IOException { return input(() -> from.open(file)); }
        };
    }

    InputStream input(Callable<InputStream> opened) throws IOException {
        InputStream from = ask(() -> keep(opened.call()));
        return new InputStream() {
            @Override public int read() throws IOException { return ask(() -> from.read()); }

            @Override public int read(byte[] into, int offset, int length) throws IOException {
                return ask(() -> from.read(into, offset, length));
            }

            @Override public void close() { later(() -> shut(from)); }
        };
    }

    OutputStream output(Callable<OutputStream> opened) throws IOException {
        OutputStream to = ask(() -> keep(opened.call()));
        return new OutputStream() {
            @Override public void write(int one) throws IOException { write(new byte[] { (byte) one }, 0, 1); }

            @Override public void write(byte[] from, int offset, int length) throws IOException {
                ask(() -> {
                    to.write(from, offset, length);
                    return null;
                });
            }

            @Override public void flush() throws IOException {
                ask(() -> {
                    to.flush();
                    return null;
                });
            }

            // Waited for: a full storage may be said only here.
            @Override public void close() throws IOException { ask(() -> shut(to)); }
        };
    }

    @Override public void close() {
        later(this::shutAll);
        thread.shutdown();
    }
}
