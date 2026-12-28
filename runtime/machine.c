/* Loader and run loop. Runs headless: port I/O is logged and answered simply. */
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"

#define MEMORY (OVERLAY_BASE + ((0x10000u - OVERLAY_SEG) << 16))
#define SLICE 2000
/* Headless time is counted in slices of executed code, so that runs repeat
 * exactly. One display frame is FRAME slices. */
#define FRAME 10
#define FRAME_MICROSECONDS 17730 /* 56.4 Hz */

long budget;
static long long slices, slice_limit = 1000000;
static const char *seeds_path = "seeds.txt"; /* in the working directory */
static uint8_t memory[MEMORY];
static int vsync_wanted; /* port 64h asks for one display interrupt */
static uint8_t port_seen[0x10000];
static uint8_t interrupt_mask[2] = {0x7d, 0x71}; /* the two 8259s, as the BIOS leaves them */

void halt(cpu *c, const char *format, ...) {
    va_list args;
    va_start(args, format);
    fflush(stdout);
    fprintf(stderr, "halt: ");
    vfprintf(stderr, format, args);
    va_end(args);
    fprintf(stderr, "\n  cs:ip %04x:%04x  ax %04x bx %04x cx %04x dx %04x si %04x di %04x bp %04x sp %04x\n"
                    "  ds %04x es %04x ss %04x  after %lld slices\n",
            c->s[CS], c->ip, (uint16_t)c->r[AX], (uint16_t)c->r[BX], (uint16_t)c->r[CX], (uint16_t)c->r[DX],
            (uint16_t)c->r[SI], (uint16_t)c->r[DI], (uint16_t)c->r[BP], (uint16_t)c->r[SP],
            c->s[DS], c->s[ES], c->s[SS], slices);
    fprintf(stderr, "  if %d masks %02x %02x vsync wanted %d vector 0a %02x%02x:%02x%02x\n", c->intf, interrupt_mask[0],
            interrupt_mask[1], vsync_wanted, c->mem[0x2b], c->mem[0x2a], c->mem[0x29], c->mem[0x28]);
    host_halt(c->mem);
    exit(2);
}

uint8_t *linear(cpu *c, uint16_t seg, uint16_t off) {
    uint32_t a = CPU_SEGMENT_BASE(seg) + off;
    uint8_t *e = ems_window(a); /* valid up to the end of its 16 KiB page */
    return e ? e : c->mem + a;
}

long long milliseconds(void) { return slices * FRAME_MICROSECONDS / FRAME / 1000; }

static uint8_t read8(cpu *c, uint32_t a) {
    uint8_t v, *e = ems_window(a);
    if (e) return *e;
    return video_read(a, &v) ? v : c->mem[a];
}
static void write8(cpu *c, uint32_t a, uint8_t v) {
    uint8_t *e = ems_window(a);
    if (e) *e = v;
    else if (!video_write(a, v)) c->mem[a] = v;
}

static void first_use(cpu *c, uint16_t port, const char *direction, uint32_t v) {
    if (port_seen[port]) return;
    port_seen[port] = 1;
    printf("port %04x first %s %02x at %04x:%04x\n", port, direction, v, c->s[CS], c->ip);
}
static uint32_t port_in(cpu *c, uint16_t port, int w) {
    uint32_t v = mask_of(w);
    if (port == 0x02 || port == 0x0a) v = interrupt_mask[port == 0x0a];
    if (port == 0x60 || port == 0xa0) v = 0x04 | (slices % FRAME == 0 ? 0x20 : 0); /* GDC: FIFO empty, in vsync */
    if (port == 0xa9) return kcg_read();
    if (port == 0x41) return keyboard_data();
    if (port == 0x43) return keyboard_status();
    if (port == 0x7fd9) return mouse_read();
    if (port == 0x08) return 0; /* slave 8259: nothing left in service */
    { uint8_t sound; if (pcm86_in(port, &sound)) return sound; }
    first_use(c, port, "read", v);
    return v;
}
static void port_out(cpu *c, uint16_t port, uint32_t v, int w) {
    if (port == 0x64) vsync_wanted = 1;
    if (port == 0x02 || port == 0x0a) interrupt_mask[port == 0x0a] = (uint8_t)v;
    if (!video_out(port, (uint8_t)v) && !kcg_out(port, (uint8_t)v) && !mouse_out(port, (uint8_t)v) && !pcm86_out(port, (uint8_t)v) && port != 0x5f) first_use(c, port, "write", v);
    if (w == 2) video_out((uint16_t)(port + 1), (uint8_t)(v >> 8));
}

static const region *find_region(uint16_t cs) {
    int low = 0, high = region_count - 1;
    while (low <= high) {
        int middle = (low + high) / 2;
        if (regions[middle].cs == cs) return &regions[middle];
        if (regions[middle].cs < cs) low = middle + 1;
        else high = middle - 1;
    }
    return NULL;
}

static void untranslated(cpu *c) {
    uint16_t cs = c->s[CS];
    FILE *f = fopen(seeds_path, "a");
    if (f) {
        printf("untranslated %04x:%04x\n", cs, c->ip);
        if (cs >= OVERLAY_SEG) fprintf(f, "ovl %u %x\n", cs - OVERLAY_SEG, c->ip);
        else if (cs >= DRIVER_SEG && cs < DRIVER_SEG + driver_image_size / 16) fprintf(f, "drv %u %x\n", cs - DRIVER_SEG, c->ip);
        else if (find_region(cs)) fprintf(f, "res %u %x\n", cs - LOAD_SEG, c->ip);
        fclose(f);
    }
    const uint8_t *p = linear(c, cs, c->ip);
    halt(c, "no translated code here; bytes %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
         p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11]);
}

static void interrupt(cpu *c, uint8_t number);

/* Two Borland library functions write a short routine on the stack and call it,
 * so it cannot be translated ahead of time:
 *   intr():   PUSH BP;          INT n; POP BP; RETF
 *   int86x(): MOV BP,[BP-22h];  INT n; RETF 2
 * These are their native equivalents. Exactly those two are recognised, and there
 * is no interpreter: any other code made at run time stops the run. Each is split
 * at the INT, because a handler installed by the game returns by address. */
static int stack_routine(cpu *c) {
    /* The routine is in the caller's frame, just above SP. The stack can share a
     * segment with code (the display interrupt's does), so this is tested before
     * looking for translated code at the same address. */
    if (c->s[CS] != c->s[SS] || ((c->ip - c->r[SP]) & 0xffff) >= 0x40) return 0;
    const uint8_t *p = linear(c, c->s[CS], c->ip);
    if (p[0] == 0x55 && p[1] == 0xcd && p[3] == 0x5d && p[4] == 0xcb) {
        push(c, 2, c->r[BP]);
        c->ip = (uint16_t)(c->ip + 3);
        interrupt(c, p[2]);
    } else if (p[0] == 0x8b && p[1] == 0x6e && p[2] == 0xde && p[3] == 0xcd && p[5] == 0xca && p[6] == 2 && !p[7]) {
        reg_set(c, BP, 2, rd(c, c->s[SS], (c->r[BP] - 0x22u) & 0xffff, 2));
        c->ip = (uint16_t)(c->ip + 5);
        interrupt(c, p[4]);
    } else if (p[0] == 0x5d && p[1] == 0xcb) { /* intr() after its INT */
        reg_set(c, BP, 2, pop(c, 2));
        c->ip = (uint16_t)pop(c, 2);
        c->s[CS] = (uint16_t)pop(c, 2);
    } else if (p[0] == 0xca && p[1] == 2 && !p[2]) { /* int86x() after its INT */
        c->ip = (uint16_t)pop(c, 2);
        c->s[CS] = (uint16_t)pop(c, 2);
        reg_set(c, SP, 2, c->r[SP] + 2);
    } else return 0;
    return 1;
}

/* Run the instruction at CS:IP and whatever follows it in the same chunk. */
static void step(cpu *c) {
    uint16_t cs = c->s[CS];
    if (cs == HLE_SEG && c->ip >= DRIVER_STRATEGY) { /* a far routine */
        cdrom_driver(c, c->ip - DRIVER_STRATEGY);
        c->ip = (uint16_t)pop(c, 2);
        c->s[CS] = (uint16_t)pop(c, 2);
        return;
    }
    if (cs == HLE_SEG) {
        uint8_t number = (uint8_t)c->ip;
        dos_interrupt(c, number);
        uint16_t flags_now = (uint16_t)flags_get(c);
        uint16_t ip = (uint16_t)pop(c, 2), back = (uint16_t)pop(c, 2), saved = (uint16_t)pop(c, 2);
        c->ip = ip;
        c->s[CS] = back;
        flags_set(c, (saved & ~0x8d5u) | (flags_now & 0x8d5u));
        return;
    }
    for (int i = 0; i < stub_count; i++)
        if (stubs[i].cs == cs && stubs[i].ip == c->ip) {
            c->s[CS] = stubs[i].to_cs;
            c->ip = stubs[i].to_ip;
            return;
        }
    if (stack_routine(c)) return;
    const region *r = find_region(cs);
    if (!r || c->ip < r->chunks[0].first) untranslated(c);
    int low = 0, high = r->count - 1;
    while (low < high) {
        int middle = (low + high + 1) / 2;
        if (r->chunks[middle].first <= c->ip) low = middle;
        else high = middle - 1;
    }
    uint16_t ip = c->ip;
    long before = budget;
    r->chunks[low].run(c);
    /* A chunk that did nothing has no case for this offset. */
    if (c->ip == ip && c->s[CS] == cs && budget == before) untranslated(c);
}

/* INT from lifted code: serve it, or enter the handler the game installed. */
static void interrupt(cpu *c, uint8_t number) {
    uint16_t off = (uint16_t)(memory[number * 4] | memory[number * 4 + 1] << 8);
    uint16_t seg = (uint16_t)(memory[number * 4 + 2] | memory[number * 4 + 3] << 8);
    if (seg == HLE_SEG) {
        dos_interrupt(c, (uint8_t)off);
        return;
    }
    push(c, 2, flags_get(c));
    push(c, 2, c->s[CS]);
    push(c, 2, c->ip);
    c->intf = c->tf = 0;
    c->s[CS] = seg;
    c->ip = off;
}

/* The mouse timer is IRQ 13 (line 5 of the second controller), vector 15h. */
static void mouse_timer(cpu *c) {
    static long long due;
    static int raised;
    int rate = mouse_interrupt_rate();
    long long now = slices * FRAME_MICROSECONDS / FRAME;
    if (!rate) { raised = 0; due = now; return; }
    if (now >= due) { raised = 1; due = now + 1000000 / rate; }
    if (!raised || !c->intf || interrupt_mask[0] & 0x80 || interrupt_mask[1] & 0x20) return;
    raised = 0;
    interrupt(c, 0x15);
}

/* The sound board's interrupt is IRQ 12 (line 4 of the second controller),
 * vector 14h. */
static void sound_interrupt(cpu *c) {
    if (!pcm86_interrupt_pending() || !c->intf || interrupt_mask[0] & 0x80 || interrupt_mask[1] & 0x10) return;
    pcm86_interrupt_taken();
    interrupt(c, 0x14);
}

static uint8_t *read_file(const char *path, uint32_t size) {
    FILE *f = fopen(path, "rb");
    uint8_t *data = malloc(size);
    if (!f || !data || fread(data, 1, size, f) != size || fgetc(f) != EOF) {
        fprintf(stderr, "%s is not the program this build was generated from\n", path);
        exit(1);
    }
    fclose(f);
    return data;
}

/* Call a far routine of the translated code and run it until it returns. */
static void call_far(cpu *c, uint16_t seg, uint16_t off) {
    push(c, 2, HLE_SEG);
    push(c, 2, HOST_RETURN);
    c->s[CS] = seg;
    c->ip = off;
    for (long n = 0; c->s[CS] != HLE_SEG || c->ip != HOST_RETURN; n++) {
        if (n > 100000000L) halt(c, "the driver's set-up did not return");
        budget = 1;
        step(c);
        /* Time passes for the board too: the driver waits on its timer. */
        if (n % SLICE == SLICE - 1) {
            int16_t sound[PCM86_FRAMES * 2];
            pcm86_advance(FRAME_MICROSECONDS / FRAME, sound);
            sound_interrupt(c);
        }
    }
}

/* What DOS does with DEVICE= in CONFIG.SYS: load the driver and send it the
 * initialise request, during which it installs its interrupt handlers. */
static void put16(uint8_t *p, uint16_t v);

static void load_driver(cpu *c, const char *path) {
    uint8_t *file = read_file(path, driver_size);
    uint8_t *image = memory + DRIVER_SEG * 16;
    memcpy(image, file + driver_offset, driver_image_size);
    free(file);
    for (uint32_t i = 0; i < driver_reloc_count; i++) {
        uint8_t *p = image + driver_reloc_list[i];
        put16(p, (uint16_t)((p[0] | p[1] << 8) + DRIVER_SEG));
    }
    const uint16_t request = DRIVER_SEG - 0x10;
    memory[request * 16] = 0x17; /* length of the request */
    memory[request * 16 + 2] = 0; /* command: initialise */
    cpu saved = *c;
    c->s[SS] = DRIVER_SEG - 0x80;
    c->r[SP] = 0x400;
    c->s[ES] = request;
    reg_set(c, BX, 2, 0);
    call_far(c, DRIVER_SEG, driver_strategy);
    call_far(c, DRIVER_SEG, driver_interrupt);
    if (memory[request * 16 + 4] & 0x80) /* top bit of the status word at offset 3 */
        halt(c, "the sound driver reported an error at set-up");
    *c = saved;
}

/* The keyboard interrupt is IRQ 1, vector 09h. */
static void key_press(cpu *c) {
    if (!c->intf || interrupt_mask[0] & 2 || !keyboard_next()) return;
    interrupt(c, 0x09);
}

/* The display interrupt is IRQ 2, vector 0Ah. */
static void vertical_blank(cpu *c) {
    if (!vsync_wanted || !c->intf || interrupt_mask[0] & 4) return;
    if ((memory[0x2a] | memory[0x2b] << 8) == HLE_SEG) return;
    vsync_wanted = 0;
    interrupt(c, 0x0a);
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static void load(cpu *c, const char *path) {
    uint8_t *file = read_file(path, exe_size);
    uint8_t *image = memory + LOAD_SEG * 16;
    memcpy(image, file + image_offset, image_size);
    for (uint32_t i = 0; i < reloc_count; i++) {
        uint8_t *p = image + relocs[i];
        put16(p, (uint16_t)((p[0] | p[1] << 8) + LOAD_SEG));
    }
    for (int i = 0; i < overlay_count; i++) {
        const overlay *o = &overlays[i];
        uint8_t *slot = memory + CPU_SEGMENT_BASE(o->cs);
        memcpy(slot, file + o->file_offset, o->size);
        for (uint32_t n = 0; n < o->reloc_count; n++) put16(slot + o->relocs[n], o->values[n]);
    }
    free(file);
    c->s[CS] = (uint16_t)(LOAD_SEG + entry_cs);
    c->ip = entry_ip;
    c->s[SS] = (uint16_t)(LOAD_SEG + entry_ss);
    c->r[SP] = entry_sp;
    c->s[DS] = c->s[ES] = PSP_SEG;
    c->intf = 1;
}

/* The game's start-up script, NAUTS.BAT, runs the program over and over with a
 * mode chosen by its exit code:
 *   itp /O args    3: itp args    2: itp /NA args    1: again    0: stop
 *   itp args, itp /NA args    1 or more: itp /O args    0: stop */
enum mode { MODE_O, MODE_PLAIN, MODE_NA };

int skip_opening;

static jmp_buf exited;
static uint8_t exit_code;

_Noreturn void program_exit(cpu *c, uint8_t code) {
    (void)c;
    exit_code = code;
    longjmp(exited, 1);
}

static enum mode next_mode(cpu *c, enum mode mode, uint8_t code) {
    if (code == 0) halt(c, "the game ended");
    if (mode != MODE_O) return MODE_O;
    return code >= 3 ? MODE_PLAIN : code == 2 ? MODE_NA : MODE_O;
}

static void start(cpu *c, char **argv, enum mode mode) {
    static const char *const switches[] = {"/O ", "", "/NA "};
    char tail[128];
    snprintf(tail, sizeof tail, "%s%s", switches[mode], argv[7]);
    load(c, argv[1]);
    dos_init(c, argv[3], argv[6], tail);
    printf("run itp %s\n", tail);
}

int main(int argc, char **argv) {
    if (argc != 8 && argc != 9) {
        fprintf(stderr, "usage: %s PROGRAM.EXE DRIVER.SYS FLOPPY_DIR CUE FONT_ROM SAVE_DIR ARGUMENTS [SLICES]\n", argv[0]);
        return 1;
    }
    cpu c = {0};
    c.mem = memory;
    c.read8 = read8;
    c.write8 = write8;
    c.in = port_in;
    c.out = port_out;
    c.interrupt = interrupt;
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int n = 0; n < 256; n++) {
        put16(memory + n * 4, (uint16_t)n);
        put16(memory + n * 4 + 2, HLE_SEG);
    }
    static cpu reset; /* the processor as a program finds it */
    /* The script shows the opening and title first, then restarts the program in
     * plain mode for a new game. Skipping the opening is starting there. */
    static enum mode mode = MODE_O;
    if (skip_opening) mode = MODE_PLAIN;
    reset = c;
    cdrom_load(argv[4]);
    kcg_load(argv[5]);
    if (argc == 9) slice_limit = atoll(argv[8]);
    load_driver(&c, argv[2]);
    start(&c, argv, mode);
    slices = 0;
    if (setjmp(exited)) {
        mode = next_mode(&c, mode, exit_code);
        c = reset;
        start(&c, argv, mode);
        slices++;
    }
    for (; slices < slice_limit; slices++) {
        budget = SLICE;
        int16_t sound[PCM86_FRAMES * 2];
        int frames = pcm86_advance(FRAME_MICROSECONDS / FRAME, sound);
        cdrom_audio(sound, frames);
        host_audio(sound, frames);
        sound_interrupt(&c);
        if (slices % FRAME == 0) {
            host_frame(c.mem, slices / FRAME);
            pointer_frame(c.mem);
            vertical_blank(&c);
        } else if (slices % FRAME == FRAME / 2) {
            key_press(&c);
        } else {
            mouse_timer(&c);
        }
        /* A slice is SLICE control transfers, near or far, however they are split. */
        while (budget > 0) {
            step(&c);
            budget--;
        }
    }
    halt(&c, "slice limit reached");
}
