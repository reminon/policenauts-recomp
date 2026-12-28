/* The platform for runs without a screen: scripted input from the environment,
 * screens and sound saved to files.
 *   PN_KEYS="frame:hexscancode,..."     each key is released five frames later
 *   PN_MOUSE="frame:dx:dy:buttons,..."  raw movement; buttons 1 left, 2 right
 *   PN_TOUCH="frame:dx:dy:button,..."   trackpad: move, then click 1 left, 2 right, 0 none
 *   PN_TAP="frame:x:y,..."              tap the screen pixel
 *   PN_SHOTS=N                          save the screen every N frames
 *   PN_VOLUMES="voice,music"             percentages
 *   PN_WAV=FILE                         record the sound */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"

static FILE *wav;
static uint32_t wav_frames;

static const char *next_entry(const char *p) {
    p = strchr(p, ',');
    return p ? p + 1 : NULL;
}

static void scripted_input(long long frame) {
    long long at;
    unsigned code;
    int x, y, buttons;
    for (const char *p = getenv("PN_KEYS"); p && *p; p = next_entry(p))
        if (sscanf(p, "%lld:%x", &at, &code) == 2) {
            if (frame == at) keyboard_event((uint8_t)code);
            if (frame == at + 5) keyboard_event((uint8_t)(code | 0x80));
        }
    for (const char *p = getenv("PN_MOUSE"); p && *p; p = next_entry(p))
        if (sscanf(p, "%lld:%d:%d:%d", &at, &x, &y, &buttons) == 4 && frame == at) {
            mouse_move(x, y);
            mouse_buttons(buttons & 1, buttons & 2);
        }
    for (const char *p = getenv("PN_TOUCH"); p && *p; p = next_entry(p))
        if (sscanf(p, "%lld:%d:%d:%d", &at, &x, &y, &buttons) == 4 && frame == at) {
            pointer_move(x, y);
            if (buttons) pointer_click(buttons == 2);
        }
    for (const char *p = getenv("PN_TAP"); p && *p; p = next_entry(p))
        if (sscanf(p, "%lld:%d:%d", &at, &x, &y) == 3 && frame == at) pointer_tap(x, y);
}

/* PN_SMOOTH=1 runs the smooth pan code, reports each pan step and saves the
 * frames drawn after the step PN_SMOOTH_STEP as out/smooth-N.ppm. */
static void smooth_check(const uint8_t *mem, long long frame) {
    static uint8_t graphics[640 * 400 * 3], out[640 * 400 * SMOOTH_SCALE * 3];
    static int steps, saving;
    const char *which = getenv("PN_SMOOTH_STEP");
    static uint8_t text[640 * 400 * 3];
    video_render_layers(mem, graphics, text);
    int width, height;
    if (smooth_frame(graphics, out, &width, &height)) {
        printf("pan step %d at frame %lld\n", ++steps, frame);
        if (which && steps == atoi(which)) saving = 1;
    }
    if (saving && saving <= 14) {
        char path[32];
        snprintf(path, sizeof path, "smooth-%02d.ppm", saving++);
        FILE *f = fopen(path, "wb");
        if (!f) return;
        fprintf(f, "P6\n%d %d\n255\n", width, height);
        fwrite(out, 1, sizeof out, f);
        fclose(f);
    }
}

void host_frame(const uint8_t *mem, long long frame) {
    const char *volumes = getenv("PN_VOLUMES");
    int voice, music;
    if (volumes && sscanf(volumes, "%d,%d", &voice, &music) == 2) mix_volumes(voice, music);
    if (getenv("PN_SMOOTH")) smooth_check(mem, frame);
    const char *every = getenv("PN_SHOTS");
    long long n = every ? atoll(every) : 0;
    scripted_input(frame);
    if (n > 0 && frame % n == 0) {
        char name[64];
        snprintf(name, sizeof name, "shot-%06lld.ppm", frame);
        video_save(mem, name);
    }
}

static void wav_header(void) {
    uint32_t bytes = wav_frames * 4;
    uint8_t h[44] = "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x02\0\x44\xac\0\0\x10\xb1\x02\0\x04\0\x10\0data";
    for (int i = 0; i < 4; i++) {
        h[4 + i] = (uint8_t)((bytes + 36) >> (8 * i));
        h[40 + i] = (uint8_t)(bytes >> (8 * i));
    }
    fseek(wav, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, wav);
}

void host_audio(const int16_t *stereo, int frames) {
    static int opened;
    if (!opened) {
        opened = 1;
        if (getenv("PN_WAV") && (wav = fopen(getenv("PN_WAV"), "wb"))) wav_header();
    }
    if (!wav) return;
    for (int i = 0; i < frames * 2; i++) {
        fputc(stereo[i] & 0xff, wav);
        fputc(stereo[i] >> 8 & 0xff, wav);
    }
    wav_frames += (uint32_t)frames;
}

void host_halt(const uint8_t *mem) {
    video_save(mem, "screen.ppm");
    if (!wav) return;
    wav_header();
    fclose(wav);
}
