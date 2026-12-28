/* The PC-98 keyboard: scan codes arrive on port 41h with IRQ 1 (vector 09h).
 * The BIOS handler for that vector fills the buffer and key bitmap that the
 * INT 18h functions read; a handler the game installs may read the port too.
 * Releases have bit 7 set. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"

#define QUEUE 64

static uint8_t pending[QUEUE]; /* from the host, not yet delivered */
static int pending_count;
static uint16_t buffer[16];    /* BIOS buffer: scan code high, character low */
static int buffer_count;
static uint8_t matrix[16];
static uint8_t latched;
static int ready;

void keyboard_event(uint8_t code) {
    if (pending_count < QUEUE) pending[pending_count++] = code;
}

/* Moves the next scan code to the port. Returns 0 when there is none. */
int keyboard_next(void) {
    if (ready || !pending_count) return ready;
    latched = pending[0];
    memmove(pending, pending + 1, (size_t)--pending_count);
    ready = 1;
    return 1;
}

uint8_t keyboard_data(void) { ready = 0; return latched; }
uint8_t keyboard_status(void) { return (uint8_t)(ready << 1); }

void keyboard_bios_handler(void) {
    uint8_t code = latched, key = code & 0x7f;
    ready = 0;
    if (code & 0x80) {
        matrix[key >> 3] &= (uint8_t)~(1u << (key & 7));
        return;
    }
    matrix[key >> 3] |= (uint8_t)(1u << (key & 7));
    uint8_t character = key == 0x1c ? 0x0d : key == 0x34 ? 0x20 : key == 0x00 ? 0x1b : 0;
    if (buffer_count < 16) buffer[buffer_count++] = (uint16_t)(key << 8 | character);
}

int keyboard_peek(uint16_t *word) {
    if (buffer_count) *word = buffer[0];
    return buffer_count != 0;
}
void keyboard_drop(void) {
    if (buffer_count) memmove(buffer, buffer + 1, (size_t)--buffer_count * sizeof *buffer);
}
uint8_t keyboard_group(uint8_t group) { return matrix[group & 15]; }
