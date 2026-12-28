/* The PCM side of the PC-9801-86 sound board: a 32 KB FIFO at ports
 * A460h-A46Eh that is drained at the sample rate and raises IRQ 12 (vector 14h)
 * when it runs low. Behaviour follows Neko Project II's cbus/pcm86io.c. Of the
 * FM half only the two timers are modelled (sound/opntimer.c): they share the
 * board's interrupt, and no FM sound is made. */
#include "machine.h"

#define FIFO 0x8000
#define OUTPUT_RATE 44100

/* Sample rates in eighths of a hertz. */
static const uint32_t rates[8] = {352800, 264600, 176400, 132300, 88200, 66150, 44010, 33075};

static uint8_t data[FIFO];
static uint32_t head, fill;
static uint8_t control, format = 0x32, board_flags = 0x40, volume = 15, clock_bit;
static uint32_t threshold = 0x80;
static int flag, armed, pending;
static int16_t held[2];
static uint32_t phase; /* source samples owed, in units of 1/(8 * OUTPUT_RATE) */
static int64_t owed;   /* output frames owed, in millionths */

/* The OPN timers: A counts in steps of 18 us, B in steps of 16 times that. */
#define TIMER_STEP 18028 /* nanoseconds */

static uint8_t fm_index, fm_registers[0x100], fm_status;
static int64_t timer_left[2]; /* nanoseconds; 0 while the timer is stopped */
static int timer_pending;

static int64_t timer_period(int t) {
    if (t) return (int64_t)TIMER_STEP * 16 * (256 - fm_registers[0x26]);
    return (int64_t)TIMER_STEP * (1024 - (fm_registers[0x24] << 2 | (fm_registers[0x25] & 3)));
}

/* Register 27h: load (bits 0-1), interrupt enable (2-3), flag reset (4-5). */
static void timer_control(uint8_t v) {
    fm_status &= (uint8_t)~(v >> 4 & 3);
    for (int t = 0; t < 2; t++) {
        if (!(v & 1 << t)) timer_left[t] = 0;
        else if (!timer_left[t]) timer_left[t] = timer_period(t);
    }
    if (!fm_status) timer_pending = 0;
}

static void timers_advance(int microseconds) {
    for (int t = 0; t < 2; t++) {
        if (!timer_left[t]) continue;
        for (timer_left[t] -= (int64_t)microseconds * 1000; timer_left[t] <= 0; timer_left[t] += timer_period(t))
            if (fm_registers[0x27] & 4 << t && !(fm_status & 1 << t)) {
                fm_status |= (uint8_t)(1 << t);
                timer_pending = 1;
            }
    }
}

static unsigned frame_bytes(void) { /* bytes for one sample of every enabled channel */
    unsigned channels = (format >> 4 & 3) == 3 ? 2 : 1;
    return channels * (format & 0x40 ? 1 : 2);
}

static int16_t take(void) {
    int high = data[head], low = 0;
    head = (head + 1) % FIFO;
    fill--;
    if (!(format & 0x40)) {
        low = data[head];
        head = (head + 1) % FIFO;
        fill--;
    }
    return (int16_t)(high << 8 | low); /* big endian */
}

static void next_sample(void) {
    if (fill < frame_bytes()) {
        held[0] = held[1] = 0;
        return;
    }
    unsigned sides = format >> 4 & 3;
    int16_t first = take();
    if (sides == 3) {
        held[0] = first;
        held[1] = take();
    } else {
        held[0] = sides & 2 ? first : 0;
        held[1] = sides & 1 ? first : 0;
    }
}

static void check(void) {
    if (armed && control & 0x80 && fill <= threshold) {
        armed = 0;
        flag = 1;
        if (control & 0x20) pending = 1;
    }
}

/* Play for a stretch of machine time, writing 44.1 kHz stereo to out. Returns
 * the number of frames, at most PCM86_FRAMES. */
int pcm86_advance(int microseconds, int16_t *out) {
    int frames = 0;
    timers_advance(microseconds);
    owed += (int64_t)microseconds * OUTPUT_RATE;
    for (; owed >= 1000000 && frames < PCM86_FRAMES; owed -= 1000000, frames++) {
        if (control & 0x80 && !(control & 0x40)) {
            for (phase += rates[control & 7]; phase >= 8 * OUTPUT_RATE; phase -= 8 * OUTPUT_RATE) next_sample();
        } else held[0] = held[1] = 0;
        for (int side = 0; side < 2; side++) out[frames * 2 + side] = (int16_t)(held[side] * volume / 15);
    }
    check();
    return frames;
}

/* 1 once for each time the board requests its interrupt; put back if refused. */
int pcm86_interrupt_pending(void) { return pending || timer_pending; }
void pcm86_interrupt_taken(void) { pending = timer_pending = 0; }

int pcm86_out(uint16_t port, uint8_t v) {
    switch (port) {
    case 0xa460: board_flags = (uint8_t)((board_flags & 0xfe) | (v & 1)); return 1;
    case 0xa466:
        if ((v & 0xe0) == 0xa0) volume = ~v & 15;
        return 1;
    case 0xa468:
        if (v & 8 && !(control & 8)) head = fill = 0;
        if (!(v & 0x10)) flag = pending = 0;
        control = v;
        if (fill <= threshold) flag = 1;
        return 1;
    case 0xa46a:
        if (control & 0x20) threshold = v == 0xff ? 0x7ffc : (uint32_t)(v + 1) << 7;
        else if ((v & 0x0f) != 0x0f) format = v;
        return 1;
    case 0xa46c:
        if (fill < FIFO) data[(head + fill++) % FIFO] = v;
        armed = 1;
        return 1;
    case 0x188: fm_index = v; return 1;
    case 0x18a:
        fm_registers[fm_index] = v;
        if (fm_index == 0x27) timer_control(v);
        return 1;
    }
    return 0;
}

int pcm86_in(uint16_t port, uint8_t *value) {
    switch (port) {
    case 0xa460: *value = board_flags; return 1;
    case 0xa466: /* full, empty, and a bit that follows the sample clock */
        clock_bit ^= 1;
        *value = (uint8_t)((fill >= FIFO ? 0x80 : 0) | (fill < frame_bytes() ? 0x40 : 0) | clock_bit);
        return 1;
    case 0xa468:
        *value = (uint8_t)((control & ~0x10) | (flag && control & 0x20 ? 0x10 : 0));
        return 1;
    case 0xa46a: *value = format; return 1;
    case 0x188: *value = fm_status; return 1; /* never busy */
    }
    return 0;
}
