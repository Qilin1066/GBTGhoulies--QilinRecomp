package io.github.qilin1066.ghoulies;

import org.libsdl.app.SDLActivity;

public final class GameActivity extends SDLActivity {
    @Override public void loadLibraries() {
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
