package io.github.qilin1066.ghoulies;

import android.app.Activity;
import android.os.Bundle;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

// The on-screen controls arranged without the game, on a screen as the game has it.
public final class TouchLayoutActivity extends Activity {
    private TouchEditor editor;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        editor = new TouchEditor(this, this::finish);
        setContentView(editor);
        getWindow().setDecorFitsSystemWindows(false);
        WindowInsetsController bars = editor.getWindowInsetsController();
        if (bars == null) return;
        bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        bars.hide(WindowInsets.Type.systemBars());
    }

    @Override protected void onPause() {
        if (!isFinishing()) editor.keep();
        super.onPause();
    }

    @Override public void onBackPressed() { editor.finish(); }
}
