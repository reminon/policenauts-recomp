/* The touch screen as the bus mouse. Dragging moves and tapping clicks, as on a
 * trackpad. A tap may also point: while the game shows its cursor, the mouse is
 * moved until the cursor is under the finger and then clicked. The game's menus
 * without a cursor read how far the mouse moved, so a tap moves nothing there.
 * The game reads at most 127 counts at a time, so movement is handed over in
 * steps. */
#include "machine.h"

#define STEP 100
#define CLICK_FRAMES 6
#define SETTLE_FRAMES 4 /* for the game to see what is under the cursor */
#define TRIES 40        /* give up aiming: something else holds the cursor */

/* In ITP.EXE's data segment: the cursor's position in screen pixels, and
 * whether it is shown (its hide count is zero). */
#define GAME_DATA 0x22760
#define CURSOR_X 0x54bc
#define CURSOR_Y 0x54be
#define CURSOR_SHOWN 0x535c

static int owed_x, owed_y;
static int click[2]; /* frames still to hold */

static int step_of(int v) { return v > STEP ? STEP : v < -STEP ? -STEP : v; }

void pointer_move(int dx, int dy) {
    owed_x += dx;
    owed_y += dy;
}

void pointer_click(int button) { click[button & 1] = CLICK_FRAMES; }

static int aim_x, aim_y, aiming, settling; /* aiming: tries left */

void pointer_tap(int x, int y) {
    aim_x = x;
    aim_y = y;
    aiming = TRIES;
    settling = 0;
}

static int word(const uint8_t *mem, int at) {
    return (int16_t)(mem[GAME_DATA + at] | mem[GAME_DATA + at + 1] << 8);
}

/* Returns 1 while the tap is still on its way. */
static int aim(const uint8_t *mem) {
    if (word(mem, CURSOR_SHOWN) == 1) {
        int dx = aim_x - word(mem, CURSOR_X), dy = aim_y - word(mem, CURSOR_Y);
        if ((dx || dy) && aiming > 1) {
            aiming--;
            mouse_move(step_of(dx), step_of(dy));
            settling = SETTLE_FRAMES;
            return 1;
        }
        if (settling) {
            settling--;
            return 1;
        }
    }
    aiming = 0;
    pointer_click(0);
    return 0;
}

void pointer_frame(const uint8_t *mem) {
    if (!mouse_idle()) return; /* the last step has not been read yet */
    if (owed_x || owed_y) { /* arrive before clicking */
        int dx = step_of(owed_x), dy = step_of(owed_y);
        owed_x -= dx;
        owed_y -= dy;
        mouse_move(dx, dy);
        return;
    }
    if (aiming && aim(mem)) return;
    mouse_buttons(click[0] > 0, click[1] > 0);
    for (int b = 0; b < 2; b++)
        if (click[b]) click[b]--;
}
