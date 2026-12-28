/* PC-98 display: 16-colour graphics (four planes, two pages, the GRCG, the
 * analog palette and the graphics controller's scroll areas) with the text
 * layer over it. Text codes and attributes live in the caller's memory at
 * A0000h and A2000h. */
#include <stdio.h>
#include <string.h>

#include "machine.h"

static uint8_t planes[2][4][0x8000]; /* page, then blue, red, green, extension */
static uint8_t grcg_mode, grcg_tile[4], grcg_next;
static uint8_t shown, accessed;
static uint8_t palette[16][3], palette_index; /* green, red, blue, 0-15 */
/* Graphics controller parameter RAM; bytes 0-7 are two areas of the screen,
 * each a start address in words and a length in lines. Starts as one 400-line
 * area. */
static uint8_t pram[16] = {0, 0, 0, 0x19};
static int pram_next = -1;            /* -1 while no parameters are expected */
static uint8_t graphics_off, text_off;
static uint8_t simple_graphics;       /* attribute bit 4 draws blocks, not a line */

static int window(uint32_t a, int *plane, uint32_t *offset) {
    if (a >= 0xa8000 && a < 0xc0000) *plane = (int)((a - 0xa8000) >> 15);
    else if (a >= 0xe0000 && a < 0xe8000) *plane = 3;
    else return 0;
    *offset = a & 0x7fff;
    return 1;
}

int video_read(uint32_t a, uint8_t *value) {
    int plane;
    uint32_t offset;
    if (!window(a, &plane, &offset)) return 0;
    if ((grcg_mode & 0xc0) == 0x80) { /* tile compare: 1 where every enabled plane matches */
        uint8_t same = 0xff;
        for (int p = 0; p < 4; p++)
            if (!(grcg_mode >> p & 1)) same &= (uint8_t)~(planes[accessed][p][offset] ^ grcg_tile[p]);
        *value = same;
    } else {
        *value = planes[accessed][plane][offset];
    }
    return 1;
}

int video_write(uint32_t a, uint8_t value) {
    int plane;
    uint32_t offset;
    if (!window(a, &plane, &offset)) return 0;
    if (!(grcg_mode & 0x80)) {
        planes[accessed][plane][offset] = value;
        return 1;
    }
    uint8_t mask = grcg_mode & 0x40 ? value : 0xff; /* read-modify-write or tile write */
    for (int p = 0; p < 4; p++)
        if (!(grcg_mode >> p & 1))
            planes[accessed][p][offset] = (uint8_t)((planes[accessed][p][offset] & ~mask) | (grcg_tile[p] & mask));
    return 1;
}

int video_out(uint16_t port, uint8_t v) {
    switch (port) {
    case 0x68:
        if (v >> 1 == 0) simple_graphics = v & 1;
        else if (v >> 1 == 7) text_off = !(v & 1);
        else return 0;
        return 1;
    case 0xa2:
        pram_next = -1;
        if ((v & 0xf0) == 0x70) pram_next = v & 15;
        else if (v == 0x0d || v == 0x6b) graphics_off = 0;
        else if (v == 0x0c || v == 0x05) graphics_off = 1;
        else return 0;
        return 1;
    case 0xa0:
        if (pram_next < 0) return 0;
        pram[pram_next] = v;
        pram_next = pram_next < 15 ? pram_next + 1 : -1;
        return 1;
    case 0x7c: grcg_mode = v; grcg_next = 0; return 1;
    case 0x7e: grcg_tile[grcg_next++ & 3] = v; return 1;
    case 0xa4: shown = v & 1; return 1;
    case 0xa6: accessed = v & 1; return 1;
    case 0xa8: palette_index = v & 15; return 1;
    case 0xaa: palette[palette_index][0] = v & 15; return 1;
    case 0xac: palette[palette_index][1] = v & 15; return 1;
    case 0xae: palette[palette_index][2] = v & 15; return 1;
    }
    return 0;
}

/* Which of the shown page's 80-byte rows appears on screen line y. */
static uint32_t line_address(int y) {
    for (int area = 0, top = 0; area < 2; area++) {
        const uint8_t *a = pram + area * 4;
        int lines = (a[2] >> 4) | (a[3] & 0x3f) << 4;
        if (y < top + lines || area == 1)
            return (uint32_t)(((a[0] | a[1] << 8) & 0x3fff) * 2 + (y - top) * 80);
        top += lines;
    }
    return 0;
}

static void draw_graphics(uint8_t *rgb) {
    for (int y = 0; y < 400; y++) {
        uint32_t row = line_address(y);
        for (int x = 0; x < 640; x++) {
            uint32_t offset = (row + x / 8) & 0x7fff;
            int colour = 0;
            for (int p = 0; p < 4; p++) colour |= (planes[shown][p][offset] >> (7 - x % 8) & 1) << p;
            uint8_t *out = rgb + (y * 640 + x) * 3;
            out[0] = graphics_off ? 0 : palette[colour][1] * 17;
            out[1] = graphics_off ? 0 : palette[colour][0] * 17;
            out[2] = graphics_off ? 0 : palette[colour][2] * 17;
        }
    }
}

/* One line of a simple graphics cell: two columns of four blocks, the low four
 * bits of the code on the left and the high four on the right, top down. */
static uint8_t blocks(uint8_t code, int line) {
    int block = line / 4;
    return (uint8_t)((code >> block & 1 ? 0xf0 : 0) | (code >> (block + 4) & 1 ? 0x0f : 0));
}

static void draw_text(const uint8_t *mem, uint8_t *rgb) {
    const uint8_t *codes = mem + 0xa0000, *attributes = mem + 0xa2000;
    for (int row = 0; row < 25; row++) {
        uint16_t kanji = 0; /* set on the cell holding a character's right half */
        for (int column = 0; column < 80; column++) {
            int cell = row * 80 + column;
            uint16_t code = (uint16_t)(codes[cell * 2] | codes[cell * 2 + 1] << 8);
            uint8_t a = attributes[cell * 2];
            int right = kanji != 0;
            if (right) code = kanji;
            kanji = !right && kcg_is_wide(code) ? code : 0;
            if (!(a & 0x01)) continue; /* hidden */
            for (int line = 0; line < 16; line++) {
                uint8_t bits;
                if (a & 0x10 && simple_graphics) bits = blocks((uint8_t)code, line);
                else bits = kcg_text_row(code, right, line) | (a & 0x10 ? 0x08 : 0);
                if (a & 0x08 && line == 15) bits = 0xff;
                if (a & 0x04) bits = (uint8_t)~bits;
                for (int x = 0; x < 8; x++) {
                    if (!(bits & 0x80 >> x)) continue;
                    uint8_t *out = rgb + ((row * 16 + line) * 640 + column * 8 + x) * 3;
                    out[0] = a & 0x40 ? 255 : 0;
                    out[1] = a & 0x80 ? 255 : 0;
                    out[2] = a & 0x20 ? 255 : 0;
                }
            }
        }
    }
}

static void render_text(const uint8_t *mem, uint8_t *rgb) {
    memset(rgb, TEXT_NONE, 640 * 400 * 3);
    if (!text_off) draw_text(mem, rgb);
}

void video_render_layers(const uint8_t *mem, uint8_t *graphics, uint8_t *text) {
    draw_graphics(graphics);
    render_text(mem, text);
    /* Black text cells are how a game hides video memory it is not showing. */
    for (int i = 0; i < 640 * 400 * 3; i += 3)
        if (!text[i] && !text[i + 1] && !text[i + 2]) graphics[i] = graphics[i + 1] = graphics[i + 2] = 0;
}

void video_render(const uint8_t *mem, uint8_t rgb[640 * 400 * 3]) {
    draw_graphics(rgb);
    if (!text_off) draw_text(mem, rgb);
}

void video_save(const uint8_t *mem, const char *path) {
    static uint8_t rgb[640 * 400 * 3];
    FILE *f = fopen(path, "wb");
    if (!f) return;
    video_render(mem, rgb);
    fprintf(f, "P6\n640 400\n255\n");
    fwrite(rgb, 1, sizeof rgb, f);
    fclose(f);
}
