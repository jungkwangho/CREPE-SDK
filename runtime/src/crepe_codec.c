/* crepe_codec.c - argument / return value codec (docs/protocol.md 7).
 *
 * Every getter is its own function so the linker (-ffunction-sections
 * -Wl,--gc-sections) drops the codecs of types no stub uses.
 * Targets are little-endian, so a value's bytes are its wire encoding.
 */
#include <string.h>
#include "crepe.h"
#include "crepe_rpc.h"

#if CREPE_ENABLED

static void take(rpc_args_t *a, void *dst, uint8_t n)
{
    if (a->n < n) {
        a->bad = 1;
        a->n = 0;
        return;
    }
    memcpy(dst, a->p, n);
    a->p += n;
    a->n = (uint8_t)(a->n - n);
}

uint8_t rpc_get_u8(rpc_args_t *a) { uint8_t v = 0; take(a, &v, 1); return v; }
uint16_t rpc_get_u16(rpc_args_t *a) { uint16_t v = 0; take(a, &v, 2); return v; }
uint32_t rpc_get_u32(rpc_args_t *a) { uint32_t v = 0; take(a, &v, 4); return v; }
float rpc_get_f32(rpc_args_t *a) { float v = 0; take(a, &v, 4); return v; }
#if CREPE_I64
uint64_t rpc_get_u64(rpc_args_t *a) { uint64_t v = 0; take(a, &v, 8); return v; }
double rpc_get_f64(rpc_args_t *a) { double v = 0; take(a, &v, 8); return v; }
#endif

/* length-prefixed data that stays in the receive buffer */
const uint8_t *rpc_get_bytes(rpc_args_t *a, uint8_t *len)
{
    uint8_t n = rpc_get_u8(a);
    const uint8_t *p = a->p;
    if (a->n < n) {
        a->bad = 1;
        a->n = 0;
        n = 0;
    } else {
        a->p += n;
        a->n = (uint8_t)(a->n - n);
    }
    if (len) *len = n;
    return p;
}

const char *rpc_get_str(rpc_args_t *a)
{
    uint8_t n;
    const uint8_t *p = rpc_get_bytes(a, &n);
    if (n == 0 || p[n - 1] != 0) { /* PC must send the terminating NUL */
        a->bad = 1;
        return "";
    }
    return (const char *)p;
}

void rpc_get_raw(rpc_args_t *a, void *dst, uint8_t n) { take(a, dst, n); }

void rpc_get_ref(rpc_args_t *a, void *dst, uint8_t n)
{
    if (rpc_get_u8(a) != 0x00) /* tag: a copy of the object (0x01 arena handles: later) */
        a->bad = 1;
    take(a, dst, n);
}

/* a byte buffer the function may write: it stays in crepe_buf */
uint8_t *rpc_get_buf(rpc_args_t *a, uint8_t *len)
{
    uint8_t n;
    const uint8_t *p;
    if (rpc_get_u8(a) != 0x02)
        a->bad = 1;
    p = rpc_get_bytes(a, &n);
    if (n == 0)
        a->bad = 1;
    *len = n;
    return (uint8_t *)p;
}

/* The RET is built in crepe_buf where the arguments were: writing the
 * return value could overwrite the buffer.  Move it to the end of crepe_buf
 * first (never backwards: the buffer lies before that spot), then
 * rpc_set_raw moves it down into place. */
uint8_t *rpc_buf_park(uint8_t *buf, uint8_t n)
{
    uint8_t *dst = crepe_buf + sizeof crepe_buf - n;
    memmove(dst, buf, n);
    return dst;
}

/* A scalar return value: the only value before the variable-size results,
 * at most 8 bytes after status + exec_us, and FRAME_MAX is at least 26, so
 * it always fits - no check (it is in every stub; AVR Flash budget). */
static void put(rpc_ret_t *r, const void *v, uint8_t n)
{
    memcpy(r->p, v, n);
    r->p += n;
}

/* A struct, a pointer argument's object or a buffer: checked against the
 * frame (CREPE_E_TOO_BIG); memmove because a parked buffer may overlap. */
void rpc_set_raw(rpc_ret_t *r, const void *v, uint8_t n)
{
    if (r->bad || (uint16_t)(r->end - r->p) < n) {
        r->bad = 1; /* the answer would not fit in a frame */
        return;
    }
    memmove(r->p, v, n);
    r->p += n;
}

void rpc_set_u8(rpc_ret_t *r, uint8_t v) { put(r, &v, 1); }
void rpc_set_u16(rpc_ret_t *r, uint16_t v) { put(r, &v, 2); }
void rpc_set_u32(rpc_ret_t *r, uint32_t v) { put(r, &v, 4); }
void rpc_set_f32(rpc_ret_t *r, float v) { put(r, &v, 4); }
#if CREPE_I64
void rpc_set_u64(rpc_ret_t *r, uint64_t v) { put(r, &v, 8); }
void rpc_set_f64(rpc_ret_t *r, double v) { put(r, &v, 8); }
#endif

#endif /* CREPE_ENABLED */
