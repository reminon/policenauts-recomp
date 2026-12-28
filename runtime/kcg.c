/* The PC-98 character ROM (ports A1h, A3h, A5h, A9h), loaded from the user's own
 * font.rom in the layout Neko Project II uses, and the characters the game
 * defines itself. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"

#define ROM_SIZE 0x46800
#define ANK8 0       /* 256 half-width 8x8 characters */
#define ANK16 0x800    /* 256 half-width 8x16 characters */
#define KANJI 0x1800   /* rows of 60h cells from 20h, each 16 left then 16 right bytes */
#define ROWS 0x5c

static uint8_t rom[ROM_SIZE];
static uint8_t user[2][0x80][32]; /* JIS rows 76h and 77h, left then right */
static uint8_t second, first, line; /* second JIS byte, first minus 20h, line and side */

void kcg_load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f || fread(rom, 1, ROM_SIZE, f) != ROM_SIZE || fgetc(f) != EOF) {
        fprintf(stderr, "%s is not a %d byte font.rom\n", path, ROM_SIZE);
        exit(1);
    }
    fclose(f);
}

/* The 32 bytes of the selected full-width character, or NULL if there is none. */
static uint8_t *glyph(void) {
    unsigned row = first & 0x7f, cell = second & 0x7f;
    if (row == 0x56 || row == 0x57) return user[row - 0x56][cell];
    if (row < 1 || row > ROWS || cell < 0x20) return NULL;
    return rom + KANJI + ((row - 1) * 0x60 + cell - 0x20) * 32;
}

uint8_t kcg_read(void) {
    int left = line & 0x20;
    if (!second) /* half width: the first-byte port holds the character code */
        return line & 0x10 ? 0 : rom[ANK16 + first * 16 + (line & 15)];
    unsigned row = first & 0x7f;
    const uint8_t *g = glyph();
    if (!g) return 0;
    if (row >= 0x09 && row < 0x0c) return left ? g[line & 15] : 0; /* half-width rows */
    return g[(left ? 0 : 16) + (line & 15)];
}

/* For the text layer: a code from text memory holds the ANK code, or the JIS
 * first byte minus 20h in the low byte and the second byte in the high byte. */
int kcg_is_wide(uint16_t code) {
    unsigned row = code & 0x7f;
    return code >> 8 && !(row >= 0x09 && row < 0x0c);
}

uint8_t kcg_text_row(uint16_t code, int right, int y) {
    if (!(code >> 8)) return rom[ANK16 + (code & 0xff) * 16 + y];
    unsigned row = code & 0x7f, cell = code >> 8 & 0x7f;
    if (row == 0x56 || row == 0x57) return user[row - 0x56][cell][(right ? 16 : 0) + y];
    if (row < 1 || row > ROWS || cell < 0x20) return 0;
    return rom[KANJI + ((row - 1) * 0x60 + cell - 0x20) * 32 + (right ? 16 : 0) + y];
}

int kcg_out(uint16_t port, uint8_t v) {
    switch (port) {
    case 0xa1: second = v; return 1;
    case 0xa3: first = v; return 1;
    case 0xa5: line = v; return 1;
    case 0xa9: {
        unsigned row = first & 0x7f;
        if (second && (row == 0x56 || row == 0x57)) glyph()[(line & 0x20 ? 0 : 16) + (line & 15)] = v;
        return 1;
    }
    }
    return 0;
}

/* BIOS read of a character: two bytes giving width in 8 dot units and height
 * in 8 line units, then the pattern, left and right bytes alternating for full
 * width. Returns the number of bytes written. */
int kcg_bios_read(uint16_t code, uint8_t out[34]) {
    unsigned high = code >> 8;
    out[0] = out[1] = 1;
    if (!high) {
        memcpy(out + 2, rom + ANK8 + (code & 0xff) * 8, 8);
        return 10;
    }
    out[0] = 2;
    if (high == 0x80 || (high >= 0x29 && high <= 0x2b)) {
        out[1] = 1;
        for (int y = 0; y < 16; y++) {
            out[2 + y] = high == 0x80 ? rom[ANK16 + (code & 0xff) * 16 + y]
                                      : kcg_text_row((uint16_t)((high - 0x20) | (code & 0x7f) << 8), 0, y);
        }
        out[0] = 1;
        out[1] = 2;
        return 18;
    }
    out[1] = 2;
    uint16_t cell = (uint16_t)(((high - 0x20) & 0x7f) | (code & 0x7f) << 8);
    for (int y = 0; y < 16; y++) {
        out[2 + y * 2] = kcg_text_row(cell, 0, y);
        out[3 + y * 2] = kcg_text_row(cell, 1, y);
    }
    return 34;
}

/* BIOS definition of a user character: the pattern is left, right for each line. */
int kcg_define(uint16_t code, const uint8_t pattern[32]) {
    unsigned row = code >> 8, cell = code & 0x7f;
    if (row != 0x76 && row != 0x77) return 0;
    for (int i = 0; i < 16; i++) {
        user[row - 0x76][cell][i] = pattern[i * 2];
        user[row - 0x76][cell][16 + i] = pattern[i * 2 + 1];
    }
    return 1;
}
