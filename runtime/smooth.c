/* Smooth pans. The game scrolls a picture by a few lines or columns several
 * times a second. When one picture is the last one moved up, down, left or
 * right, the positions in between are drawn from those two pictures at
 * SMOOTH_SCALE pixels per pixel along the movement, spread over the time the
 * step took. Pixels that hold their place while the rest moves, such as a
 * caption drawn on the picture, are not moved. Only real pixels are shown; a cut
 * is shown as it is. The display runs one step behind while a pan lasts.
 *
 * Both directions are handled as movement of "lines" across the pan: rows for a
 * vertical pan, columns for a horizontal one. */
#include <string.h>

#include "machine.h"

#define WIDTH 640
#define HEIGHT 400
#define PIXELS (WIDTH * HEIGHT)
#define LARGEST_STEP 8   /* lines */
#define LONGEST_GAP 30   /* frames between two steps of one pan */

enum { VERTICAL, HORIZONTAL };

/* Pictures are held as one word per pixel, so that a pixel is compared at once
 * and the compiler can compare many together. */
static uint32_t previous[PIXELS], current[PIXELS], next[PIXELS];
static uint8_t still[PIXELS]; /* pixels of the step that do not move */
static int axis;                  /* of the pan being drawn, or the last one */
static int distance, top, bottom; /* its step: lines, and the lines that move */
static int length, done, gap = LONGEST_GAP + 1; /* its frames, the frames drawn, frames since the last step */

static int lines_of(int a) { return a == VERTICAL ? HEIGHT : WIDTH; }
static int across_of(int a) { return a == VERTICAL ? WIDTH : HEIGHT; }
/* The pixel number of a place given along and across the movement. */
static int at(int a, int line, int across) {
    return a == VERTICAL ? line * WIDTH + across : across * WIDTH + line;
}

/* For every line of the new picture, the pixels that differ from the line
 * `offset` further along the old one. Lines with no such partner get the whole
 * width. The picture is walked row by row for either axis, as it lies in memory. */
static void differences(int a, const uint32_t *restrict new, const uint32_t *restrict old, int offset,
                        int *restrict count) {
    int lines = lines_of(a);
    int low = offset < 0 ? -offset : 0, high = offset > 0 ? lines - offset : lines;
    for (int line = 0; line < lines; line++) count[line] = line < low || line >= high ? across_of(a) : 0;
    if (a == VERTICAL)
        for (int y = low; y < high; y++) {
            const uint32_t *n = new + y * WIDTH, *o = old + (y + offset) * WIDTH;
            int sum = 0;
            for (int x = 0; x < WIDTH; x++) sum += n[x] != o[x];
            count[y] = sum;
        }
    else
        for (int y = 0; y < HEIGHT; y++) {
            const uint32_t *n = new + y * WIDTH, *o = old + y * WIDTH;
            for (int x = low; x < high; x++) count[x] += n[x] != o[x + offset];
        }
}

static int changed_lines(int a, const int *count, int *changed) {
    int n = 0;
    for (int line = 0; line < lines_of(a); line++)
        if (count[line]) changed[n++] = line;
    return n;
}

/* How far the new picture moved from the old one along an axis, and which lines
 * did; 0 if the change is anything else. A line has moved if three quarters of it
 * came from the line that far away and it fits there better than where it was. */
static int find_step(int a, const uint32_t *new, const uint32_t *old, int *first, int *end) {
    int changed[WIDTH], where[WIDTH], there[WIDTH];
    differences(a, new, old, 0, where);
    int count = changed_lines(a, where, changed), lines = lines_of(a), across = across_of(a);
    int best = 0, best_matches = 0;
    if (count < 40) return 0; /* too little changed to be a pan */
    for (int d = -LARGEST_STEP; d <= LARGEST_STEP; d++) {
        if (!d) continue;
        differences(a, new, old, d, there);
        int matches = 0, low = lines, high = -1;
        for (int i = 0; i < count; i++) {
            int line = changed[i];
            if (line + d < 0 || line + d >= lines) continue;
            if (there[line] > across / 4 || there[line] >= where[line]) continue;
            if (line < low) low = line;
            high = line;
            matches++;
        }
        if (matches > best_matches) best = d, best_matches = matches, *first = low, *end = high;
    }
    /* Most of what changed has to be explained by the movement. */
    return best_matches >= 40 && best_matches * 4 >= count * 3 ? best : 0;
}

/* The pixel shown at (line, across) of the picture as it was before the step. A
 * pixel that stayed still is not dragged along: the new picture shows what the
 * moving layer holds there. */
static uint32_t before(int line, int across) {
    int now = line - distance; /* the same pixel of the moving layer, after the step */
    if (line < top || line > bottom ||
        (still[at(axis, line, across)] && now >= 0 && now < lines_of(axis) && !still[at(axis, now, across)]))
        return current[at(axis, now, across)];
    return previous[at(axis, line, across)];
}

static void put(uint8_t *out, uint32_t pixel) {
    out[0] = (uint8_t)pixel;
    out[1] = (uint8_t)(pixel >> 8);
    out[2] = (uint8_t)(pixel >> 16);
}

/* The pixel of the output at place `across` of output line `u`; `source` is the
 * line of the old picture that shows there, or -1 where nothing moves. */
static uint32_t shown(int u, int source, int across) {
    int place = at(axis, u / SMOOTH_SCALE, across);
    return source >= 0 && !still[place] ? before(source, across) : current[place];
}

/* The line of the old picture that shows at output line u, or -1. */
static int source_of(int u, int shift, int moving) {
    int line = u / SMOOTH_SCALE, from = u + shift;
    int source = from >= 0 ? from / SMOOTH_SCALE : -1;
    return moving && line >= top && line <= bottom && source < lines_of(axis) ? source : -1;
}

static void draw(uint8_t *out, int shift, int moving) {
    if (axis == VERTICAL) {
        int last_line = -1, last_source = -1;
        for (int u = 0; u < HEIGHT * SMOOTH_SCALE; u++) {
            uint8_t *row = out + (size_t)u * WIDTH * 3;
            int line = u / SMOOTH_SCALE, source = source_of(u, shift, moving);
            if (line == last_line && source == last_source) {
                memcpy(row, row - WIDTH * 3, WIDTH * 3);
                continue;
            }
            for (int x = 0; x < WIDTH; x++) put(row + x * 3, shown(u, source, x));
            last_line = line;
            last_source = source;
        }
    } else {
        int source[WIDTH * SMOOTH_SCALE];
        for (int u = 0; u < WIDTH * SMOOTH_SCALE; u++) source[u] = source_of(u, shift, moving);
        for (int y = 0; y < HEIGHT; y++)
            for (int u = 0; u < WIDTH * SMOOTH_SCALE; u++, out += 3) put(out, shown(u, source[u], y));
    }
}

int smooth_frame(const uint8_t *graphics, uint8_t *out, int *width, int *height) {
    int stepped = 0;
    if (gap <= LONGEST_GAP) gap++;
    for (int i = 0; i < PIXELS; i++)
        next[i] = graphics[i * 3] | (uint32_t)graphics[i * 3 + 1] << 8 | (uint32_t)graphics[i * 3 + 2] << 16;
    int changed = memcmp(next, current, sizeof current) != 0;
    int first = 0, end = 0, d = 0, found = axis;
    /* The axis of the last pan is the likely one, so it is tried first. */
    for (int i = 0; changed && i < 2 && !d; i++) {
        found = i ? !axis : axis;
        d = find_step(found, next, current, &first, &end);
    }
    if (d) {
        memcpy(previous, current, sizeof current);
        memcpy(current, next, sizeof current);
        /* The first step of a pan has no known duration and is shown at once. */
        length = gap <= LONGEST_GAP && found == axis ? gap : 0;
        axis = found;
        distance = d;
        /* The lines that moved, together with those they moved out of. */
        top = d < 0 ? first + d : first;
        bottom = d > 0 ? end + d : end;
        for (int line = 0; line < lines_of(axis); line++)
            for (int x = 0; x < across_of(axis); x++) {
                int place = at(axis, line, x);
                still[place] = line >= top && line <= bottom && line + d >= 0 && line + d < lines_of(axis) &&
                               current[place] == previous[place] && current[place] != previous[at(axis, line + d, x)];
            }
        done = 0;
        gap = 0;
        stepped = 1;
    } else if (changed) {
        /* A change to less than half of the picture is drawn where it is and
         * leaves the pan running: captions come and go during pans, and a game
         * may write the next lines before it moves the picture. */
        int count[WIDTH], lines[WIDTH];
        differences(axis, next, current, 0, count);
        int cut = gap > LONGEST_GAP || changed_lines(axis, count, lines) * 2 > bottom - top + 1;
        for (int i = 0; i < PIXELS; i++)
            if (next[i] != current[i]) still[i] = 1;
        memcpy(current, next, sizeof current);
        if (cut) length = 0, gap = LONGEST_GAP + 1; /* ends the pan */
    }
    if (done < length) done++;
    int moving = done < length;
    int shift = moving ? (distance * SMOOTH_SCALE * done) / length : 0;
    *width = axis == VERTICAL ? WIDTH : WIDTH * SMOOTH_SCALE;
    *height = axis == VERTICAL ? HEIGHT * SMOOTH_SCALE : HEIGHT;
    draw(out, shift, moving);
    return stepped;
}
