/* The PC-98 bus mouse: an 8255 at 7FD9h-7FDFh holding movement counters and
 * buttons, and a timer interrupt on IRQ 13 (vector 15h) at 120 Hz or slower.
 * Behaviour follows Neko Project II's io/mouseif.c. */
#include "machine.h"

static int moved_x, moved_y;      /* movement not yet latched */
static int latch_x, latch_y;
static int left_down, right_down;
static uint8_t port_c = 0xf0;     /* 80h latch, 40h select y, 20h high nibble, 10h interrupt off */
static int rate_shift;

void mouse_move(int dx, int dy) { moved_x += dx; moved_y += dy; }
void mouse_buttons(int left, int right) { left_down = left; right_down = right; }
int mouse_idle(void) { return !moved_x && !moved_y; }

static int clamp(int v) { return v < -128 ? -128 : v > 127 ? 127 : v; }

static void set_port_c(uint8_t v) {
    if (v & 0x80 && !(port_c & 0x80)) {
        latch_x = clamp(moved_x);
        latch_y = clamp(moved_y);
        moved_x = moved_y = 0;
    }
    port_c = v;
}

int mouse_out(uint16_t port, uint8_t v) {
    if (port == 0x7fdd) set_port_c(v);
    else if (port == 0x7fdf) { /* 8255 control: set or reset one bit of port C */
        if (!(v & 0x80)) {
            unsigned bit = v >> 1 & 7;
            set_port_c((uint8_t)((port_c & ~(1u << bit)) | (unsigned)(v & 1) << bit));
        }
    } else if (port == 0xbfdb) rate_shift = v & 3;
    else return 0;
    return 1;
}

uint8_t mouse_read(void) {
    int v = port_c & 0x40 ? (port_c & 0x80 ? latch_y : moved_y) : (port_c & 0x80 ? latch_x : moved_x);
    uint8_t buttons = (uint8_t)(0x40 | (left_down ? 0 : 0x80) | (right_down ? 0 : 0x20));
    return buttons | ((port_c & 0x20 ? v >> 4 : v) & 0x0f);
}

/* Interrupts per second the program asks for, or 0 while they are off. */
int mouse_interrupt_rate(void) { return port_c & 0x10 ? 0 : 120 >> rate_shift; }
