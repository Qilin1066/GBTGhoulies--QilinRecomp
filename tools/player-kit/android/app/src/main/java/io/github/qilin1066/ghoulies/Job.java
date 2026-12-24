package io.github.qilin1066.ghoulies;

import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.Log;
import java.util.ArrayList;
import java.util.List;

// The one long piece of work the app does at a time: a copy, a build, a backup. It belongs to the
// app's process, not to the screen that started it: the screen may be made again meanwhile (a
// larger font, another language) or left, and finds the work and what became of it here.
final class Job {
    interface Progress {
        // `percent` from 0 to 100, or -1 when it isn't known.
        void show(String text, int percent);

        // The work goes on with another part of it; the texts are as start's.
        void stage(String title, String doneText, String failedTitle);
    }

    interface Task {
        void run(Progress progress) throws Exception;
    }

    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final List<Runnable> WATCHERS = new ArrayList<>();  // called on the main thread
    private static Job current;
    private static String failedTitle, failure;  // the last work's, until a screen has shown it
    // The same in the launcher's choices: Android may end the app before the player comes to look.
    private static final String FAILED_TITLE = "failed-title", FAILURE = "failure";
    private static String finished;  // the last work's doneText, if it ended well
    // What was being done when Android ended the app, kept in the launcher's choices: COPY, BUILD.
    static final String DOING = "doing", COPY = "copy", BUILD = "build";

    volatile String title;
    private volatile String doneText, failedText;
    private final Thread thread;
    private final long started = SystemClock.elapsedRealtime();
    private String text;
    private int percent = -1;
    private boolean stopping;
    private String stopReason;  // null: the player's own wish

    private Job(Context context, String title, String doneText, String failedTitle, Task task) {
        this.title = title;
        this.doneText = doneText;
        failedText = failedTitle;
        text = title;
        Context app = context.getApplicationContext();
        thread = new Thread(() -> run(app, task), "qilin-job");
    }

    // False when something is already running. `doneText` is the notification's when it ends well
    // with the app out of the front; null for none.
    static boolean start(Context context, String title, String doneText, String failedTitle, Task task) {
        synchronized (Job.class) {
            if (current != null) return false;
            failure = finished = null;
            current = new Job(context, title, doneText, failedTitle, task);
        }
        keepFailure(context, null, null);
        try {
            context.startForegroundService(new Intent(context, JobService.class));
        } catch (IllegalStateException | SecurityException e) {
            // Without it the work still runs, as long as Android keeps the app.
            Log.w("QilinJob", "Cannot start the background service", e);
        }
        current().thread.start();
        changed();
        return true;
    }

    private void run(Context app, Task task) {
        PowerManager.WakeLock awake = app.getSystemService(PowerManager.class)
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "qilin:job");
        awake.setReferenceCounted(false);
        String said = null;
        boolean well = false;
        try {
            awake.acquire(6L * 60 * 60 * 1000);
            task.run(new Progress() {
                @Override public void show(String shown, int done) {
                    synchronized (Job.class) {
                        text = shown;
                        percent = done;
                    }
                    changed();
                }

                @Override public void stage(String title, String doneText, String failedTitle) {
                    Job.this.title = title;
                    Job.this.doneText = doneText;
                    failedText = failedTitle;
                    show(title, -1);
                }
            });
            well = true;
        } catch (InterruptedException e) {
            Log.i("QilinJob", title + ": stopped");
        } catch (Exception e) {
            Log.w("QilinJob", title, e);
            Exception told = DeviceBuild.explained(app, e);
            said = told.getMessage() != null ? told.getMessage() : told.toString();
        } finally {
            if (awake.isHeld()) awake.release();
            doing(app, null);
        }
        synchronized (Job.class) {
            failedTitle = failedText;
            failure = well ? null : stopping ? stopReason : said;
            finished = well ? doneText : null;
            if (failure != null) keepFailure(app, failedTitle, failure);
            current = null;
        }
        changed();
    }

    private static void keepFailure(Context context, String title, String text) {
        context.getSharedPreferences("launcher", Context.MODE_PRIVATE).edit()
            .putString(FAILED_TITLE, title).putString(FAILURE, text).commit();
    }

    // Said as a part of the work begins that is worth telling of if the app is ended in it; null: over.
    // Written at once: the end comes without a word.
    static void doing(Context context, String what) {
        context.getSharedPreferences("launcher", Context.MODE_PRIVATE).edit().putString(DOING, what).commit();
    }

    // What was cut short by the app's end, once; null when nothing was.
    static String takeCutShort(Context context) {
        if (current() != null) return null;
        String what = context.getSharedPreferences("launcher", Context.MODE_PRIVATE).getString(DOING, null);
        if (what != null) doing(context, null);
        return what;
    }

    static synchronized Job current() { return current; }

    static synchronized String text() { return current == null ? "" : current.text; }

    static synchronized int percent() { return current == null ? -1 : current.percent; }

    static synchronized boolean stopping() { return current != null && current.stopping; }

    // Begun within the last second: a second tap on the button that began it, which is Stop by now.
    static synchronized boolean justBegun() {
        return current != null && SystemClock.elapsedRealtime() - current.started < 1000;
    }

    // `reason` is told to the player; null when it was their own wish.
    static void stop(String reason) {
        synchronized (Job.class) {
            if (current == null || current.stopping) return;
            current.stopReason = reason;
            current.stopping = true;
            current.thread.interrupt();
        }
        changed();
    }

    static synchronized boolean failed() { return failure != null; }

    static synchronized String finished() { return finished; }

    // The same, for the screen to say once.
    static synchronized String takeFinished() {
        String said = finished;
        finished = null;
        return said;
    }

    // What went wrong, {title, message}, once; null when nothing did. Also before the app was ended.
    static synchronized String[] takeFailure(Context context) {
        SharedPreferences kept = context.getSharedPreferences("launcher", Context.MODE_PRIVATE);
        String[] said = { kept.getString(FAILED_TITLE, null), kept.getString(FAILURE, null) };
        failure = null;
        if (said[1] == null) return null;
        keepFailure(context, null, null);
        return said;
    }

    static void watch(Runnable watcher) { WATCHERS.add(watcher); }

    static void unwatch(Runnable watcher) { WATCHERS.remove(watcher); }

    private static void changed() {
        MAIN.post(() -> {
            for (Runnable watcher : new ArrayList<>(WATCHERS)) watcher.run();
        });
    }
}
