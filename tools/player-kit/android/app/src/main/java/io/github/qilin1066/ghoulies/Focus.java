package io.github.qilin1066.ghoulies;

// Whether the game has been told that it is in front, decided without Android. Another window can keep Android's focus
// while the player plays (a handheld's floating panel, a chat bubble, the other half of a split screen): the game then
// stood still, or took no control, for as long. A touch goes to the window it lands on, so one that arrives puts the game
// in front again. (Android sends keys and a controller to the window that has the focus: only a touch does it, as a rule.)
final class Focus {
    private boolean told = true;

    void system(boolean has) { told = has; }

    // A touch or a press came: true if the game must be told that it is in front.
    boolean input() {
        if (told) return false;
        return told = true;
    }
}
