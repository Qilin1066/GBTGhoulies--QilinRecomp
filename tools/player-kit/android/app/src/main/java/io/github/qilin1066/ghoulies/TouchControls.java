package io.github.qilin1066.ghoulies;

import android.content.Context;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Paint;
import android.graphics.Rect;
import android.hardware.input.InputManager;
import android.os.Handler;
import android.os.Looper;
import android.view.HapticFeedbackConstants;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;
import java.util.ArrayList;
import java.util.List;
import org.libsdl.app.TouchPad;

// The Xbox controller's sticks and buttons drawn over the game, for a device with none connected.
// A touch beside them goes to the game's window, whose settings menu it works. TouchEditor shows
// the same view to have them arranged: a touch moves a control then, and `pad` is null.
final class TouchControls extends View implements InputManager.InputDeviceListener {
    static final int AUTOMATIC = 0, ALWAYS = 1, NEVER = 2;

    private static final int STICK = 0, TRIGGER = 1, BUTTON = 2, CROSS = 3, MENU = 4, HIDE = 5;

    private static final class Control {
        final int spot;        // TouchLayout's number for it
        final int kind, code;  // a stick's or trigger's first axis; a button's key
        final String label;
        final int colour;
        float x, y, radius;    // in pixels
        float homeX, homeY;    // where it is while nothing touches it (a floating stick goes to the thumb)
        int pointer = -1;      // the finger on it
        float dx, dy;          // a stick's place, -1 to 1; the d-pad's direction

        Control(int spot, int kind, int code, String label, int colour) {
            this.spot = spot;
            this.kind = kind;
            this.code = code;
            this.label = label;
            this.colour = colour;
        }
    }

    private final TouchPad pad;
    private final int choice;
    private TouchLayout layout;
    private final InputManager inputs;
    private final List<Control> controls = new ArrayList<>();
    private final Control hide;
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG), text = new Paint(Paint.ANTI_ALIAS_FLAG);
    // SDL takes a trigger it has heard nothing of as half pulled: they are said to be let go for as
    // long as the game may have the controller, while the controls are out of sight too.
    private final Runnable atRest = new Runnable() {
        @Override public void run() {
            for (Control control : controls)
                if (control.kind == TRIGGER && control.pointer < 0) TouchControls.this.pad.axis(control.code, -1);
            postDelayed(this, 200);
        }
    };
    private boolean resting;   // atRest goes on
    private boolean hidden;    // by the player: only the button that brings them back is there
    private boolean menuOpen;  // the settings menu, worked by touch: nothing in its way
    private boolean arranging; // TouchEditor is over them
    private Runnable editorChanged;  // TouchEditor's: another control chosen, or a drag begun or ended
    private View panel;        // TouchEditor's, under them
    private int chosen = -1;
    private boolean dragging;
    private int grabbed = -1;  // the finger that chose or drags it
    private float grabX, grabY;

    TouchControls(Context context, TouchPad pad, int choice, TouchLayout layout) {
        super(context);
        this.pad = pad;
        this.choice = choice;
        this.layout = layout;
        int white = Color.WHITE;
        add(TouchLayout.LEFT_STICK, STICK, TouchPad.LEFT_X, "", white);
        add(TouchLayout.RIGHT_STICK, STICK, TouchPad.RIGHT_X, "", white);
        add(TouchLayout.LEFT_TRIGGER, TRIGGER, TouchPad.LEFT_TRIGGER, "L", white);
        add(TouchLayout.RIGHT_TRIGGER, TRIGGER, TouchPad.RIGHT_TRIGGER, "R", white);
        add(TouchLayout.WHITE, BUTTON, KeyEvent.KEYCODE_BUTTON_L1, "White", white);
        add(TouchLayout.BLACK, BUTTON, KeyEvent.KEYCODE_BUTTON_R1, "Black", white);
        add(TouchLayout.CROSS, CROSS, 0, "", white);
        add(TouchLayout.A, BUTTON, KeyEvent.KEYCODE_BUTTON_A, "A", 0xFF7BE07B);
        add(TouchLayout.B, BUTTON, KeyEvent.KEYCODE_BUTTON_B, "B", 0xFFFF7A7A);
        add(TouchLayout.X, BUTTON, KeyEvent.KEYCODE_BUTTON_X, "X", 0xFF7FB2FF);
        add(TouchLayout.Y, BUTTON, KeyEvent.KEYCODE_BUTTON_Y, "Y", 0xFFFFE066);
        add(TouchLayout.BACK, BUTTON, KeyEvent.KEYCODE_BUTTON_SELECT, "Back", white);
        add(TouchLayout.START, BUTTON, KeyEvent.KEYCODE_BUTTON_START, "Start", white);
        add(TouchLayout.MENU, MENU, 0, context.getString(R.string.touch_menu), white);
        hide = add(TouchLayout.HIDE, HIDE, 0, "", white);
        text.setTextAlign(Paint.Align.CENTER);
        line.setStyle(Paint.Style.STROKE);
        setContentDescription(context.getString(R.string.touch));
        inputs = pad == null ? null : context.getSystemService(InputManager.class);
        if (inputs != null) {
            inputs.registerInputDeviceListener(this, new Handler(Looper.getMainLooper()));
            update();
        }
    }

    private Control add(int spot, int kind, int code, String label, int colour) {
        Control control = new Control(spot, kind, code, label, colour);
        controls.add(control);
        return control;
    }

    void close() {
        removeCallbacks(atRest);
        if (inputs != null) inputs.unregisterInputDeviceListener(this);
    }

    void setMenuOpen(boolean open) {
        menuOpen = open;
        update();
    }

    void setArranging(boolean on, TouchLayout changed) {
        arranging = on;
        if (changed != null) layout = changed;
        if (layout.spots[TouchLayout.HIDE].off) hidden = false;  // (nothing would bring them back)
        place();
        update();
    }

    private boolean wanted() {
        return choice == ALWAYS || choice == AUTOMATIC && !TouchPad.realOne(getContext()) &&
            getContext().getPackageManager().hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN);
    }

    private void update() {
        boolean on = wanted(), shown = on && !menuOpen && !arranging;
        if (!shown) releaseAll();
        if (on) pad.connect();
        setVisibility(shown ? VISIBLE : GONE);
        if (on && !resting) {
            resting = true;
            postDelayed(atRest, 200);
        }
    }

    @Override public void onInputDeviceAdded(int id) { update(); }
    @Override public void onInputDeviceRemoved(int id) { update(); }
    @Override public void onInputDeviceChanged(int id) { update(); }

    // Whether there is a keyboard to type on is the configuration's (TouchPad.realOne), which comes
    // after the device's own news, and alone as a cover's is folded.
    @Override protected void onConfigurationChanged(Configuration now) {
        super.onConfigurationChanged(now);
        if (pad != null) update();
    }

    // ---- Where they are (TouchLayout)

    @Override protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) { place(); }

    @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        place();
        return super.onApplyWindowInsets(insets);
    }

    // A camera in the screen, and in split-screen the system's bars, which are over the game there.
    private Insets kept() {
        WindowInsets insets = getRootWindowInsets();
        return insets == null ? Insets.NONE : insets.getInsets(WindowInsets.Type.displayCutout() | WindowInsets.Type.systemBars());
    }

    void place() {
        int width = getWidth(), height = getHeight();
        if (width == 0 || height == 0) return;
        if (pad != null) releaseAll();
        Insets kept = kept();
        float[][] places = layout.place(width, height, kept.left, kept.top, kept.right, kept.bottom, getResources().getDisplayMetrics().density);
        for (Control control : controls) {
            control.x = control.homeX = places[control.spot][0];
            control.y = control.homeY = places[control.spot][1];
            control.radius = places[control.spot][2];
        }
        // A thumb on a stick at the screen's side isn't the system's Back swipe.
        List<Rect> sticks = new ArrayList<>();
        for (Control control : controls)
            if (control.kind == STICK)
                sticks.add(new Rect((int) (control.x - control.radius * 1.5f), (int) (control.y - control.radius),
                    (int) (control.x + control.radius * 1.5f), (int) (control.y + control.radius)));
        setSystemGestureExclusionRects(sticks);
        invalidate();
    }

    // ---- Drawing

    // The editor's panel lies over the controls in their usual places, but under those the player has
    // moved: one put where the panel is could never be taken from there again.
    private boolean onPanel(float x, float y) {
        return panel != null && panel.getVisibility() == VISIBLE && x >= panel.getLeft() && x < panel.getRight() &&
            y >= panel.getTop() && y < panel.getBottom();
    }

    private boolean moved(Control control) { return layout.spots[control.spot].x >= 0; }

    // `alpha` as at the usual opacity of 50 percent.
    private int shade(int colour, int alpha) {
        return colour & 0xFFFFFF | Math.min(255, alpha * layout.opacity / 50) << 24;
    }

    private boolean there(Control control) {
        if (pad == null) return true;  // being arranged: one that is off can be brought back
        return !layout.spots[control.spot].off && (!hidden || control == hide);
    }

    @Override protected void onDraw(Canvas canvas) {
        for (Control control : controls) {
            if (!there(control)) continue;
            boolean held = control.pointer >= 0 || pad == null && control.spot == chosen;
            boolean off = pad == null && layout.spots[control.spot].off;
            float r = control.radius;
            canvas.save();
            if (panel != null && panel.getVisibility() == VISIBLE && !moved(control))
                canvas.clipOutRect(panel.getLeft(), panel.getTop(), panel.getRight(), panel.getBottom());
            fill.setColor(held ? shade(0xFFFFFF, 0x60) : shade(0, 0x28));
            line.setColor(shade(control.colour, off ? 0x30 : held ? 0xD0 : 0x80));
            line.setStrokeWidth(Math.max(2, r / 16));
            canvas.drawCircle(control.x, control.y, r, fill);
            canvas.drawCircle(control.x, control.y, r, line);
            if (control.kind == STICK) {
                canvas.drawCircle(control.x + control.dx * r * 0.6f, control.y + control.dy * r * 0.6f, r * 0.42f, line);
            } else if (control.kind == CROSS) {
                for (int side = 0; side < 4; ++side) {
                    float x = side == 0 ? -1 : side == 1 ? 1 : 0, y = side == 2 ? -1 : side == 3 ? 1 : 0;
                    fill.setColor(shade(0xFFFFFF, held && (x != 0 ? x == control.dx : y == control.dy) ? 0xD0 : 0x80));
                    canvas.drawCircle(control.x + x * r * 0.62f, control.y + y * r * 0.62f, r * 0.2f, fill);
                }
            } else if (control.kind == HIDE) {  // an eye, struck out while they are hidden
                canvas.drawOval(control.x - r * 0.6f, control.y - r * 0.35f, control.x + r * 0.6f, control.y + r * 0.35f, line);
                canvas.drawCircle(control.x, control.y, r * 0.15f, line);
                if (hidden) canvas.drawLine(control.x - r * 0.5f, control.y + r * 0.5f, control.x + r * 0.5f, control.y - r * 0.5f, line);
            } else {
                text.setColor(line.getColor());
                text.setTextSize(r);
                float wide = text.measureText(control.label);
                if (wide > r * 1.6f) text.setTextSize(r * r * 1.6f / wide);
                canvas.drawText(control.label, control.x, control.y - (text.ascent() + text.descent()) / 2, text);
            }
            if (off) canvas.drawLine(control.x - r * 0.7f, control.y + r * 0.7f, control.x + r * 0.7f, control.y - r * 0.7f, line);
            canvas.restore();
        }
    }

    // ---- Touches

    private Control at(float x, float y) {
        Control best = null;
        boolean onPanel = onPanel(x, y);
        float nearest = onPanel ? 1 : 1.3f;  // a little beside one still counts, the nearest of two
        for (Control control : controls) {
            if (!there(control) || control.pointer >= 0 || onPanel && !moved(control)) continue;
            float away = (float) Math.hypot(x - control.x, y - control.y) / control.radius;
            if (away < nearest) {
                nearest = away;
                best = control;
            }
        }
        if (best != null && best.kind == STICK && pad != null && layout.floating) {  // on its picture too: not pushed as it is touched
            best.x = x;
            best.y = y;
        }
        if (best != null || pad == null || !layout.floating || y < getHeight() * 0.35f) return best;
        for (Control control : controls) {  // the stick on this side of the screen comes to the thumb
            if (control.kind != STICK || !there(control) || control.pointer >= 0 || control.homeX < getWidth() / 2f != x < getWidth() / 2f) continue;
            control.x = x;
            control.y = y;
            return control;
        }
        return null;
    }

    @Override public boolean onTouchEvent(MotionEvent event) {
        if (pad == null) return arrange(event);
        int action = event.getActionMasked(), index = event.getActionIndex();
        switch (action) {
        case MotionEvent.ACTION_DOWN:
            releaseAll();
            // falls through
        case MotionEvent.ACTION_POINTER_DOWN:
            Control pressed = at(event.getX(index), event.getY(index));
            if (pressed == null) return action != MotionEvent.ACTION_DOWN;
            pressed.pointer = event.getPointerId(index);
            if (layout.buzz) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
            press(pressed);
            if (pressed.pointer >= 0) move(pressed, event.getX(index), event.getY(index));
            break;
        case MotionEvent.ACTION_MOVE:
            for (Control control : controls) {
                int at = control.pointer < 0 ? -1 : event.findPointerIndex(control.pointer);
                if (at >= 0) move(control, event.getX(at), event.getY(at));
            }
            break;
        case MotionEvent.ACTION_POINTER_UP:
        case MotionEvent.ACTION_UP:
            for (Control control : controls) if (control.pointer == event.getPointerId(index)) release(control);
            break;
        case MotionEvent.ACTION_CANCEL:
            releaseAll();
            break;
        default:
            return false;
        }
        invalidate();
        return true;
    }

    private void press(Control control) {
        if (control.kind == TRIGGER) pad.axis(control.code, 1);
        else if (control.kind == BUTTON) pad.button(control.code, true);
        else if (control.kind == MENU || control.kind == HIDE) {
            if (control.kind == HIDE) hidden = !hidden;
            else pad.back();
            releaseAll();
        }
    }

    private void move(Control control, float x, float y) {
        float dx = (x - control.x) / control.radius, dy = (y - control.y) / control.radius;
        if (control.kind == STICK) {
            float far = (float) Math.hypot(dx, dy);
            if (far > 1) {
                dx /= far;
                dy /= far;
            }
            control.dx = dx;
            control.dy = dy;
            pad.axis(control.code, dx);
            pad.axis(control.code + 1, dy);
        } else if (control.kind == CROSS) {
            cross(control, Math.abs(dx) < 0.3f ? 0 : Math.signum(dx), Math.abs(dy) < 0.3f ? 0 : Math.signum(dy));
        }
    }

    private void cross(Control control, float dx, float dy) {
        if (dx != control.dx) {
            if (control.dx != 0) pad.button(control.dx < 0 ? KeyEvent.KEYCODE_DPAD_LEFT : KeyEvent.KEYCODE_DPAD_RIGHT, false);
            if (dx != 0) pad.button(dx < 0 ? KeyEvent.KEYCODE_DPAD_LEFT : KeyEvent.KEYCODE_DPAD_RIGHT, true);
        }
        if (dy != control.dy) {
            if (control.dy != 0) pad.button(control.dy < 0 ? KeyEvent.KEYCODE_DPAD_UP : KeyEvent.KEYCODE_DPAD_DOWN, false);
            if (dy != 0) pad.button(dy < 0 ? KeyEvent.KEYCODE_DPAD_UP : KeyEvent.KEYCODE_DPAD_DOWN, true);
        }
        control.dx = dx;
        control.dy = dy;
    }

    private void release(Control control) {
        control.pointer = -1;
        if (control.kind == TRIGGER) pad.axis(control.code, -1);
        else if (control.kind == BUTTON) pad.button(control.code, false);
        else if (control.kind == CROSS) cross(control, 0, 0);
        else if (control.kind == STICK) {
            control.dx = control.dy = 0;
            control.x = control.homeX;
            control.y = control.homeY;
            pad.axis(control.code, 0);
            pad.axis(control.code + 1, 0);
        }
    }

    private void releaseAll() {
        for (Control control : controls) if (control.pointer >= 0) release(control);
    }

    // ---- Being arranged (TouchEditor)

    void setEditor(View panel, Runnable changed) {
        this.panel = panel;
        editorChanged = changed;
    }

    int chosen() { return chosen; }

    boolean dragging() { return dragging; }

    // One finger's: another that lands beside it, or stays as it lifts, moves nothing.
    private boolean arrange(MotionEvent event) {
        int at = event.getActionMasked() == MotionEvent.ACTION_DOWN ? 0 : event.findPointerIndex(grabbed);
        float x = at < 0 ? 0 : event.getX(at), y = at < 0 ? 0 : event.getY(at);
        switch (event.getActionMasked()) {
        case MotionEvent.ACTION_DOWN:
            Control touched = at(x, y);
            if (touched == null && onPanel(x, y)) return false;  // the panel's
            chosen = touched == null ? -1 : touched.spot;
            grabbed = event.getPointerId(0);
            if (touched != null) {
                grabX = x - touched.x;
                grabY = y - touched.y;
            }
            break;
        case MotionEvent.ACTION_MOVE:
            if (chosen < 0 || at < 0) return true;
            Control moved = null;
            for (Control control : controls) if (control.spot == chosen) moved = control;
            float slop = android.view.ViewConfiguration.get(getContext()).getScaledTouchSlop();
            if (!dragging && Math.hypot(x - grabX - moved.x, y - grabY - moved.y) < slop) return true;  // a tap chooses it only
            dragging = true;
            Insets kept = kept();
            TouchLayout.Spot spot = layout.spots[chosen];
            spot.x = Math.max(0, Math.min(1, (x - grabX - kept.left) / Math.max(1, getWidth() - kept.left - kept.right)));
            spot.y = Math.max(0, Math.min(1, (y - grabY - kept.top) / Math.max(1, getHeight() - kept.top - kept.bottom)));
            place();
            break;
        case MotionEvent.ACTION_POINTER_UP:
            if (event.getActionIndex() != at) return true;
            // falls through
        case MotionEvent.ACTION_UP:
        case MotionEvent.ACTION_CANCEL:
            dragging = false;
            grabbed = -1;
            break;
        default:
            return true;
        }
        invalidate();
        if (editorChanged != null) editorChanged.run();
        return true;
    }
}
