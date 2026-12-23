package org.libsdl.app;

import android.content.Context;
import android.content.res.Configuration;
import android.os.VibrationAttributes;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

// The on-screen controls as a controller of SDL's, beside the real ones: what SDL's own handler
// does for a controller Android lists, done for one it doesn't. In SDL's package, whose methods
// for this aren't public. The game knows it by its name (input.cpp) and has it join controller 1:
// once there it stays, saying nothing while a real one plays.
public final class TouchPad extends SDLJoystickHandler {
    private static final int ID = 0x514C;  // Android counts its devices from 1
    // Every button but Guide, by SDL_GamepadButton's numbers (SDL_sysjoystick.c), and six axes.
    private static final int BUTTONS = 0x7FDF, AXES = 0x3F;

    public static final int LEFT_X = 0, LEFT_Y = 1, RIGHT_X = 2, RIGHT_Y = 3, LEFT_TRIGGER = 4, RIGHT_TRIGGER = 5;

    // The game's rumble for the on-screen controls is the phone's own.
    private static final class Rumble extends SDLHapticHandler_API31 {
        private final Vibrator phone;
        private boolean on;

        Rumble(Vibrator phone) { this.phone = phone; }

        @Override void rumble(int device, float low, float high, int length) {
            if (device != ID) {
                super.rumble(device, low, high, length);
                return;
            }
            int strength = Math.min(255, Math.round((low * 0.6f + high * 0.4f) * 255));
            if (strength > 0 && length > 0) {
                phone.vibrate(VibrationEffect.createOneShot(length, phone.hasAmplitudeControl() ? strength
                    : VibrationEffect.DEFAULT_AMPLITUDE), VibrationAttributes.createForUsage(VibrationAttributes.USAGE_MEDIA));
                on = true;
            } else if (on) {
                phone.cancel();
                on = false;
            }
        }
    }

    private final boolean shakes;
    private volatile boolean wanted;
    private volatile boolean there;  // SDL has it: nothing is sent before

    private TouchPad(boolean shakes) { this.shakes = shakes; }

    // Takes SDL's handlers' place, before SDL first looks for controllers.
    public static TouchPad install(Context context) {
        Vibrator phone = context.getSystemService(VibratorManager.class).getDefaultVibrator();
        TouchPad pad = new TouchPad(phone.hasVibrator());
        SDLControllerManager.mJoystickHandler = pad;
        if (pad.shakes) SDLControllerManager.mHapticHandler = new Rumble(phone);
        return pad;
    }

    public void connect() { wanted = true; }

    // SDL asks every three seconds, on its own thread.
    @Override synchronized void pollInputDevices() {
        super.pollInputDevices();
        if (wanted && !there) {
            SDLControllerManager.nativeAddJoystick(ID, "On-screen controls", "qilin-touch", 0, 0, BUTTONS, 6, AXES, 0,
                shakes, false, false, false);
            there = true;
        }
    }

    // `value` from -1 to 1; a trigger let go is at -1.
    public void axis(int axis, float value) {
        if (there) SDLControllerManager.onNativeJoy(ID, axis, value);
    }

    // `key` is one of KeyEvent's controller buttons.
    public void button(int key, boolean down) {
        if (!there) return;
        if (down) SDLControllerManager.onNativePadDown(ID, key, 0);
        else SDLControllerManager.onNativePadUp(ID, key, 0);
    }

    // The system's Back, which opens and closes the settings menu.
    public void back() {
        SDLActivity.onNativeKeyDown(KeyEvent.KEYCODE_BACK);
        SDLActivity.onNativeKeyUp(KeyEvent.KEYCODE_BACK);
    }

    // A controller or a keyboard to play with, other than this one. Android lists more than those: a
    // fingerprint reader can call itself a keyboard or a gamepad, and a television's remote has a few
    // of a controller's buttons. So a controller has an A button and something to move with, and a
    // keyboard is one that Android says is there to type on (a cover's, folded away, isn't).
    public static boolean realOne(Context context) {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (device == null || device.isVirtual()) continue;
            int sources = device.getSources();
            boolean controller = (sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
            if (controller && device.hasKeys(KeyEvent.KEYCODE_BUTTON_A)[0] && (device.isExternal() ||
                device.getMotionRange(MotionEvent.AXIS_X, InputDevice.SOURCE_JOYSTICK) != null ||
                device.getMotionRange(MotionEvent.AXIS_HAT_X, InputDevice.SOURCE_JOYSTICK) != null)) return true;
        }
        Configuration now = context.getResources().getConfiguration();
        return now.keyboard == Configuration.KEYBOARD_QWERTY && now.hardKeyboardHidden == Configuration.HARDKEYBOARDHIDDEN_NO;
    }
}
