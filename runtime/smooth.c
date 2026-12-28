/* Smooth pans. The game scrolls a picture by a few lines several times a second.
 * When one picture is the last one moved up or down, the positions in between
 * are drawn from those two pictures at SMOOTH_SCALE rows per line, spread over
 * the time the step took. Pixels that hold their place while the rest moves,
 * such as a caption drawn on the picture, are not moved. Only real pixels are
 * shown; a cut is shown as it is. The display runs one step behind while a pan
 * lasts. */
#include <string.h>

#include "machine.h"

#define WIDTH 640
#define HEIGHT 400
#define ROW (WIDTH * 3)
#define LARGEST_STEP 8   /* lines */
#define LONGEST_GAP 30   /* frames between two steps of one pan */

static uint8_t previous[HEIGHT * ROW], current[HEIGHT * ROW];
static uint8_t still[HEIGHT][WIDTH]; /* pixels of the step that do not move */
static int distance, top, bottom;  /* the step being drawn: lines, and the rows that move */
static int length, done, gap = LONGEST_GAP + 1; /* its frames, the frames drawn, frames since the last step */

static int same(const uint8_t *a, const uint8_t *b) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2]; }

/* Pixels of one row that differ from another. */
static int differences(const uint8_t *a, const uint8_t *b) {
    int n = 0;
    for (int x = 0; x < WIDTH; x++) n += !same(a + x * 3, b + x * 3);
    return n;
}

/* How far the new picture moved from the old one, and which rows did; 0 if the
 * change is anything else. A row has moved if three quarters of it came from
 * the row that far away and it fits there better than where it was. */
static int find_step(const uint8_t *next, const uint8_t *last, const int *changed, int count,
                     int *first, int *end) {
    int best = 0, best_matches = 0, where[HEIGHT];
    for (int i = 0; i < count; i++) where[i] = differences(next + changed[i] * ROW, last + changed[i] * ROW);
    for (int d = -LARGEST_STEP; d <= LARGEST_STEP; d++) {
        if (!d) continue;
        int matches = 0, low = HEIGHT, high = -1;
        for (int i = 0; i < count; i++) {
            int y = changed[i];
            if (y + d < 0 || y + d >= HEIGHT) continue;
            int moved = differences(next + y * ROW, last + (y + d) * ROW);
            if (moved > WIDTH / 4 || moved >= where[i]) continue;
            if (y < low) low = y;
            high = y;
            matches++;
        }
        if (matches > best_matches) best = d, best_matches = matches, *first = low, *end = high;
    }
    /* Most of what changed has to be explained by the movement. */
    return best_matches >= 40 && best_matches * 4 >= count * 3 ? best : 0;
}

/* The pixel shown at (x, line) of the picture as it was before the step. A
 * pixel that stayed still is not dragged along: the new picture shows what the
 * moving layer holds there. */
static const uint8_t *before(int x, int line) {
    int now = line - distance; /* the same pixel of the moving layer, after the step */
    if (line < top || line > bottom || (still[line][x] && now >= 0 && now < HEIGHT && !still[now][x]))
        return current + (now * WIDTH + x) * 3;
    return previous + (line * WIDTH + x) * 3;
}

int smooth_frame(const uint8_t *graphics, uint8_t *out) {
    int stepped = 0;
    if (gap <= LONGEST_GAP) gap++;
    int changed[HEIGHT], count = 0;
    for (int y = 0; y < HEIGHT; y++)
        if (memcmp(graphics + y * ROW, current + y * ROW, ROW)) changed[count++] = y;
    int first = 0, end = 0;
    int d = count ? find_step(graphics, current, changed, count, &first, &end) : 0;
    if (d) {
        memcpy(previous, current, sizeof current);
        memcpy(current, graphics, sizeof current);
        /* The first step of a pan has no known duration and is shown at once. */
        length = gap <= LONGEST_GAP ? gap : 0;
        distance = d;
        /* The rows that moved, together with those they moved out of. */
        top = d < 0 ? first + d : first;
        bottom = d > 0 ? end + d : end;
        for (int y = 0; y < HEIGHT; y++)
            for (int x = 0; x < WIDTH; x++) {
                const uint8_t *pixel = current + (y * WIDTH + x) * 3;
                still[y][x] = y >= top && y <= bottom && y + d >= 0 && y + d < HEIGHT &&
                              same(pixel, previous + (y * WIDTH + x) * 3) &&
                              !same(pixel, previous + ((y + d) * WIDTH + x) * 3);
            }
        done = 0;
        gap = 0;
        stepped = 1;
    } else if (count) {
        /* A change to less than half of the picture is drawn where it is and
         * leaves the pan running: captions come and go during pans, and a game
         * may write the next lines before it moves the picture. */
        int cut = gap > LONGEST_GAP || count * 2 > bottom - top + 1;
        for (int i = 0; i < count; i++) {
            int y = changed[i];
            for (int x = 0; x < WIDTH; x++)
                if (!same(graphics + (y * WIDTH + x) * 3, current + (y * WIDTH + x) * 3)) still[y][x] = 1;
            memcpy(current + y * ROW, graphics + y * ROW, ROW);
        }
        if (cut) length = 0, gap = LONGEST_GAP + 1; /* ends the pan */
    }
    if (done < length) done++;
    int moving = done < length;
    int shift = moving ? (distance * SMOOTH_SCALE * done) / length : 0;
    for (int row = 0; row < HEIGHT * SMOOTH_SCALE; row++) {
        int y = row / SMOOTH_SCALE;
        uint8_t *line = out + row * ROW;
        memcpy(line, current + y * ROW, ROW);
        if (!moving || y < top || y > bottom) continue;
        int at = row + shift;
        int source = at >= 0 ? at / SMOOTH_SCALE : -1;
        if (source < 0 || source >= HEIGHT) continue;
        for (int x = 0; x < WIDTH; x++)
            if (!still[y][x]) memcpy(line + x * 3, before(x, source), 3);
    }
    return stepped;
}
