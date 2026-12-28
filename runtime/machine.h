/* The machine that lifted code runs on. Include this instead of cpu.h. */
#ifndef PN_MACHINE_H
#define PN_MACHINE_H
#include <stddef.h>
#include <stdint.h>

/* Overlays are not loaded and evicted as on the PC. Each one has its own 64 KiB
 * slot above the first megabyte, named by a segment value in the ROM range that
 * the game cannot otherwise use. */
#define OVERLAY_SEG 0xF000u
#define HLE_SEG 0xEF00u /* interrupt vectors pointing here are served in C */
#define OVERLAY_BASE 0x110000u
#define CPU_SEGMENT_BASE(s) \
    ((uint32_t)(s) >= OVERLAY_SEG ? OVERLAY_BASE + (((uint32_t)(s) - OVERLAY_SEG) << 16) : (uint32_t)(s) << 4)
#include "cpu.h"

#define PSP_SEG 0x0800u
#define LOAD_SEG (PSP_SEG + 0x10u)

extern long budget; /* control transfers left before the run loop looks around */

typedef void (*chunk_fn)(cpu *);
typedef struct { uint16_t first; chunk_fn run; } chunk;
typedef struct { uint16_t cs; uint16_t count; const chunk *chunks; } region;
typedef struct { uint16_t cs, ip, to_cs, to_ip; } stub;
typedef struct {
    uint16_t cs;
    uint32_t file_offset, size, reloc_count;
    const uint16_t *relocs; /* offsets of segment words */
    const uint16_t *values; /* what each must hold once loaded */
} overlay;

extern const uint32_t exe_size, image_offset, image_size, reloc_count;
extern const uint32_t relocs[]; /* image offsets of segment words */
extern const uint16_t entry_cs, entry_ip, entry_ss, entry_sp;
extern const region regions[];
extern const int region_count;
extern const overlay overlays[];
extern const int overlay_count;
extern const stub stubs[];
extern const int stub_count;

void halt(cpu *c, const char *format, ...) __attribute__((noreturn, format(printf, 2, 3)));
uint8_t *linear(cpu *c, uint16_t seg, uint16_t off);

/* video.c: the read, write and out hooks return 1 when they handled the access */
int video_read(uint32_t a, uint8_t *value);
int video_write(uint32_t a, uint8_t value);
int video_out(uint16_t port, uint8_t value);
void video_render(const uint8_t *mem, uint8_t rgb[640 * 400 * 3]);
void video_save(const uint8_t *mem, const char *path);

/* ems.c */
uint8_t *ems_window(uint32_t a); /* NULL when a is not a mapped frame address */
void ems_interrupt(cpu *c);

/* cdrom.c */
#define DRIVER_STRATEGY 0x100u /* HLE_SEG offsets above the interrupt numbers */
#define DRIVER_INTERRUPT 0x101u
#define HOST_RETURN 0x102 /* where a routine the runtime called returns to */
void cdrom_load(const char *cue_path);
int cdrom_find(const char *path, uint8_t record[256]);
void cdrom_list(const char *directory, void (*visit)(const char *name, uint32_t size));
size_t cdrom_read(uint32_t sector, uint64_t offset, void *out, size_t size);
void cdrom_init(cpu *c);
void cdrom_mscdex(cpu *c);
void cdrom_driver(cpu *c, int entry);
void cdrom_audio(int16_t *stereo, int frames); /* mix CD audio into stereo */
void cdrom_volume(int percent); /* from any thread */

/* machine.c: time since start on the machine's own clock */
long long milliseconds(void);

/* mix.c */
void mix_volumes(int voice, int music); /* percent; from any thread */
void mix_music(cpu *c);                 /* hooks in the game's mixer */
void mix_voice(cpu *c);

/* kcg.c */
void kcg_load(const char *path);
uint8_t kcg_read(void);
int kcg_out(uint16_t port, uint8_t value);
int kcg_is_wide(uint16_t code);
uint8_t kcg_text_row(uint16_t code, int right, int line);
int kcg_bios_read(uint16_t code, uint8_t out[34]);
int kcg_define(uint16_t code, const uint8_t pattern[32]);

/* keyboard.c */
void keyboard_event(uint8_t code);
int keyboard_next(void);
uint8_t keyboard_data(void);
uint8_t keyboard_status(void);
void keyboard_bios_handler(void);
int keyboard_peek(uint16_t *word);
void keyboard_drop(void);
uint8_t keyboard_group(uint8_t group);

/* mouse.c */
void mouse_move(int dx, int dy);
void mouse_buttons(int left, int right);
int mouse_out(uint16_t port, uint8_t value);
uint8_t mouse_read(void);
int mouse_interrupt_rate(void);

/* machine.c: the program ended; NAUTS.BAT decides what runs next. */
_Noreturn void program_exit(cpu *c, uint8_t code);

/* pcm86.c */
#define PCM86_FRAMES 256
int pcm86_advance(int microseconds, int16_t *out);
int pcm86_interrupt_pending(void);
void pcm86_interrupt_taken(void);
int pcm86_out(uint16_t port, uint8_t value);
int pcm86_in(uint16_t port, uint8_t *value);

/* pointer.c: trackpad-style input for the mouse */
void pointer_move(int dx, int dy);
void pointer_click(int button); /* 0 left, 1 right, after any movement */
void pointer_tap(int x, int y); /* point at the screen pixel if there is a cursor, then click */
void pointer_frame(const uint8_t *mem); /* once per display frame */
int mouse_idle(void);     /* the last movement has been read by the game */

/* The platform: host_headless.c or android/host.c */
void host_frame(const uint8_t *mem, long long frame); /* input and presentation */
void host_audio(const int16_t *stereo, int frames);
/* video.c: the two layers on their own. A text layer pixel whose first byte is
 * TEXT_NONE has no text. */
#define TEXT_NONE 1
/* The two layers apart: the graphics as far as the text layer lets them show,
 * and the text with TEXT_NONE where it draws nothing. */
void video_render_layers(const uint8_t *mem, uint8_t *graphics, uint8_t *text);

/* smooth.c: draw the graphics layer of one frame with the positions between the
 * steps of a pan. The result is SMOOTH_SCALE times the screen's height for a
 * vertical pan, or times its width for a horizontal one, and is returned in
 * width and height; out holds 640 * 400 * SMOOTH_SCALE pixels of RGB. Returns
 * whether a step of a pan began. */
#define SMOOTH_SCALE 4
int smooth_frame(const uint8_t *graphics, uint8_t *out, int *width, int *height);

extern int skip_opening; /* a host may set it before the run: start past the opening */
void host_halt(const uint8_t *mem); /* the run is over; may not return */

/* the recompiled sound driver, from the generated tables */
#define DRIVER_SEG 0xD100 /* above the EMS page frame, clear of the program */
extern const uint32_t driver_size, driver_offset, driver_image_size, driver_reloc_count, driver_reloc_list[];
extern const uint16_t driver_strategy, driver_interrupt;

/* bios.c */
void bios_interrupt(cpu *c);

/* dos.c */
void dos_init(cpu *c, const char *floppy, const char *save, const char *tail);
void dos_interrupt(cpu *c, uint8_t number);
#endif
