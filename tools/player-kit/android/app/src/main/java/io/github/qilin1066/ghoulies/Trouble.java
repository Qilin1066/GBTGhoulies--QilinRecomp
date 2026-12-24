package io.github.qilin1066.ghoulies;

import java.io.IOException;

// What Android's own words for a failed read or write mean for the player. Nothing of Android's is
// used, so tools/tests/android_check.py runs it on a computer.
enum Trouble {
    ROOM,  // the storage written to is full
    GONE,  // a card, a drive or an online storage stopped answering
    NONE;  // neither, or the failure says for itself what to do

    // A failure whose message is for the player, whatever caused it.
    static final class Told extends IOException {
        Told(String message, Throwable cause) { super(message, cause); }
    }

    private static final String[] FULL = { "ENOSPC", "No space left", "EDQUOT", "quota exceeded", "Quota exceeded" };
    private static final String[] LOST = { "EIO", "I/O error", "Input/output error", "ENODEV", "ENXIO", "No such device",
        "ENOTCONN", "endpoint is not connected", "EPIPE", "Broken pipe" };

    static Trouble of(Throwable error) {
        for (Throwable cause = error; cause != null && !(cause instanceof Told); cause = cause.getCause()) {
            if (says(cause, FULL)) return ROOM;
            if (says(cause, LOST)) return GONE;
        }
        return NONE;
    }

    private static boolean says(Throwable error, String[] words) {
        if (error.getMessage() != null) for (String word : words) if (error.getMessage().contains(word)) return true;
        return false;
    }
}
