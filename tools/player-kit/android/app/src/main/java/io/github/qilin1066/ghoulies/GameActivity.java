package io.github.qilin1066.ghoulies;

import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.file.Files;
import org.libsdl.app.SDLActivity;

public final class GameActivity extends SDLActivity {
    // What the game says (its start, errors, a crash) goes to standard output and error, which
    // Android throws away: into its log, which the launcher's "Save troubleshooting log" saves.
    private void keepLog() {
        File log = LauncherActivity.gameLog(this);
        try {
            Files.createDirectories(log.getParentFile().toPath());
            FileDescriptor file = Os.open(log.getPath(), OsConstants.O_WRONLY | OsConstants.O_CREAT | OsConstants.O_TRUNC, 0600);
            Os.dup2(file, 1);
            Os.dup2(file, 2);
            Os.close(file);
        } catch (IOException | ErrnoException e) {
            Log.w("QilinGame", "Cannot keep the game's log", e);
        }
    }

    @Override public void loadLibraries() {
        keepLog();
        System.load(getMainSharedObject());
        nativeSetenv("XDG_DATA_HOME", getFilesDir().getAbsolutePath());
    }

    @Override protected String getMainSharedObject() {
        return DeviceBuild.library(this).getAbsolutePath();
    }

    @Override protected String[] getArguments() {
        java.io.File folder = LauncherActivity.gameFolder(this);
        return new String[] { "--game-dir", folder.getAbsolutePath(), new java.io.File(folder, "default.xbe").getAbsolutePath() };
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        if (isFinishing()) android.os.Process.killProcess(android.os.Process.myPid());
    }
}
