/* The CD drive: MSCDEX, and the device driver calls the game also makes
 * directly. The track layout comes from the user's cue sheet. The play position
 * advances with the machine's clock. */
#include <stdatomic.h>
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "machine.h"

static atomic_int music_volume = 100; /* percent */

void cdrom_volume(int percent) { music_volume = percent; }

#define TRACKS 99
#define LEAD_IN 150            /* sector 0 is at 00:02:00 */
#define HEADER 0x40            /* our device driver header, in HLE_SEG */
#define DRIVE ('Q' - 'A')

/* offset: of sector start within the track's own image file */
static struct { uint32_t start; int audio; FILE *file; uint64_t offset; } tracks[TRACKS + 1];
static int track_count;
static uint32_t leadout;
static uint32_t play_from, play_length;
static long long play_since;
static int playing, paused;
static uint64_t played;        /* samples heard since play_from */
static uint16_t request_seg, request_off;
static FILE *disc;             /* the image that holds the data track */
static uint32_t user_sector, user_skip; /* data track: stored size and header of a sector */

static uint32_t msf_to_sectors(const char *text) {
    unsigned m, s, f;
    if (sscanf(text, "%u:%u:%u", &m, &s, &f) != 3) return 0;
    return (m * 60 + s) * 75 + f;
}

/* Open an image named by the cue sheet, which lies beside it. Cue sheets and
 * the files they name often differ in case. */
static FILE *open_image(const char *cue_path, const char *image, uint64_t *size) {
    char folder[1024], path[1300];
    snprintf(folder, sizeof folder, "%s", cue_path);
    char *slash = strrchr(folder, '/');
    if (slash) *slash = 0;
    else strcpy(folder, ".");
    DIR *d = opendir(folder);
    struct dirent *e;
    struct stat info;
    FILE *file = NULL;
    while (d && !file && (e = readdir(d)))
        if (!strcasecmp(e->d_name, image)) {
            snprintf(path, sizeof path, "%s/%s", folder, e->d_name);
            if (!stat(path, &info) && (file = fopen(path, "rb"))) *size = (uint64_t)info.st_size;
        }
    if (d) closedir(d);
    if (!file) { fprintf(stderr, "cannot open %s, named by %s\n", image, cue_path); exit(1); }
    return file;
}

/* A cue sheet names one image for the whole disc, or one for each track. The
 * disc's sectors run on from each file to the next; times in the sheet are
 * counted from the start of the file they are in. */
void cdrom_load(const char *cue_path) {
    FILE *cue = fopen(cue_path, "r");
    if (!cue) { fprintf(stderr, "cannot open %s\n", cue_path); exit(1); }
    char line[512], image[256], mode[32] = "", time[16];
    FILE *file = NULL;
    uint64_t size = 0;
    uint32_t base = 0;                         /* sectors in the files before this one */
    uint32_t pregap = 0;                       /* sectors on the disc but in no file */
    uint32_t previous_index = 0, sector_size = 0;
    uint64_t offset = 0;                       /* bytes of the file before previous_index */
    int number = 0, index, indexed = 0;
    while (fgets(line, sizeof line, cue)) {
        char *quote = strchr(line, '"');
        if (strstr(line, "FILE") && quote) {
            char *end = strchr(quote + 1, '"');
            if (!end || !strstr(end, "BINARY")) {
                fprintf(stderr, "only BINARY images are supported: %s", line);
                exit(1);
            }
            if (file) {
                if (!sector_size) { fprintf(stderr, "an image in %s has no track\n", cue_path); exit(1); }
                base += previous_index + (uint32_t)((size - offset) / sector_size);
            }
            snprintf(image, sizeof image, "%.*s", (int)(end - quote - 1), quote + 1);
            file = open_image(cue_path, image, &size);
            previous_index = sector_size = 0;
            offset = 0;
        } else if (sscanf(line, " TRACK %d %31s", &number, mode) == 2) {
            if (number < 1 || number > TRACKS) break;
            track_count = number;
            indexed = 0;
        } else if (sscanf(line, " PREGAP %15s", time) == 1) {
            pregap += msf_to_sectors(time);
        } else if (file && sscanf(line, " INDEX %d %15s", &index, time) == 2) {
            uint32_t at = msf_to_sectors(time);
            if (!indexed) { /* a track's stored sectors begin at its first index */
                offset += (uint64_t)(at - previous_index) * sector_size;
                previous_index = at;
                sector_size = !strcmp(mode, "MODE1/2048") ? 2048 : 2352;
                indexed = 1;
            }
            if (index != 1) continue;
            tracks[number].start = base + at + pregap;
            tracks[number].audio = !strcmp(mode, "AUDIO");
            tracks[number].file = file;
            tracks[number].offset = offset + (uint64_t)(at - previous_index) * sector_size;
            if (number == 1) {
                disc = file;
                user_sector = sector_size;
                user_skip = !strcmp(mode, "MODE1/2048") ? 0 : !strcmp(mode, "MODE2/2352") ? 24 : 16;
            }
        }
    }
    fclose(cue);

    /* The lead-out comes from the size of the last image. */
    if (file && sector_size) leadout = base + previous_index + pregap + (uint32_t)((size - offset) / sector_size);
    if (!disc || !leadout) { fprintf(stderr, "no usable tracks or image for %s\n", cue_path); exit(1); }
}

size_t cdrom_read(uint32_t sector, uint64_t offset, void *out, size_t size) {
    size_t done = 0;
    while (done < size) {
        uint64_t at = offset + done;
        size_t part = 2048 - at % 2048;
        if (part > size - done) part = size - done;
        if (fseeko(disc, (off_t)((sector + at / 2048) * user_sector + user_skip + at % 2048), SEEK_SET)) break;
        size_t got = fread((uint8_t *)out + done, 1, part, disc);
        done += got;
        if (got != part) break;
    }
    return done;
}

static uint32_t little32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Look a path up in the ISO 9660 directories. record receives the raw directory
 * record of what was found. */
int cdrom_find(const char *path, uint8_t record[256]) {
    uint8_t sector[2048];
    if (cdrom_read(16, 0, sector, 2048) != 2048 || memcmp(sector + 1, "CD001", 5)) return 0;
    memcpy(record, sector + 156, 34);
    while (*path) {
        while (*path == '\\' || *path == '/') path++;
        size_t length = strcspn(path, "\\/");
        if (!length) break;
        if (length == 1 && path[0] == '.') { path++; continue; }
        if (!(record[25] & 2)) return 0;
        uint32_t lba = little32(record + 2), size = little32(record + 10);
        int found = 0;
        for (uint32_t s = 0; s < (size + 2047) / 2048 && !found; s++) {
            if (cdrom_read(lba + s, 0, sector, 2048) != 2048) return 0;
            for (unsigned at = 0; at < 2048 && sector[at] && at + sector[at] <= 2048; at += sector[at]) {
                const uint8_t *r = sector + at;
                size_t n = r[32];
                const uint8_t *version = memchr(r + 33, ';', n);
                if (version) n = (size_t)(version - (r + 33));
                if (n && r[33 + n - 1] == '.') n--;
                if (n == length && !strncasecmp((const char *)r + 33, path, n)) {
                    memcpy(record, r, r[0]);
                    found = 1;
                    break;
                }
            }
        }
        if (!found) return 0;
        path += length;
    }
    return 1;
}

void cdrom_list(const char *directory, void (*visit)(const char *name, uint32_t size)) {
    uint8_t record[256], sector[2048];
    if (!cdrom_find(directory, record) || !(record[25] & 2)) return;
    uint32_t lba = little32(record + 2), size = little32(record + 10);
    for (uint32_t s = 0; s < (size + 2047) / 2048; s++) {
        if (cdrom_read(lba + s, 0, sector, 2048) != 2048) return;
        for (unsigned at = 0; at < 2048 && sector[at] && at + sector[at] <= 2048; at += sector[at]) {
            const uint8_t *r = sector + at;
            if (r[25] & 2) continue;
            char name[13];
            const uint8_t *version = memchr(r + 33, ';', r[32]);
            size_t n = version ? (size_t)(version - (r + 33)) : r[32];
            if (n && r[33 + n - 1] == '.') n--;
            if (n > 12) continue;
            memcpy(name, r + 33, n);
            name[n] = 0;
            visit(name, little32(r + 10));
        }
    }
}

static uint32_t red_book(uint32_t sector) {
    sector += LEAD_IN;
    return sector % 75 | (sector / 75 % 60) << 8 | (sector / 4500) << 16;
}
static uint32_t from_red_book(uint32_t v) {
    return ((v >> 16 & 0xff) * 60 + (v >> 8 & 0xff)) * 75 + (v & 0xff) - LEAD_IN;
}

static uint32_t position(void) {
    if (!playing) return play_from;
    uint32_t done = (uint32_t)((milliseconds() - play_since) * 75 / 1000);
    if (done >= play_length) { playing = 0; return play_from + play_length; }
    return play_from + done;
}
static int track_at(uint32_t sector) {
    int t = 1;
    while (t < track_count && tracks[t + 1].start <= sector) t++;
    return t;
}

static void control(cpu *c, uint16_t seg, uint16_t off) {
    uint8_t code = *linear(c, seg, off);
    uint32_t at = position();
    switch (code) {
    case 0x00: wr(c, seg, off + 1u, 4, (uint32_t)HLE_SEG << 16 | HEADER); break;
    case 0x01: {
        uint8_t red = *linear(c, seg, (uint16_t)(off + 1));
        wr(c, seg, off + 2u, 4, red ? red_book(at) : at);
        break;
    }
    case 0x06: wr(c, seg, off + 1u, 4, 0x0210); break; /* audio and data, unlocked */
    case 0x09: wr(c, seg, off + 1u, 1, 1); break;      /* disc not changed */
    case 0x0a:
        wr(c, seg, off + 1u, 1, 1);
        wr(c, seg, off + 2u, 1, (uint32_t)track_count);
        wr(c, seg, off + 3u, 4, red_book(leadout));
        break;
    case 0x0b: {
        int t = *linear(c, seg, (uint16_t)(off + 1));
        if (t < 1 || t > track_count) halt(c, "CD track %d does not exist", t);
        wr(c, seg, off + 2u, 4, red_book(tracks[t].start));
        wr(c, seg, off + 6u, 1, tracks[t].audio ? 0x00 : 0x40);
        break;
    }
    case 0x0c: {
        int t = track_at(at);
        uint32_t within = at - tracks[t].start, disc = at + LEAD_IN;
        uint8_t q[10] = {tracks[t].audio ? 0x01 : 0x41, (uint8_t)(t / 10 << 4 | t % 10), 1,
                         (uint8_t)(within / 4500), (uint8_t)(within / 75 % 60), (uint8_t)(within % 75), 0,
                         (uint8_t)(disc / 4500), (uint8_t)(disc / 75 % 60), (uint8_t)(disc % 75)};
        for (int i = 0; i < 10; i++) wr(c, seg, off + 1u + (uint32_t)i, 1, q[i]);
        break;
    }
    case 0x0f:
        wr(c, seg, off + 1u, 2, (uint32_t)paused);
        wr(c, seg, off + 3u, 4, red_book(play_from));
        wr(c, seg, off + 7u, 4, red_book(play_from + play_length));
        break;
    default:
        halt(c, "CD control block %02xh is not implemented", code);
    }
}

static void request(cpu *c, uint16_t seg, uint16_t off) {
    uint8_t command = *linear(c, seg, (uint16_t)(off + 2));
    switch (command) {
    case 0x03: {
        uint32_t target = rd(c, seg, off + 14u, 4);
        control(c, (uint16_t)(target >> 16), (uint16_t)target);
        break;
    }
    case 0x84: {
        uint8_t red = *linear(c, seg, (uint16_t)(off + 13));
        uint32_t from = rd(c, seg, off + 14u, 4);
        play_from = red ? from_red_book(from) : from;
        play_length = rd(c, seg, off + 18u, 4);
        play_since = milliseconds();
        played = 0;
        playing = 1;
        paused = 0;
        printf("cd play track %d, sector %u, %u sectors\n", track_at(play_from), play_from, play_length);
        break;
    }
    case 0x85: { /* first stop pauses, second stops */
        uint32_t at = position();
        paused = playing;
        play_length = playing ? play_from + play_length - at : 0;
        play_from = at;
        playing = 0;
        break;
    }
    case 0x88:
        if (paused) { playing = 1; paused = 0; play_since = milliseconds(); played = 0; }
        break;
    default:
        halt(c, "CD device request %02xh is not implemented", command);
    }
    position();
    wr(c, seg, off + 3u, 2, playing ? 0x0300u : 0x0100u);
}

/* Mix what the drive is playing into 44.1 kHz stereo: an audio sector holds 588
 * frames of 16-bit little-endian samples. */
void cdrom_audio(int16_t *stereo, int frames) {
    static uint8_t sector_data[2352];
    static uint32_t held = UINT32_MAX;
    if (!playing) return;
    for (int i = 0; i < frames; i++, played++) {
        uint32_t sector = play_from + (uint32_t)(played / 588);
        if (sector >= play_from + play_length || sector >= leadout) return;
        if (sector != held) {
            int t = track_at(sector);
            memset(sector_data, 0, sizeof sector_data);
            if (tracks[t].audio && sector >= tracks[t].start &&
                !fseeko(tracks[t].file, (off_t)(tracks[t].offset + (uint64_t)(sector - tracks[t].start) * 2352), SEEK_SET) &&
                fread(sector_data, 1, sizeof sector_data, tracks[t].file) != sizeof sector_data)
                memset(sector_data, 0, sizeof sector_data);
            held = sector;
        }
        const uint8_t *p = sector_data + played % 588 * 4;
        for (int side = 0; side < 2; side++) {
            int v = stereo[i * 2 + side] + (int16_t)(p[side * 2] | p[side * 2 + 1] << 8) * music_volume / 100;
            stereo[i * 2 + side] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    }
}

/* The driver's two entry points, reached by far call. */
void cdrom_driver(cpu *c, int entry) {
    if (entry == 0) { request_seg = c->s[ES]; request_off = (uint16_t)c->r[BX]; }
    else request(c, request_seg, request_off);
}

void cdrom_init(cpu *c) {
    wr(c, HLE_SEG, HEADER + 6, 2, DRIVER_STRATEGY);
    wr(c, HLE_SEG, HEADER + 8, 2, DRIVER_INTERRUPT);
}

void cdrom_mscdex(cpu *c) {
    uint16_t ax = (uint16_t)c->r[AX], bx = (uint16_t)c->r[BX], cx = (uint16_t)c->r[CX];
    switch (ax) {
    case 0x1500: reg_set(c, BX, 2, 1); reg_set(c, CX, 2, DRIVE); break;
    case 0x1501: /* one entry per drive: subunit, then the driver's header */
        wr(c, c->s[ES], bx, 1, 0);
        wr(c, c->s[ES], bx + 1u, 4, (uint32_t)HLE_SEG << 16 | HEADER);
        break;
    case 0x1508: { /* read DX sectors starting at SI:DI to ES:BX */
        uint32_t lba = (c->r[SI] & 0xffff) << 16 | (c->r[DI] & 0xffff);
        uint8_t sector[2048];
        uint16_t seg = c->s[ES], off = bx;
        c->cf = 0;
        for (uint32_t i = 0; i < (c->r[DX] & 0xffff); i++) {
            if (cdrom_read(lba + i, 0, sector, 2048) != 2048) { c->cf = 1; reg_set(c, AX, 2, 0x17); return; }
            for (int n = 0; n < 2048; n++) wr(c, seg, (uint16_t)(off + n), 1, sector[n]);
            seg = (uint16_t)(seg + 0x80);
        }
        break;
    }
    case 0x150b: reg_set(c, BX, 2, 0xadad); reg_set(c, AX, 2, cx == DRIVE); break;
    case 0x150c: reg_set(c, BX, 2, 0x0217); break;
    case 0x150d: wr(c, c->s[ES], bx, 1, DRIVE); break;
    case 0x150f: { /* directory entry of the path at ES:BX, copied to SI:DI */
        if ((cx >> 8) != 0) halt(c, "INT 2Fh AX=150Fh with CH=%02xh is not implemented", cx >> 8);
        char name[256];
        size_t n = 0;
        while (n + 1 < sizeof name && (name[n] = (char)*linear(c, c->s[ES], (uint16_t)(bx + n)))) n++;
        name[n] = 0;
        uint8_t record[256];
        c->cf = !cdrom_find(name[0] && name[1] == ':' ? name + 2 : name, record);
        printf("cd directory entry of %s -> %s\n", name, c->cf ? "not found" : "ok");
        if (!c->cf)
            for (unsigned i = 0; i < record[0]; i++)
                wr(c, (uint16_t)c->r[SI], (c->r[DI] + i) & 0xffff, 1, record[i]);
        reg_set(c, AX, 2, c->cf ? 2 : 1);
        break;
    }
    case 0x1510: request(c, c->s[ES], bx); break;
    default:
        halt(c, "INT 2Fh AX=%04xh is not implemented", ax);
    }
}
