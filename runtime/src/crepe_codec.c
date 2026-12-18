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

/* An arena object by its handle (u16), `need` bytes at least; else bad. */
static uint8_t *arena_arg(rpc_args_t *a, uint16_t need, uint16_t *size)
{
    uint16_t sz = 0;
    uint8_t *p = crepe_arena_ptr(rpc_get_u16(a), &sz);
    if (!p || sz < need)
        a->bad = 1;
    if (size)
        *size = p ? sz : 0;
    return p;
}

/* an arena object as a C string: its NUL must lie inside it */
static const char *arena_str(rpc_args_t *a)
{
    uint16_t sz, i;
    const uint8_t *p = arena_arg(a, 1, &sz);
    for (i = 0; p && i < sz; i++)
        if (!p[i])
            return (const char *)p;
    a->bad = 1;
    return "";
}

const char *rpc_get_str(rpc_args_t *a)
{
    uint8_t n;
    const uint8_t *p = rpc_get_bytes(a, &n);
    if (n == 0 && !a->bad) /* n 0 + handle: a board variable (protocol.md 7.3) */
        return arena_str(a);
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
/* T *: tag 0x00 + a copy of the object, taken into `local`; tag 0x01 +
 * handle: the arena object itself (nothing comes back in the RET for it:
 * the stub compares the pointer with `local`) */
void *rpc_get_refp(rpc_args_t *a, void *local, uint8_t n)
{
    uint8_t tag = rpc_get_u8(a);
    if (tag == 0x01) {
        uint8_t *p = arena_arg(a, n, 0);
        return p ? (void *)p : local;
    }
    if (tag != 0x00)
        a->bad = 1;
    take(a, local, n);
    return local;
}

uint8_t *rpc_get_buf(rpc_args_t *a, uint8_t *len)
{
    uint8_t n;
    const uint8_t *p;
    uint8_t tag = rpc_get_u8(a);
    if (tag == 0x01) {
        /* a board array: the function writes into it, nothing comes back
         * (n 0: nothing to park or send) */
        uint8_t *q = arena_arg(a, 1, 0);
        *len = 0;
        return q ? q : crepe_buf;
    }
    if (tag != 0x02)
        a->bad = 1;
    p = rpc_get_bytes(a, &n);
    if (n == 0)
        a->bad = 1;
    *len = n;
    return (uint8_t *)p;
}

/* A struct's pointer field (docs/protocol.md 7.6): n u8 + n bytes after
 * the object, n = 0 for NULL.  The field points at the bytes in the
 * receive buffer, for the call. */
uint8_t *rpc_get_pdata(rpc_args_t *a, uint8_t *len)
{
    uint8_t n;
    const uint8_t *p;
    if (a->n && a->p[0] == 0xFF) { /* 0xFF + handle: a board variable */
        a->p++;
        a->n--;
        if (len) *len = 0; /* nothing to park or send back */
        return arena_arg(a, 1, 0);
    }
    p = rpc_get_bytes(a, &n);
    if (len) *len = n;
    return n ? (uint8_t *)p : 0;
}

/* a `const char *` field: its NUL must have come too.  A failed read gives
 * n 0 and so NULL from rpc_get_pdata (with bad set): p[n - 1] is safe. */
const char *rpc_get_pstr(rpc_args_t *a)
{
    uint8_t n;
    if (a->n && a->p[0] == 0xFF) {
        a->p++;
        a->n--;
        return arena_str(a);
    }
    const uint8_t *p = rpc_get_pdata(a, &n);
    if (p && p[n - 1] != 0) {
        a->bad = 1;
        return 0;
    }
    return (const char *)p;
}

/* The RET is built in crepe_buf where the arguments were: writing the
 * return value could overwrite the buffer.  Move it to the end of crepe_buf
 * first (never backwards: the buffer lies before that spot), then
 * rpc_set_raw moves it down into place.  A STREAM run builds its answer in
 * the scheduler's buffer, a CALL on the worker task in the worker's (same
 * layout): the end of the buffer the bytes are in, not crepe_buf's, which
 * may hold a frame being received. */
#if CREPE_STREAM_SLOTS || CREPE_CALL_TASK
#define PARK_END(b) rpc_park_end(b)
#else
#define PARK_END(b) (crepe_buf + sizeof crepe_buf)
#endif
uint8_t *rpc_buf_park(uint8_t *buf, uint8_t n)
{
    uint8_t *dst = PARK_END(buf) - n;
    memmove(dst, buf, n);
    return dst;
}

/* A scalar return value: the only value before the variable-size results,
 * at most 9 bytes (an address: its size + 8 on the simulator) after
 * status + exec_us, and FRAME_MAX is at least 26, so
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

/* flag (0 NULL, 1 the whole text, 2 cut short) + n + the bytes, no NUL.
 * The text is measured before anything is written: it may lie in the
 * receive buffer the answer is written over (a `const char *` argument
 * given back); memmove copies it whole before the flag goes in front. */
void rpc_set_str(rpc_ret_t *r, const char *s, uint16_t after, uint8_t lim)
{
    uint16_t room;
    uint8_t n = 0, flag = 0;
    if (r->bad || (uint16_t)(r->end - r->p) < (uint16_t)(2u + after)) {
        r->bad = 1;
        return;
    }
    room = (uint16_t)((uint16_t)(r->end - r->p) - 2u - after);
    if (room > lim) room = lim;
    if (s) {
        flag = 1;
        while (n < room && s[n]) n++;
        /* at lim nothing further may be read: no NUL seen, so cut short */
        if (n == room && (n == lim || s[n])) flag = 2;
        memmove(r->p + 2, s, n);
    }
    r->p[0] = flag;
    r->p[1] = n;
    r->p += 2 + n;
}

/* n (the pointer's size on this board) + the address */
void rpc_set_addr(rpc_ret_t *r, const void *p)
{
    uintptr_t v = (uintptr_t)p;
    uint8_t n = (uint8_t)sizeof v;
    put(r, &n, 1);
    put(r, &v, n);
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
