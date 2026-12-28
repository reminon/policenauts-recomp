/* INT 18h: the PC-98 keyboard and screen BIOS. */
#include <stdio.h>

#include "machine.h"

void bios_interrupt(cpu *c) {
    uint8_t ah = (uint8_t)hi_get(c, AX);
    switch (ah) {
    case 0x01:                                                  /* look at the next key */
    case 0x05: {                                                /* take the next key */
        uint16_t word = 0;
        int found = keyboard_peek(&word);
        if (found) reg_set(c, AX, 2, word);
        hi_set(c, BX, (uint32_t)found);
        if (found && ah == 0x05) keyboard_drop();
        break;
    }
    case 0x02: reg_set(c, AX, 1, keyboard_group(0x0e)); break; /* shift keys */
    case 0x03: break;                                           /* keyboard reset */
    case 0x04: hi_set(c, AX, keyboard_group((uint8_t)c->r[AX])); break;
    case 0x0b: reg_set(c, AX, 1, 0); break;                     /* text mode: 80x25 */
    case 0x0a: case 0x0c: case 0x0d: case 0x11: case 0x12: case 0x13: break; /* text mode and cursor */
    case 0x16:                                                  /* clear text VRAM */
        for (int i = 0; i < 0x1000; i++) {
            c->mem[0xa0000 + i * 2] = (uint8_t)c->r[DX];
            c->mem[0xa0000 + i * 2 + 1] = 0;
            c->mem[0xa2000 + i * 2] = (uint8_t)hi_get(c, DX);
        }
        break;
    case 0x40: case 0x41: case 0x42: break;                     /* graphics on, off, mode */
    case 0x14: { /* read character DX into the buffer at BX:CX */
        uint8_t glyph[34];
        int n = kcg_bios_read((uint16_t)c->r[DX], glyph);
        for (int i = 0; i < n; i++) wr(c, (uint16_t)c->r[BX], (c->r[CX] + (uint32_t)i) & 0xffff, 1, glyph[i]);
        break;
    }
    case 0x1a: { /* define character DX from the pattern at BX:CX (two size bytes first) */
        uint8_t pattern[32];
        for (int i = 0; i < 32; i++)
            pattern[i] = (uint8_t)rd(c, (uint16_t)c->r[BX], (c->r[CX] + 2u + (uint32_t)i) & 0xffff, 1);
        if (!kcg_define((uint16_t)c->r[DX], pattern))
            halt(c, "INT 18h AH=1Ah: %04x is not a user character", (uint16_t)c->r[DX]);
        break;
    }
    case 0x1b: break;                                           /* character ROM access mode */
    case 0x28: case 0x29: break; /* the game calls these around a change of screen mode;
                                  * Neko Project II's BIOS (bios18.c) does nothing for them */
    default:
        halt(c, "INT 18h AH=%02xh is not implemented", ah);
    }
}
