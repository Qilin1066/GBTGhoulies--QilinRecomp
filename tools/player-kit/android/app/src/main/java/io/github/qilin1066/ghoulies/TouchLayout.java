package io.github.qilin1066.ghoulies;

import java.util.Locale;

// Where the on-screen controls are, how large and how clear: the usual places, and what the player
// changed of them. Nothing of Android's is used, so tools/tests/android_check.py runs it on a computer.
final class TouchLayout {
    static final int LEFT_STICK = 0, RIGHT_STICK = 1, LEFT_TRIGGER = 2, RIGHT_TRIGGER = 3, WHITE = 4, BLACK = 5, CROSS = 6,
        A = 7, B = 8, X = 9, Y = 10, BACK = 11, START = 12, MENU = 13, HIDE = 14, COUNT = 15;
    private static final String[] NAMES = { "left-stick", "right-stick", "left-trigger", "right-trigger", "white", "black",
        "cross", "a", "b", "x", "y", "back", "start", "menu", "hide" };
    // Each one's radius, and its place from the side it keeps to (-1 left, 1 right, 0 the middle) and from
    // the top (or the bottom, below 0): in units of which a phone held sideways is 360 high.
    private static final float[] RADIUS = { 62, 62, 26, 26, 22, 22, 52, 22, 22, 22, 22, 20, 20, 20, 20 };
    private static final int[] SIDE = { -1, 1, -1, 1, -1, 1, -1, 1, 1, 1, 1, 0, 0, 0, 0 };
    private static final float[] ACROSS = { 88, 88, 40, 40, 104, 104, 88, 88, 54, 122, 88, -24, 27, 78, 128 };
    private static final float[] DOWN = { -84, -84, 36, 36, 32, 32, -212, -178, -212, -212, -246, 24, 24, 24, 24 };
    // The least they take without lying over each other.
    private static final float WIDE = 550, HIGH = 328;

    static final int MIN_SIZE = 50, MAX_SIZE = 200, MIN_CLEAR = 10;

    static final class Spot {
        float x = -1, y = -1;  // its centre as parts of the screen's width and height; -1: the usual place
        int size = 100;        // percent, besides all the controls' own
        boolean off;
    }

    final Spot[] spots = new Spot[COUNT];
    int size = 100;      // percent, of all of them
    int opacity = 50;    // percent
    boolean buzz = true;     // a tap felt as one is touched
    boolean floating;        // a stick's middle is where the thumb lands on its half of the screen

    TouchLayout() { for (int i = 0; i < COUNT; ++i) spots[i] = new Spot(); }

    String format() {
        StringBuilder text = new StringBuilder("all " + size + ' ' + opacity + ' ' + (buzz ? 1 : 0) + ' ' + (floating ? 1 : 0) + '\n');
        for (int i = 0; i < COUNT; ++i) {
            Spot s = spots[i];
            text.append(String.format(Locale.ROOT, "%s %.4f %.4f %d %d%n", NAMES[i], s.x, s.y, s.size, s.off ? 1 : 0));
        }
        return text.toString();
    }

    // What can't be read is as usual.
    static TouchLayout parse(String text) {
        TouchLayout layout = new TouchLayout();
        for (String line : text.split("\\R")) {
            String[] part = line.trim().split(" ");
            if (part.length != 5) continue;
            try {
                if (part[0].equals("all")) {
                    layout.size = within(Integer.parseInt(part[1]), MIN_SIZE, MAX_SIZE);
                    layout.opacity = within(Integer.parseInt(part[2]), MIN_CLEAR, 100);
                    layout.buzz = !part[3].equals("0");
                    layout.floating = part[4].equals("1");
                    continue;
                }
                for (int i = 0; i < COUNT; ++i) {
                    if (!part[0].equals(NAMES[i])) continue;
                    Spot s = new Spot();
                    float x = Float.parseFloat(part[1]), y = Float.parseFloat(part[2]);
                    if (x >= 0 && x <= 1 && y >= 0 && y <= 1) {
                        s.x = x;
                        s.y = y;
                    }
                    s.size = within(Integer.parseInt(part[3]), MIN_SIZE, MAX_SIZE);
                    s.off = part[4].equals("1");
                    layout.spots[i] = s;
                }
            } catch (NumberFormatException e) {
                // That line as usual.
            }
        }
        return layout;
    }

    static int within(int value, int least, int most) { return Math.max(least, Math.min(most, value)); }

    // Each control's {x, y, radius} in pixels in a view this large, clear of `left`... `bottom` (a camera, the
    // system's bars). `density`: a dp's pixels. Larger screens' controls grow with them only a little, as
    // thumbs don't; on a small or narrow one (split-screen) they draw together before they would overlap.
    float[][] place(float width, float height, float left, float top, float right, float bottom, float density) {
        float wide = Math.max(1, width - left - right), high = Math.max(1, height - top - bottom);
        float wanted = Math.min(high / 360, 1.35f * density) * size / 100;
        float unit = Math.min(wanted, Math.min(wide / WIDE, high / HIGH));
        float grown = Math.min(wanted, unit * within(size, 100, 125) / 100);  // asked larger than there is room for: a little over each other at most
        float[][] placed = new float[COUNT][];
        for (int i = 0; i < COUNT; ++i) {
            Spot s = spots[i];
            float r = Math.min(RADIUS[i] * grown * s.size / 100, Math.min(wide, high) / 2);
            float x = SIDE[i] < 0 ? ACROSS[i] * unit : SIDE[i] > 0 ? wide - ACROSS[i] * unit : wide / 2 + ACROSS[i] * unit;
            float y = DOWN[i] < 0 ? high + DOWN[i] * unit : DOWN[i] * unit;
            if (s.x >= 0) {
                x = s.x * wide;
                y = s.y * high;
            }
            placed[i] = new float[] { left + Math.max(r, Math.min(wide - r, x)), top + Math.max(r, Math.min(high - r, y)), r };
        }
        return placed;
    }
}
