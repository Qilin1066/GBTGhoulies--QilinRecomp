package io.github.qilin1066.ghoulies;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ServiceInfo;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

// Keeps Android from ending the app while a copy or a build runs with another app in front or the
// screen off, and shows how far it is in a notification. The work itself is Job's.
public final class JobService extends Service {
    private static final String STOP = "stop", WORKING = "working", FINISHED = "finished";
    private static final int GO_ON_MOST = 4;  // times a build is taken up again by itself
    private static final int WORK_NOTE = 1, END_NOTE = 2;
    private final Runnable watcher = this::changed;
    private final Runnable late = this::changed;  // what came too soon after the last change, a little later
    private final Handler main = new Handler(Looper.getMainLooper());
    private static boolean running;
    private boolean watching;
    private long shownAt;
    private String shown = "";

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && STOP.equals(intent.getAction())) {
            Job.stop(null);
            if (Job.current() == null) stopSelf();
            return START_NOT_STICKY;
        }
        NotificationManager notes = getSystemService(NotificationManager.class);
        notes.createNotificationChannel(new NotificationChannel(WORKING, getString(R.string.note_working),
            NotificationManager.IMPORTANCE_LOW));
        notes.createNotificationChannel(new NotificationChannel(FINISHED, getString(R.string.note_finished),
            NotificationManager.IMPORTANCE_DEFAULT));
        notes.cancel(END_NOTE);
        // Started again by Android, which had ended the app to make room.
        String cut = intent == null ? Job.takeCutShort(this) : null;
        if (intent == null && Job.current() == null && !Job.BUILD.equals(cut)) {
            if (cut != null) {
                note(getString(R.string.copy_cut_short));
                Job.doing(this, cut);  // said by the app's screen too: the note may be turned off, or wiped away
            }
            stopSelf();
            return START_NOT_STICKY;
        }
        // Always, even if the work has ended since: Android ends an app that asked for a
        // foreground service and didn't show its notification.
        try {
            startForeground(WORK_NOTE, workNote(), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
            running = true;
        } catch (IllegalStateException | SecurityException e) {
            Log.w("QilinJob", "Android refused the foreground service", e);
            if (cut != null) note(getString(R.string.build_cut_short));
            stopSelf();
            return START_NOT_STICKY;
        }
        if (!watching) {
            watching = true;
            Job.watch(watcher);
        }
        if (cut != null) {
            // Not for ever: a device that ends every try is left to the player.
            SharedPreferences choices = getSharedPreferences("launcher", MODE_PRIVATE);
            int again = choices.getInt("gone-on", 0) + 1;
            if (again <= GO_ON_MOST) {
                LauncherActivity.build(this);
                choices.edit().putInt("gone-on", again).apply();
            } else note(getString(R.string.build_cut_short));
        }
        changed();
        return Job.current() != null ? START_STICKY : START_NOT_STICKY;
    }

    static boolean running() { return running; }

    // The app's screen is there, and says what the note about the finished work does.
    static void clearEndNote(Context context) { context.getSystemService(NotificationManager.class).cancel(END_NOTE); }

    @Override public void onDestroy() {
        running = false;
        Job.unwatch(watcher);
        main.removeCallbacks(late);
        super.onDestroy();
    }

    // Android 15 lets such a service run six hours a day. What a build has compiled is kept.
    // The note about it is written here: the service is gone before the work has ended.
    @Override public void onTimeout(int startId, int type) {
        Job.unwatch(watcher);
        main.removeCallbacks(late);
        if (Job.current() != null && !Job.stopping() && !LauncherActivity.inFront()) note(getString(R.string.time_is_up));
        Job.stop(getString(R.string.time_is_up));
        stopSelf();
    }

    private void changed() {
        Job job = Job.current();
        if (job == null) {
            stopForeground(STOP_FOREGROUND_REMOVE);
            if (!LauncherActivity.inFront()) endNote();
            stopSelf();
            return;
        }
        // Android drops notifications that change too often: one a second is enough to read.
        long now = SystemClock.elapsedRealtime();
        main.removeCallbacks(late);
        if (now - shownAt < 1000 && !Job.stopping()) {
            main.postDelayed(late, 1000 - (now - shownAt));
            return;
        }
        String text = Job.stopping() + Job.text() + Job.percent();
        if (text.equals(shown)) return;
        shown = text;
        shownAt = now;
        getSystemService(NotificationManager.class).notify(WORK_NOTE, workNote());
    }

    private PendingIntent openApp() {
        return PendingIntent.getActivity(this, 0, LauncherActivity.openIntent(this), PendingIntent.FLAG_IMMUTABLE);
    }

    private Notification workNote() {
        Job job = Job.current();
        int percent = Job.percent();
        Notification.Builder note = new Notification.Builder(this, WORKING)
            .setSmallIcon(R.drawable.ic_note)
            .setContentTitle(job == null ? getString(R.string.app_name) : job.title)
            .setContentText(Job.stopping() ? getString(R.string.stopping) : Job.text())
            .setContentIntent(openApp())
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE)
            .setProgress(100, Math.max(percent, 0), percent < 0);
        PendingIntent stop = PendingIntent.getService(this, 1, new Intent(this, JobService.class).setAction(STOP),
            PendingIntent.FLAG_IMMUTABLE);
        note.addAction(new Notification.Action.Builder(null, getString(R.string.stop), stop).build());
        return note.build();
    }

    private void endNote() {
        String text = Job.failed() ? getString(R.string.note_failed) : Job.finished();
        if (text != null) note(text);
    }

    private void note(String text) {
        Notification.Builder note = new Notification.Builder(this, FINISHED)
            .setSmallIcon(R.drawable.ic_note)
            .setContentTitle(getString(R.string.app_name))
            .setContentText(text)
            .setStyle(new Notification.BigTextStyle().bigText(text))
            .setContentIntent(openApp())
            .setAutoCancel(true);
        if (!Job.failed() && getString(R.string.build_done).equals(text))
            note.addAction(new Notification.Action.Builder(null, getString(R.string.play),
                PendingIntent.getActivity(this, 2, LauncherActivity.playIntent(this), PendingIntent.FLAG_IMMUTABLE)).build());
        getSystemService(NotificationManager.class).notify(END_NOTE, note.build());
    }
}
