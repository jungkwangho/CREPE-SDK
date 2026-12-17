/* Example "logic" file for the host build (crepe-sim): no hardware headers. */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "logic.h"
#include "crepe_host.h"
#include "crepe.h"

static int32_t counter;

/* Add two numbers. */
int32_t add(int32_t a, int32_t b) { return a + b; }

/* Pretend LED: remembers the last level. */
void led_on(pin_t pin) { (void)pin; counter++; }

uint16_t adc_read(uint8_t ch) { return (uint16_t)(512u + ch); }

float scale(float x, float k) { return x * k; }

double half(double x) { return x / 2.0; }

int16_t neg(int16_t v) { return (int16_t)-v; }

bool is_even(int v) { return (v % 2) == 0; }

uint32_t counter_get(void) { return (uint32_t)counter; }

int8_t sat_add_i8(int8_t a, int8_t b)
{
    int s = a + b;
    return (int8_t)(s > 127 ? 127 : s < -128 ? -128 : s);
}

/* Prints raw text on the wire, like Serial.print on a single-UART board. */
void say_hello(void) { crepe_host_print("hello from sim\n"); }

/* Move a point by (dx, dy). */
void point_move(point_t *p, int16_t dx, int16_t dy) { p->x += dx; p->y += dy; }

/* Squared distance from the origin. */
int32_t point_norm2(point_t p) { return (int32_t)p.x * p.x + (int32_t)p.y * p.y; }

point_t point_make(int16_t x, int16_t y) { point_t p = { x, y }; return p; }

/* Fill in a reading of sensor `id`. */
bool sensor_read(uint8_t id, struct sensor *out)
{
    out->id = id;
    out->temp = 21.5f + id;
    strcpy(out->name, "temp");
    out->hist[0] = 10; out->hist[1] = 20; out->hist[2] = 33;
    out->pos.x = (int16_t)(id * 2);
    out->pos.y = -1;
    return true;
}

float sensor_avg(const struct sensor *s) { return (s->hist[0] + s->hist[1] + s->hist[2]) / 3.0f; }

void get_counter(uint32_t *out) { *out = (uint32_t)counter; }

/* Write 0, 2, 4, ... into buf. */
uint8_t fill(uint8_t *buf, uint8_t len)
{
    uint8_t i;
    for (i = 0; i < len; i++) buf[i] = (uint8_t)(i * 2);
    return len;
}

void name_get(char *out) { strcpy(out, "sim"); }

/* Prints a string, returns its length. */
unsigned int lcd_print(const char *s) { return (unsigned int)strlen(s); }

/* Traces each step: %trace shows them (CREPE_TRACE, crepe.h). */
void trace_steps(uint8_t n)
{
    uint8_t i;
    for (i = 0; i < n; i++) {
        CREPE_TRACE("step", i);
        CREPE_TRACE("half", i * 0.5f);
    }
}

/* not bound: */
static int helper(int x) { return x * 2; }
int _internal(void) { return helper(1); }
// @norpc
void dangerous(void) {}

/* Returned pointers: a C string comes back as its text, any other pointer
 * as its address. */
const char *version(void) { return "sim 1.0"; }

/* Gives its argument back (the text lies in the receive buffer). */
const char *echo(const char *s) { return s; }

/* NULL when off. */
const char *maybe(uint8_t on) { return on ? "on" : 0; }

/* Writes into the caller's buffer and returns it (as strcpy does). */
char *label(char *out, uint8_t id)
{
    out[0] = 'L';
    out[1] = (char)('0' + id % 10);
    out[2] = 0;
    return out;
}

/* Longer than an answer can carry: cut short. */
const char *long_text(void)
{
    static char t[300];
    if (!t[0]) {
        memset(t, 'x', sizeof t - 1);
    }
    return t;
}

static point_t origin_pt;
/* Where a static point lies. */
const point_t *origin(void) { return &origin_pt; }

/* Always NULL. */
void *nothing(void) { return 0; }

/* A point in the simulator's RAM window (MEM_READ's 0x20000000..), returned
 * as a board would: the shell reads what it points to. */
extern uint8_t crepe_host_ram[];
const point_t *ram_point(void)
{
    point_t p = {5, -6};
    memcpy(crepe_host_ram + 16, &p, sizeof p);
    return (const point_t *)(uintptr_t)0x20000010u;
}

/* "name:level" into m.out (the shell sends the whole array it names):
 * the length written; 255 when out is NULL. */
uint8_t msg_fmt(msg_t m)
{
    if (!m.out) return 255;
    return (uint8_t)sprintf(m.out, "%s:%u", m.name ? m.name : "?", m.level);
}

/* The same through a pointer, and the level goes up. */
void msg_bump(msg_t *m)
{
    m->level++;
    if (m->out) sprintf(m->out, "%s:%u", m->name ? m->name : "?", m->level);
}

/* The buffer field back as the return value: the stub reads it where the
 * buffer moved to. */
char *msg_into(msg_t m)
{
    if (m.out) sprintf(m.out, "<%s>", m.name ? m.name : "?");
    return m.out;
}

/* Functions that keep a pointer past the call, as a driver keeps its
 * buffer: give them a board variable (`board char nm[8]`), whose memory
 * lives on; a copy sent with the call is gone when it returns. */
static const char *kept_name;
void name_keep(const char *s) { kept_name = s; }
const char *name_kept(void) { return kept_name ? kept_name : "(none)"; }

static point_t *watched;
void point_watch(point_t *p) { watched = p; }
/* Moves the watched point one step right. */
void point_tick(void) { if (watched) watched->x++; }
