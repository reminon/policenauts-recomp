/* The parts of DOS, the drivers and the PC-98 BIOS the game asks for. Anything
 * not handled stops the run with its name, so nothing is silently faked. */
#define _GNU_SOURCE /* FNM_CASEFOLD */
#include <ctype.h>
#include <dirent.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "machine.h"

#define ARENA_END 0xa000u
#define ENV_SEG (PSP_SEG - 0x20u)
#define FILES 20

static const char *floppy_dir, *save_dir;
/* An open handle: a host file, a file on the CD, or a driver's device name. */
static struct handle {
    FILE *file;
    const char *device;
    int cd;
    uint32_t sector, size, position;
} handles[FILES];
static uint16_t dta_seg = PSP_SEG, dta_off = 0x80;
static struct { uint16_t seg, size; int used; } blocks[64];
static int block_count;
static uint8_t service_seen[256][256];

static void set_al(cpu *c, uint8_t v) { reg_set(c, AX, 1, v); }
static void set_ax(cpu *c, uint16_t v) { reg_set(c, AX, 2, v); }
static void fail(cpu *c, uint16_t code) { set_ax(c, code); c->cf = 1; }

static void asciiz(cpu *c, uint16_t seg, uint16_t off, char *out, size_t size) {
    size_t n = 0;
    while (n + 1 < size && *linear(c, seg, off)) out[n++] = (char)*linear(c, seg, off++);
    out[n] = 0;
}

/* Find a DOS path below a host directory, ignoring case. */
static int resolve(const char *root, const char *dos, char *out, size_t size) {
    snprintf(out, size, "%s", root);
    while (*dos) {
        while (*dos == '\\' || *dos == '/') dos++;
        if (!*dos) break;
        char name[64];
        size_t n = strcspn(dos, "\\/");
        if (n >= sizeof name) return 0;
        memcpy(name, dos, n);
        name[n] = 0;
        dos += n;
        if (!strcmp(name, ".")) continue;
        if (!strcmp(name, "..")) return 0;
        DIR *d = opendir(out);
        if (!d) return 0;
        struct dirent *e;
        while ((e = readdir(d)) && strcasecmp(e->d_name, name)) {}
        if (!e) { closedir(d); return 0; }
        size_t used = strlen(out);
        snprintf(out + used, size - used, "/%s", e->d_name);
        closedir(d);
    }
    return 1;
}

static int on_cd(const char *dos) { return dos[0] && dos[1] == ':' && toupper((unsigned char)dos[0]) == 'Q'; }
static int is_open(uint16_t h) { return h < FILES && (handles[h].file || handles[h].cd || handles[h].device); }

/* Drive Q: is the CD. Everything else is the floppy, with saves kept apart. */
static int open_dos(const char *dos, const char *mode, int create, struct handle *h) {
    char path[1024];
    uint8_t record[256];
    int cd = on_cd(dos);
    memset(h, 0, sizeof *h);
    if (dos[0] && dos[1] == ':') dos += 2;
    if (cd) {
        if (create || !cdrom_find(dos, record) || record[25] & 2) return 0;
        h->cd = 1;
        h->sector = (uint32_t)record[2] | (uint32_t)record[3] << 8 | (uint32_t)record[4] << 16;
        h->size = (uint32_t)record[10] | (uint32_t)record[11] << 8 | (uint32_t)record[12] << 16 |
                  (uint32_t)record[13] << 24;
        return 1;
    }
    if (resolve(save_dir, dos, path, sizeof path)) h->file = fopen(path, mode);
    else if (create) {
        const char *name = strrchr(dos, '\\');
        snprintf(path, sizeof path, "%s/%s", save_dir, name ? name + 1 : dos);
        h->file = fopen(path, "w+b");
    } else if (resolve(floppy_dir, dos, path, sizeof path)) h->file = fopen(path, "rb");
    return h->file != NULL;
}

/* FindFirst and FindNext. The matches are gathered at once; the DTA holds which
 * one comes next. Only host directories are searched: saves, then the floppy. */
static struct found { char name[13]; uint32_t size; } matches[256];
static int match_count;

static char pattern[64];

static void add_match(const char *name, uint32_t size) {
    if (strlen(name) > 12 || name[0] == '.' || match_count == 256 || fnmatch(pattern, name, FNM_CASEFOLD)) return;
    for (int i = 0; i < match_count; i++)
        if (!strcasecmp(matches[i].name, name)) return;
    for (int i = 0; i <= (int)strlen(name); i++) matches[match_count].name[i] = (char)toupper((unsigned char)name[i]);
    matches[match_count++].size = size;
}

static void search(const char *dos) {
    int cd = on_cd(dos);
    if (dos[0] && dos[1] == ':') dos += 2;
    const char *slash = strrchr(dos, '\\');
    char directory[256] = "";
    if (slash) snprintf(directory, sizeof directory, "%.*s", (int)(slash - dos), dos);
    snprintf(pattern, sizeof pattern, "%.63s", slash ? slash + 1 : dos);
    size_t n = strlen(pattern);
    if (n >= 2 && !strcmp(pattern + n - 2, ".*")) strcpy(pattern + n - 2, "*"); /* *.* matches no dot */
    match_count = 0;
    if (cd) {
        cdrom_list(directory, add_match);
        return;
    }
    const char *roots[] = {save_dir, floppy_dir};
    for (int r = 0; r < 2; r++) {
        char path[1024], file[1400];
        if (!resolve(roots[r], directory, path, sizeof path)) continue;
        DIR *d = opendir(path);
        struct dirent *e;
        while (d && (e = readdir(d))) {
            struct stat info;
            snprintf(file, sizeof file, "%s/%s", path, e->d_name);
            if (!stat(file, &info) && S_ISREG(info.st_mode)) add_match(e->d_name, (uint32_t)info.st_size);
        }
        if (d) closedir(d);
    }
}

static void next_match(cpu *c) {
    uint16_t index = (uint16_t)rd(c, dta_seg, dta_off, 2);
    if (index >= match_count) { fail(c, 18); return; }
    wr(c, dta_seg, dta_off, 2, index + 1u);
    wr(c, dta_seg, dta_off + 0x15u, 1, 0x20);
    wr(c, dta_seg, dta_off + 0x16u, 2, 0);
    wr(c, dta_seg, dta_off + 0x18u, 2, (1996 - 1980) << 9 | 1 << 5 | 1);
    wr(c, dta_seg, dta_off + 0x1au, 4, matches[index].size);
    for (int i = 0; i < 13; i++) wr(c, dta_seg, dta_off + 0x1eu + (uint32_t)i, 1, (uint8_t)matches[index].name[i]);
    set_ax(c, 0);
}

static int free_block(uint16_t wanted, uint16_t *seg, uint16_t *largest) {
    uint16_t at = PSP_SEG;
    *largest = 0;
    for (int i = 0; i <= block_count; i++) {
        uint16_t end = i < block_count ? (uint16_t)(blocks[i].seg - 1) : ARENA_END;
        uint16_t room = end > at + 1 ? (uint16_t)(end - at - 1) : 0;
        if (room > *largest) *largest = room;
        if (wanted && room >= wanted) { *seg = (uint16_t)(at + 1); return i; }
        if (i < block_count) at = (uint16_t)(blocks[i].seg + blocks[i].size);
    }
    return -1;
}

static void memory_service(cpu *c, uint8_t ah) {
    uint16_t wanted = (uint16_t)c->r[BX], seg = c->s[ES], largest;
    if (ah == 0x48) {
        int at = free_block(wanted ? wanted : 1, &seg, &largest);
        if (at < 0 || block_count == 64) { reg_set(c, BX, 2, largest); fail(c, 8); return; }
        memmove(blocks + at + 1, blocks + at, (size_t)(block_count - at) * sizeof *blocks);
        blocks[at].seg = seg;
        blocks[at].size = wanted;
        block_count++;
        set_ax(c, seg);
        return;
    }
    for (int i = 0; i < block_count; i++) {
        if (blocks[i].seg != seg) continue;
        if (ah == 0x49) {
            memmove(blocks + i, blocks + i + 1, (size_t)(--block_count - i) * sizeof *blocks);
            return;
        }
        uint16_t limit = i + 1 < block_count ? (uint16_t)(blocks[i + 1].seg - 1) : ARENA_END;
        if (seg + wanted > limit) { reg_set(c, BX, 2, (uint16_t)(limit - seg)); fail(c, 8); return; }
        blocks[i].size = wanted;
        return;
    }
    fail(c, 9);
}

static void dos(cpu *c) {
    uint8_t ah = (uint8_t)hi_get(c, AX), al = (uint8_t)c->r[AX];
    uint16_t bx = (uint16_t)c->r[BX], cx = (uint16_t)c->r[CX], dx = (uint16_t)c->r[DX];
    char name[256];
    c->cf = 0;
    switch (ah) {
    case 0x02: putchar((int)(dx & 0xff)); break;
    case 0x09:
        for (uint16_t o = dx; *linear(c, c->s[DS], o) != '$'; o++) putchar(*linear(c, c->s[DS], o));
        break;
    case 0x0e: set_al(c, 26); break;
    case 0x19: set_al(c, 0); break;
    case 0x1a: dta_seg = c->s[DS]; dta_off = dx; break;
    case 0x25: {
        uint8_t *v = linear(c, 0, (uint16_t)(al * 4));
        v[0] = (uint8_t)dx; v[1] = (uint8_t)(dx >> 8);
        v[2] = (uint8_t)c->s[DS]; v[3] = (uint8_t)(c->s[DS] >> 8);
        printf("vector %02x set to %04x:%04x\n", al, c->s[DS], dx);
        break;
    }
    case 0x2a: reg_set(c, CX, 2, 1996); reg_set(c, DX, 2, 0x0101); set_al(c, 1); break;
    case 0x2c: reg_set(c, CX, 2, 0); reg_set(c, DX, 2, 0); break;
    case 0x2f: c->s[ES] = dta_seg; reg_set(c, BX, 2, dta_off); break;
    case 0x30: set_ax(c, 0x0005); reg_set(c, BX, 2, 0); reg_set(c, CX, 2, 0); break;
    case 0x33: if (al == 0) reg_set(c, DX, 1, 0); break;
    case 0x34: c->s[ES] = PSP_SEG; reg_set(c, BX, 2, 0x70); break; /* InDOS flag, always 0 */
    case 0x35: {
        uint8_t *v = linear(c, 0, (uint16_t)(al * 4));
        reg_set(c, BX, 2, (uint16_t)(v[0] | v[1] << 8));
        c->s[ES] = (uint16_t)(v[2] | v[3] << 8);
        break;
    }
    case 0x3b: break;
    case 0x3c:
    case 0x3d: {
        asciiz(c, c->s[DS], dx, name, sizeof name);
        int slot = 5;
        while (slot < FILES && is_open((uint16_t)slot)) slot++;
        if (slot == FILES) { fail(c, 4); break; }
        struct handle *h = &handles[slot];
        const char *device = !strcasecmp(name, "AVSDRV$$") ? "AVSDRV$$"
                             : !strcasecmp(name, "EMMXXXX0") ? "EMMXXXX0" : NULL;
        if (device) {
            h->device = device;
        } else {
            int ok = open_dos(name, ah == 0x3c ? "w+b" : (al & 3) ? "r+b" : "rb", ah == 0x3c, h);
            printf("open %s -> %s\n", name, ok ? "ok" : "not found");
            if (!ok) { fail(c, 2); break; }
        }
        set_ax(c, (uint16_t)slot);
        break;
    }
    case 0x3e:
        if (!is_open(bx)) { if (bx > 4) fail(c, 6); break; }
        if (handles[bx].file) fclose(handles[bx].file);
        memset(&handles[bx], 0, sizeof handles[bx]);
        break;
    case 0x3f:
    case 0x40: {
        uint16_t o = dx;
        static uint8_t buffer[0x10000];
        size_t done = 0;
        if (bx < 5) {
            if (ah == 0x40) for (; done < cx; done++) putchar(*linear(c, c->s[DS], o++));
            set_ax(c, (uint16_t)done);
            break;
        }
        struct handle *h = &handles[bx < FILES ? bx : 0];
        if (bx >= FILES || (!h->file && !h->cd)) { fail(c, 6); break; }
        if (ah == 0x40) {
            if (!h->file) { fail(c, 5); break; }
            for (size_t i = 0; i < cx; i++) buffer[i] = (uint8_t)rd(c, c->s[DS], (uint16_t)(o + i), 1);
            fseek(h->file, 0, SEEK_CUR);
            done = fwrite(buffer, 1, cx, h->file);
        } else {
            if (h->cd) {
                size_t left = h->position < h->size ? h->size - h->position : 0;
                done = cdrom_read(h->sector, h->position, buffer, cx < left ? cx : left);
                h->position += (uint32_t)done;
            } else {
                fseek(h->file, 0, SEEK_CUR);
                done = fread(buffer, 1, cx, h->file);
            }
            /* Through wr, so that reads into video or expanded memory land there. */
            for (size_t i = 0; i < done; i++) wr(c, c->s[DS], (uint16_t)(o + i), 1, buffer[i]);
        }
        set_ax(c, (uint16_t)done);
        break;
    }
    case 0x42: {
        struct handle *h = &handles[bx < FILES ? bx : 0];
        if (bx >= FILES || (!h->file && !h->cd)) { fail(c, 6); break; }
        long offset = (int32_t)((uint32_t)cx << 16 | dx), at;
        if (h->cd) {
            at = offset + (al == 0 ? 0 : al == 1 ? (long)h->position : (long)h->size);
            if (at < 0) { fail(c, 25); break; }
            h->position = (uint32_t)at;
        } else {
            if (fseek(h->file, offset, al == 0 ? SEEK_SET : al == 1 ? SEEK_CUR : SEEK_END)) { fail(c, 25); break; }
            at = ftell(h->file);
        }
        set_ax(c, (uint16_t)at);
        reg_set(c, DX, 2, (uint16_t)(at >> 16));
        break;
    }
    case 0x41: { /* only files the game itself created can be deleted */
        asciiz(c, c->s[DS], dx, name, sizeof name);
        char path[1024];
        const char *dos = name[0] && name[1] == ':' ? name + 2 : name;
        if (!resolve(save_dir, dos, path, sizeof path) || remove(path)) fail(c, 2);
        break;
    }
    case 0x43: {
        if (al != 0) halt(c, "INT 21h AX=43%02xh is not implemented", al);
        asciiz(c, c->s[DS], dx, name, sizeof name);
        struct handle h;
        int found = open_dos(name, "rb", 0, &h);
        printf("attributes of %s -> %s\n", name, found ? "found" : "not found");
        if (h.file) fclose(h.file);
        if (found) reg_set(c, CX, 2, h.cd ? 0x21 : 0x20);
        else fail(c, 2);
        break;
    }
    case 0x44:
        if (al != 0) halt(c, "INT 21h AX=44%02xh is not implemented", al);
        if (bx < 3) reg_set(c, DX, 2, bx == 0 ? 0x80d1 : 0x80d2); /* console device */
        else if (bx < 5) reg_set(c, DX, 2, 0x80c0);
        else if (!is_open(bx)) fail(c, 6);
        else reg_set(c, DX, 2, handles[bx].device ? 0xc080 : 0);
        break;
    case 0x4e:
        asciiz(c, c->s[DS], dx, name, sizeof name);
        search(name);
        printf("find %s -> %d\n", name, match_count);
        wr(c, dta_seg, dta_off, 2, 0);
        next_match(c);
        break;
    case 0x4f: next_match(c); break;
    case 0x48: case 0x49: case 0x4a: memory_service(c, ah); break;
    case 0x4c: program_exit(c, al);
    case 0x62: reg_set(c, BX, 2, PSP_SEG); break;
    default:
        halt(c, "INT 21h AH=%02xh is not implemented", ah);
    }
}

void dos_interrupt(cpu *c, uint8_t number) {
    uint8_t ah = (uint8_t)hi_get(c, AX);
    if (!service_seen[number][ah]) {
        service_seen[number][ah] = 1;
        printf("int %02x ah=%02x al=%02x first at %04x:%04x\n", number, ah, (uint8_t)c->r[AX], c->s[CS], c->ip);
    }
    if (number == 0x21) dos(c);
    else if (number == 0x09) keyboard_bios_handler();
    else if (number == 0x18) bios_interrupt(c);
    else if (number == 0x2f && ah == 0x15) cdrom_mscdex(c);
    else if (number == 0x67) ems_interrupt(c);
    /* The sound driver looks for Windows (INT 2Fh AH=16h) and for a
     * Plug and Play BIOS (INT 1Ah AH=AFh). Neither is there: nothing changes. */
    else if ((number == 0x2f && ah == 0x16) || (number == 0x1a && ah == 0xaf)) return;
    else halt(c, "INT %02xh AH=%02xh is not implemented", number, ah);
}

void dos_init(cpu *c, const char *floppy, const char *save, const char *tail) {
    floppy_dir = floppy;
    save_dir = save;
    for (int h = 0; h < FILES; h++) /* left open by an earlier run */
        if (handles[h].file) fclose(handles[h].file);
    memset(handles, 0, sizeof handles);
    dta_seg = PSP_SEG;
    dta_off = 0x80;
    uint8_t *psp = linear(c, PSP_SEG, 0);
    psp[0] = 0xcd;
    psp[1] = 0x20;
    psp[2] = ARENA_END & 0xff;
    psp[3] = ARENA_END >> 8;
    psp[0x2c] = ENV_SEG & 0xff;
    psp[0x2d] = ENV_SEG >> 8;
    size_t n = strlen(tail);
    if (n > 125) n = 125;
    psp[0x80] = (uint8_t)(n + 1);
    psp[0x81] = ' ';
    memcpy(psp + 0x82, tail, n);
    psp[0x82 + n] = '\r';
    static const char env[] = "PATH=A:\\;\0COMSPEC=A:\\COMMAND.COM\0\0\1\0A:\\ITP.EXE";
    memcpy(linear(c, ENV_SEG, 0), env, sizeof env);
    /* A program finds EMS by the device name at offset 10 of the INT 67h segment. */
    memcpy(linear(c, HLE_SEG, 10), "EMMXXXX0", 8);
    cdrom_init(c);
    blocks[0].seg = PSP_SEG;
    blocks[0].size = ARENA_END - PSP_SEG;
    block_count = 1;
}
