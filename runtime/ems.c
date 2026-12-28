/* LIM EMS 4.0, the part of it games use: a 64 KiB page frame at C000h whose four
 * 16 KiB windows can show any allocated page. The windows are real aliases of the
 * pages, so mapping one page twice behaves as on hardware. */
#include <string.h>

#include "machine.h"

#define PAGES 512
#define HANDLES 64
#define FRAME 0xc000u

static uint8_t pages[PAGES][0x4000];
static int owner[PAGES];                  /* handle, 0 = free */
static int in_use[HANDLES];
static int map[4] = {-1, -1, -1, -1};     /* physical page shown in each window */
static int saved[HANDLES][4];
static char names[HANDLES][8];

uint8_t *ems_window(uint32_t a) {
    if (a < FRAME * 16 || a >= FRAME * 16 + 0x10000) return NULL;
    int page = map[(a >> 14) & 3];
    return page < 0 ? NULL : &pages[page][a & 0x3fff];
}

static int logical(int handle, int number) {
    for (int p = 0; p < PAGES; p++)
        if (owner[p] == handle && number-- == 0) return p;
    return -1;
}
static int free_pages(void) {
    int n = 0;
    for (int p = 0; p < PAGES; p++) n += !owner[p];
    return n;
}

void ems_interrupt(cpu *c) {
    uint8_t ah = (uint8_t)hi_get(c, AX), al = (uint8_t)c->r[AX];
    int handle = (int)(c->r[DX] & 0xffff), status = 0;
    int count = (int)(c->r[BX] & 0xffff);
    switch (ah) {
    case 0x40: break;
    case 0x41: reg_set(c, BX, 2, FRAME); break;
    case 0x42: reg_set(c, BX, 2, (uint32_t)free_pages()); reg_set(c, DX, 2, PAGES); break;
    case 0x43: {
        int h = 1;
        while (h < HANDLES && in_use[h]) h++;
        if (h == HANDLES) { status = 0x85; break; }
        if (count > PAGES) { status = 0x87; break; }
        if (count > free_pages()) { status = 0x88; break; }
        in_use[h] = 1;
        for (int p = 0; count; p++)
            if (!owner[p]) { owner[p] = h; count--; }
        reg_set(c, DX, 2, (uint32_t)h);
        break;
    }
    case 0x44: {
        if (al > 3) { status = 0x8b; break; }
        if (count == 0xffff) { map[al] = -1; break; }
        if (handle >= HANDLES || !in_use[handle]) { status = 0x83; break; }
        int page = logical(handle, count);
        if (page < 0) { status = 0x8a; break; }
        map[al] = page;
        break;
    }
    case 0x45:
        if (handle >= HANDLES || !in_use[handle]) { status = 0x83; break; }
        for (int p = 0; p < PAGES; p++)
            if (owner[p] == handle) owner[p] = 0;
        in_use[handle] = 0;
        memset(names[handle], 0, sizeof names[handle]);
        break;
    case 0x46: reg_set(c, AX, 1, 0x40); break;
    case 0x47:
        if (handle >= HANDLES) { status = 0x83; break; }
        memcpy(saved[handle], map, sizeof map);
        break;
    case 0x48:
        if (handle >= HANDLES) { status = 0x83; break; }
        memcpy(map, saved[handle], sizeof map);
        break;
    case 0x4c: { /* pages held by a handle */
        if (handle >= HANDLES || !in_use[handle]) { status = 0x83; break; }
        int pages = 0;
        for (int i = 0; i < PAGES; i++) pages += owner[i] == handle;
        reg_set(c, BX, 2, (uint32_t)pages);
        break;
    }
    case 0x4e: { /* page map saved in the caller's memory: four page numbers */
        if (al == 3) { reg_set(c, AX, 1, sizeof(uint16_t) * 4); break; }
        if (al > 3) { status = 0x84; break; }
        int old[4];
        memcpy(old, map, sizeof old);
        if (al == 1 || al == 2)
            for (int i = 0; i < 4; i++) {
                int page = (int)rd(c, c->s[DS], (c->r[SI] + (uint32_t)i * 2) & 0xffff, 2);
                map[i] = page < PAGES ? page : -1;
            }
        if (al == 0 || al == 2)
            for (int i = 0; i < 4; i++)
                wr(c, c->s[ES], (c->r[DI] + (uint32_t)i * 2) & 0xffff, 2, old[i] < 0 ? 0xffffu : (uint32_t)old[i]);
        break;
    }
    case 0x53: /* get or set a handle's name */
        if (al > 1) { status = 0x8f; break; }
        if (handle >= HANDLES || !in_use[handle]) { status = 0x83; break; }
        for (int i = 0; i < 8; i++) {
            if (al == 0) wr(c, c->s[ES], (c->r[DI] + (uint32_t)i) & 0xffff, 1, (uint8_t)names[handle][i]);
            else names[handle][i] = (char)rd(c, c->s[DS], (c->r[SI] + (uint32_t)i) & 0xffff, 1);
        }
        break;
    case 0x54: { /* search for a handle by name */
        if (al != 1) halt(c, "EMS function AH=54h AL=%02xh is not implemented", al);
        char wanted[8];
        for (int i = 0; i < 8; i++) wanted[i] = (char)rd(c, c->s[DS], (c->r[SI] + (uint32_t)i) & 0xffff, 1);
        status = 0xa0;
        for (int h = 1; h < HANDLES; h++)
            if (in_use[h] && !memcmp(names[h], wanted, 8)) { reg_set(c, DX, 2, (uint32_t)h); status = 0; break; }
        break;
    }
    case 0x58: /* mappable physical pages: segment, number */
        if (al == 0)
            for (int i = 0; i < 4; i++) {
                wr(c, c->s[ES], (c->r[DI] + (uint32_t)i * 4) & 0xffff, 2, FRAME + (uint32_t)i * 0x400);
                wr(c, c->s[ES], (c->r[DI] + (uint32_t)i * 4 + 2) & 0xffff, 2, (uint32_t)i);
            }
        reg_set(c, CX, 2, 4);
        break;
    default:
        halt(c, "EMS function AH=%02xh AL=%02xh is not implemented", ah, al);
    }
    hi_set(c, AX, (uint32_t)status);
}
