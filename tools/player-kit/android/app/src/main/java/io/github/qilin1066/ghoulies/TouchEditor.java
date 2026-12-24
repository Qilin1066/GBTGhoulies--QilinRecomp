package io.github.qilin1066.ghoulies;

import android.content.Context;
import android.graphics.Color;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

// Has the player arrange the on-screen controls: a control is dragged to its place, and the panel in
// the middle makes it (or all of them) larger, smaller, clearer or gone. Over the paused game
// (GameActivity) or on a screen of its own (TouchLayoutActivity).
final class TouchEditor extends FrameLayout {
    private TouchLayout layout, before;  // before: as it was until "Reset", which takes that back until something else is changed
    private final Runnable done;
    private TouchControls controls;
    private final ScrollView panel;
    private final TextView sizeText, opacityText;
    private final CheckBox shown, buzz, floating;
    private final Button reset;
    private boolean filling;

    static File file(Context context) { return new File(context.getFilesDir(), "touch-layout.txt"); }

    static TouchLayout load(Context context) {
        try {
            return TouchLayout.parse(new String(Files.readAllBytes(file(context).toPath()), StandardCharsets.UTF_8));
        } catch (IOException e) {
            return new TouchLayout();  // nothing arranged yet
        }
    }

    // `done`: the player has finished; what they arranged is kept by then.
    TouchEditor(Context context, Runnable done) {
        super(new android.view.ContextThemeWrapper(context, android.R.style.Theme_Material_NoActionBar));
        this.done = done;
        layout = load(context);
        setBackgroundColor(0xB0101018);
        LinearLayout rows = new LinearLayout(getContext());
        rows.setOrientation(LinearLayout.VERTICAL);
        rows.setPadding(dp(12), dp(4), dp(12), dp(8));
        TextView how = new TextView(getContext());
        how.setText(R.string.arrange_how);
        how.setTextColor(Color.WHITE);
        rows.addView(how);
        sizeText = steps(rows, R.string.smaller, R.string.larger, by -> {
            int one = controls.chosen();
            if (one < 0) layout.size = TouchLayout.within(layout.size + by, TouchLayout.MIN_SIZE, TouchLayout.MAX_SIZE);
            else layout.spots[one].size = TouchLayout.within(layout.spots[one].size + by, TouchLayout.MIN_SIZE, TouchLayout.MAX_SIZE);
        });
        opacityText = steps(rows, R.string.fainter, R.string.clearer, by ->
            layout.opacity = TouchLayout.within(layout.opacity + by, TouchLayout.MIN_CLEAR, 100));
        shown = box(rows, R.string.control_shown, on -> { if (controls.chosen() >= 0) layout.spots[controls.chosen()].off = !on; });
        floating = box(rows, R.string.sticks_float, on -> layout.floating = on);
        buzz = box(rows, R.string.touch_buzz, on -> layout.buzz = on);
        LinearLayout ends = new LinearLayout(getContext());
        reset = button(ends, R.string.usual_places, () -> {
            TouchLayout other = before == null ? new TouchLayout() : before;
            before = before == null ? layout : null;
            layout = other;
            show();
        });
        button(ends, R.string.done, this::finish);
        rows.addView(ends);
        panel = new ScrollView(getContext());
        panel.setBackgroundColor(0xE0202030);
        panel.addView(rows);
        show();
    }

    private interface Step { void by(int percent); }
    private interface Switch { void set(boolean on); }

    private int dp(int size) { return Math.round(size * getResources().getDisplayMetrics().density); }

    private Button button(ViewGroup into, int words, Runnable action) {
        Button view = new Button(getContext());
        view.setAllCaps(false);
        view.setText(words);
        view.setOnClickListener(v -> action.run());
        into.addView(view, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        return view;
    }

    private TextView steps(ViewGroup into, int less, int more, Step step) {
        LinearLayout row = new LinearLayout(getContext());
        row.setGravity(Gravity.CENTER_VERTICAL);
        Button minus = button(row, less, () -> { step.by(-10); changed(); });
        minus.setText("−");
        minus.setContentDescription(getContext().getString(less));
        TextView text = new TextView(getContext());
        text.setGravity(Gravity.CENTER);
        text.setTextColor(Color.WHITE);
        text.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
        row.addView(text, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 2));
        Button plus = button(row, more, () -> { step.by(10); changed(); });
        plus.setText("+");
        plus.setContentDescription(getContext().getString(more));
        into.addView(row);
        return text;
    }

    private CheckBox box(ViewGroup into, int words, Switch set) {
        CheckBox view = new CheckBox(getContext());
        view.setText(words);
        view.setOnCheckedChangeListener((v, on) -> {
            if (filling) return;
            set.set(on);
            changed();
        });
        into.addView(view);
        return view;
    }

    // The controls anew, over the panel (TouchControls.onPanel).
    private void show() {
        removeAllViews();
        controls = new TouchControls(getContext(), null, TouchControls.ALWAYS, layout);
        controls.setEditor(panel, this::fill);
        controls.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);  // (a screen reader's finger finds the panel)
        LayoutParams middle = new LayoutParams(dp(300), LayoutParams.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL | Gravity.BOTTOM);
        middle.topMargin = dp(60);  // (the buttons along the top stay in reach)
        middle.bottomMargin = dp(8);
        addView(panel, middle);
        addView(controls, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        fill();
    }

    private void changed() {
        before = null;
        controls.place();
        fill();
    }

    private void fill() {
        int one = controls.chosen();
        filling = true;
        if (controls.dragging()) before = null;
        reset.setText(before == null ? R.string.usual_places : R.string.undo_reset);
        panel.setVisibility(controls.dragging() ? View.INVISIBLE : View.VISIBLE);
        sizeText.setText(getContext().getString(one < 0 ? R.string.size_all : R.string.size_one,
            one < 0 ? layout.size : layout.spots[one].size));
        opacityText.setText(getContext().getString(R.string.opacity, layout.opacity));
        shown.setEnabled(one >= 0);
        shown.setChecked(one < 0 || !layout.spots[one].off);
        floating.setChecked(layout.floating);
        buzz.setChecked(layout.buzz);
        filling = false;
    }

    // None of it is the game's.
    @Override public boolean onTouchEvent(MotionEvent event) { return true; }

    void finish() {
        keep();
        done.run();
    }

    // Kept as a whole or not at all. Also as the player goes to another app or Android makes the
    // screen again (its dark theme, its language), after which this one doesn't come back.
    void keep() {
        File file = file(getContext()), fresh = new File(file.getPath() + ".new");
        try {
            Files.write(fresh.toPath(), layout.format().getBytes(StandardCharsets.UTF_8));
            Files.move(fresh.toPath(), file.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException e) {
            android.widget.Toast.makeText(getContext(), R.string.storage_full, android.widget.Toast.LENGTH_LONG).show();
        }
    }
}
