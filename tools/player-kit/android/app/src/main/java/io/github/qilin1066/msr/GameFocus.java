package io.github.qilin1066.msr;

// Whether the game has been told that it is in front. Another window can keep Android's focus while the player plays (a
// handheld's floating panel, a chat bubble, the other half of a split screen), and the game stood still for as long.
// What a player does reaches a window only when it is meant for it, so a touch or a press that arrives puts the game in
// front again. (Without Android: GameFocusTest.)
final class GameFocus {
    private boolean told = true;

    void system(boolean has) { told = has; }

    // A touch or a press came: true if the game must be told that it is in front.
    boolean input() {
        if (told) return false;
        told = true;
        return true;
    }

    // A stick or cross pad pushed well over (a resting stick's drift isn't play). Not triggers or the right stick: on
    // some controllers those rest at an end.
    static boolean pushed(float value) { return Math.abs(value) > 0.5f; }
}
