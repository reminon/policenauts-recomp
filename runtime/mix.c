/* The player's own volumes for voice and music. The game mixes the two itself,
 * in its own decoder, before the sound board sees them, so they are scaled
 * there, through the hooks of tools/itp.hooks. Disc audio is music too. */
#include <stdatomic.h>

#include "machine.h"

static atomic_int voice_volume = 100, music_volume = 100; /* percent */

void mix_volumes(int voice, int music) {
    voice_volume = voice;
    music_volume = music;
    cdrom_volume(music);
}

/* The music decoder, on entry: its gain argument, at SS:BP+0Ah. */
void mix_music(cpu *c) {
    uint16_t at = (uint16_t)(c->r[BP] + 10);
    wr(c, c->s[SS], at, 2, (uint16_t)((int16_t)rd(c, c->s[SS], at, 2) * music_volume / 100));
}

/* The voice decoder, before it adds a sample: AX, after its own state is kept. */
void mix_voice(cpu *c) {
    reg_set(c, AX, 2, (uint16_t)((int16_t)c->r[AX] * voice_volume / 100));
}
