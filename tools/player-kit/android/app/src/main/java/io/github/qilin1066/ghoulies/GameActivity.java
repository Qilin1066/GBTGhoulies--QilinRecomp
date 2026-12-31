package io.github.qilin1066.ghoulies;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Color;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.PowerManager;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.ViewGroup;
import android.widget.RelativeLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import org.libsdl.app.SDLActivity;
import org.libsdl.app.TouchPad;

public final class GameActivity extends SDLActivity {
    static final String TOUCH = "touch";  // LauncherActivity's choice: TouchControls.AUTOMATIC...
    // What the game says and is told, by phone.hpp's numbers.
    private static final int MENU = 0x8001, FRAME_RATE = 0x8002, ARRANGE = 0x8003, STARTED = 0x8004;
    private static final int PAUSE = 0, CALL = 1, HEADPHONES = 2, HOT = 3, COOL = 4, SURFACE = 5;

    private TouchControls touch;
    private TouchEditor editor;
    private TextView starting;
    private Voice voice;
    private int frameRate;  // the most frames a second the game shows; 0: as many as the screen does
    private int audioMode = AudioManager.MODE_NORMAL;
    private boolean hot, listening;

    private static native void nativeTell(int what);

    // ---- For platform/speech.cpp, by name, from threads of its own.
    public boolean canSay() { return Voice.there(this); }

    public boolean screenReader() { return Voice.screenReader(this); }

    public synchronized void say(String text, int language, int rate) {
        if (voice == null) voice = new Voice(this);
        voice.say(text, language, rate);
    }

    public synchronized void hush() {
        if (voice != null) voice.hush();
    }

    // The sound would go on from the speaker, for everyone to hear.
    private final BroadcastReceiver unplugged = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) { nativeTell(HEADPHONES); }
    };
    // A call can ring and be answered over the game, which stays in front.
    private final AudioManager.OnModeChangedListener calls = mode -> {
        if (audioMode == AudioManager.MODE_NORMAL && mode != AudioManager.MODE_NORMAL) nativeTell(CALL);
        audioMode = mode;
    };
    private final PowerManager.OnThermalStatusChangedListener heat = status -> {
        if (status >= PowerManager.THERMAL_STATUS_SEVERE && !hot) nativeTell(HOT);
        else if (status <= PowerManager.THERMAL_STATUS_LIGHT && hot) nativeTell(COOL);
        else return;
        hot = !hot;
    };

    // What the game says (its start, errors, a crash) goes to standard output and error, which
    // Android throws away: into its log, which the launcher's "Save troubleshooting log" saves.
    // The one before it is kept too: a player may start the game again before saving it.
    private void keepLog() {
        File log = LauncherActivity.gameLog(this);
        try {
            Files.createDirectories(log.getParentFile().toPath());
            if (log.length() > 0)
                Files.move(log.toPath(), Report.previousLog(this).toPath(), StandardCopyOption.REPLACE_EXISTING);
            FileDescriptor file = Os.open(log.getPath(), OsConstants.O_WRONLY | OsConstants.O_CREAT | OsConstants.O_TRUNC, 0600);
            Os.dup2(file, 1);
            Os.dup2(file, 2);
            Os.close(file);
        } catch (IOException | ErrnoException e) {
            Log.w("QilinGame", "Cannot keep the game's log", e);
        }
    }

    // Back from the recent apps after Android ended the game there, and by now the app is newer than
    // the game, or the disc isn't there: the launcher says so and what to do.
    private boolean outOfDate;

    @Override public void loadLibraries() {
        outOfDate = DeviceBuild.state(this) != DeviceBuild.State.READY;
        if (outOfDate) throw new IllegalStateException("There is no game to start now");  // (SDL starts nothing then)
        keepLog();
        System.load(getMainSharedObject());
        nativeSetenv("XDG_DATA_HOME", getFilesDir().getAbsolutePath());
        nativeSetenv("QILIN_TEXT_SCALE", Float.toString(getResources().getConfiguration().fontScale));
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (outOfDate) {
            if (isTaskRoot()) startActivity(LauncherActivity.openIntent(this));
            finish();
            return;
        }
        if (mBrokenLibraries || mLayout == null || isFinishing()) return;
        TouchPad pad = TouchPad.install(this);
        touch = new TouchControls(this, pad, getIntent().getIntExtra(TOUCH, TouchControls.AUTOMATIC), TouchEditor.load(this));
        mLayout.addView(touch, whole());
        // The screen is black until the first frame, for some while at the first start.
        starting = new TextView(this);
        starting.setText(R.string.starting);
        starting.setTextColor(Color.WHITE);
        starting.setTextSize(20);
        starting.setGravity(Gravity.CENTER);
        mLayout.addView(starting, whole());
        mSurface.getHolder().addCallback(new SurfaceHolder.Callback() {
            // A new one after each time away, SDL's window on it already (its callback was there first). SDL's own events
            // don't say it for sure: a pause and its end within one of the game's frames cancel each other out.
            @Override public void surfaceCreated(SurfaceHolder holder) {
                askFrameRate();
                nativeTell(SURFACE);
            }
            @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}
            @Override public void surfaceDestroyed(SurfaceHolder holder) {}
        });
        listening = true;
        try {
            Files.write(Report.playing(this).toPath(), new byte[0]);
        } catch (IOException e) {
            Log.w("QilinGame", "Cannot keep that the game runs", e);
        }
        registerReceiver(unplugged, new IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY), RECEIVER_NOT_EXPORTED);
        AudioManager audio = getSystemService(AudioManager.class);
        audioMode = audio.getMode();
        audio.addOnModeChangedListener(getMainExecutor(), calls);
        getSystemService(PowerManager.class).addThermalStatusListener(getMainExecutor(), heat);
    }

    private static RelativeLayout.LayoutParams whole() {
        return new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
    }

    // The screen's own rate follows the game's where it can: a 120 Hz screen showing 60 or 30 frames
    // a second only empties the battery.
    private void askFrameRate() {
        Surface surface = mSurface.getHolder().getSurface();
        if (surface.isValid()) surface.setFrameRate(frameRate, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
    }

    // The game's messages (tell_phone), on the main thread.
    @Override protected boolean onUnhandledMessage(int command, Object param) {
        int value = param instanceof Integer ? (Integer) param : 0;
        switch (command) {
        case MENU:
            if (value == 0 && editor != null) editor.finish();
            if (touch != null) touch.setMenuOpen(value != 0);
            return true;
        case FRAME_RATE:
            frameRate = value;
            askFrameRate();
            return true;
        case ARRANGE:
            arrange();
            return true;
        case STARTED:
            if (starting != null) mLayout.removeView(starting);
            starting = null;
            return true;
        default:
            return false;
        }
    }

    // Over the settings menu, under which the game stands still.
    private void arrange() {
        if (editor != null || touch == null) return;
        nativeTell(PAUSE);
        editor = new TouchEditor(this, () -> {
            mLayout.removeView(editor);
            editor = null;
            touch.setArranging(false, TouchEditor.load(this));
        });
        touch.setArranging(true, null);
        mLayout.addView(editor, whole());
    }

    private final Focus focus = new Focus();

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        focus.system(hasFocus);
    }

    // Played while another window has the focus (Focus): the game is told as if the system gave it back.
    private void playedHere() {
        if (touch != null && mIsResumedCalled && focus.input()) nativeFocusChanged(true);
    }

    @Override public boolean dispatchTouchEvent(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) playedHere();
        return super.dispatchTouchEvent(event);
    }

    // A controller's left stick or cross pad pushed well over. (A resting stick's drift isn't play.)
    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (event.getActionMasked() == MotionEvent.ACTION_MOVE && event.isFromSource(InputDevice.SOURCE_JOYSTICK)
            && (pushed(event, MotionEvent.AXIS_X) || pushed(event, MotionEvent.AXIS_Y)
                || pushed(event, MotionEvent.AXIS_HAT_X) || pushed(event, MotionEvent.AXIS_HAT_Y))) playedHere();
        return super.dispatchGenericMotionEvent(event);
    }

    private static boolean pushed(MotionEvent event, int axis) { return Math.abs(event.getAxisValue(axis)) > 0.5f; }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (event.getAction() == KeyEvent.ACTION_DOWN) playedHere();
        if (editor != null && event.getKeyCode() == KeyEvent.KEYCODE_BACK) {  // leaves the arranging, not the menu under it
            if (event.getAction() == KeyEvent.ACTION_UP) editor.finish();
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    // The manifest's landscape, either way up, holds. SDL would let a window that can be resized turn with the device: a
    // phone held upright played in a strip across the middle.
    @Override public void setOrientationBis(int width, int height, boolean resizable, String hint) {}

    @Override protected String getMainSharedObject() {
        return DeviceBuild.library(this).getAbsolutePath();
    }

    @Override protected String[] getArguments() {
        File folder = LauncherActivity.gameFolder(this);
        String boot = new File(folder, "default.xbe").getAbsolutePath();
        Uri image = PlayedImage.of(folder);
        if (image == null) return new String[] { "--game-dir", folder.getAbsolutePath(), boot };
        // The runtime can't open the player's document by its name: it gets it open, for as long as it runs.
        String number;
        try {
            number = Integer.toString(PlayedImage.open(this, image).detachFd());
        } catch (IOException e) {
            Log.w("QilinGame", "Cannot open the disc image", e);
            number = "none";  // refused with its reason, which the launcher shows
        }
        return new String[] { "--game-image-fd", number, boot };
    }

    // SDL's own, but what the game returns is kept: the process ends as after a proper quit, and
    // the launcher would have nothing to say of a game that stopped before its first picture.
    @Override protected void main() {
        int status = nativeRunMain(getMainSharedObject(), getMainFunction(), getArguments());
        if (status == 0) return;
        try {
            Files.write(Report.startFailure(this).toPath(), Integer.toString(status).getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            Log.w("QilinGame", "Cannot keep the game's result", e);
        }
    }

    // From here on it is over (Report.playing), though the process takes a moment more to end.
    @Override public void finish() {
        Report.playing(this).delete();
        super.finish();
    }

    // Not on in another app's place: the game stands still by now.
    @Override protected void onStop() {
        if (editor != null) editor.keep();
        hush();
        super.onStop();
    }

    @Override protected void onDestroy() {
        if (touch != null) touch.close();
        synchronized (this) {
            if (voice != null) voice.close();
        }
        if (listening) {
            unregisterReceiver(unplugged);
            getSystemService(AudioManager.class).removeOnModeChangedListener(calls);
            getSystemService(PowerManager.class).removeThermalStatusListener(heat);
        }
        // SDL gives the game a second to end, and then its process is ended below: a save or the settings still being
        // written were cut off.
        Thread game = mSDLThread;
        if (game != null && game.isAlive()) {
            nativeSendQuit();
            try {
                game.join(5000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        super.onDestroy();
        Report.playing(this).delete();
        if (isFinishing()) android.os.Process.killProcess(android.os.Process.myPid());
    }
}
