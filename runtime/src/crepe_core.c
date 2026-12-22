/* crepe_core.c - dispatcher: HELLO, PING, CALL (with SEQ de-duplication),
 * MEM_READ / MEM_WRITE, REG_RANGES / REG_READ / REG_WRITE.  docs/protocol.md 3-5.
 */
#include <string.h>
#include "crepe.h"
#include "crepe_rpc.h"
#if CREPE_NET
#include "crepe_net.h"
#endif

#if CREPE_ENABLED

/* The build ID in HELLO.  0 here: after the link the build writes a hash of
 * the image into the ELF (`crepe build-id --stamp`, tools/pio/gen_rpc.py and
 * idf/crepe_bind.py), before the .bin/.hex is made from it.  volatile: the
 * compiler would otherwise put the 0 it sees into send_hello().  GCC keeps a
 * const volatile in .data on 32-bit targets (4 bytes of RAM, set from flash
 * at boot), in flash on AVR (PROGMEM). */
const volatile uint32_t crepe_build_id RPC_ROM = CREPE_BUILD_ID;

#if defined(CREPE_PORT_ESP32)
portMUX_TYPE crepe_mux = portMUX_INITIALIZER_UNLOCKED; /* CREPE_IRQ_SAVE (crepe_config.h) */
#endif

static uint8_t last_seq; /* SEQ of the last CALL that was executed, 0 = none */

/* Requests whose retransmission must not run twice (docs/protocol.md 3):
 * CALL, and the register accesses (a register read may clear what it
 * reads, a write may push into a FIFO), ALLOC / FREE and STREAM (its start
 * runs the function once and takes a slot) - a new one goes here, not just
 * in its handler. */
static uint8_t is_dedup_type(uint8_t type)
{
    return type == CREPE_T_CALL || type == CREPE_T_REG_READ || type == CREPE_T_REG_WRITE || type == CREPE_T_ALLOC ||
           type == CREPE_T_FREE || type == CREPE_T_STREAM;
}

#if CREPE_CALL_TASK
static uint8_t call_running(void); /* a CALL on the worker task, not answered yet */
static uint8_t call_gen;           /* HELLOs: the answer of a call from before is dropped */
#endif

#if CREPE_RETAIN
static uint8_t retain_buf[CREPE_FRAME_MAX + 4];
static crepe_len_t retain_len;
#endif

#define FEATURES ((uint16_t)( \
    (CREPE_LOG ? CREPE_F_LOG : 0) | (CREPE_RETAIN ? CREPE_F_RETAIN : 0) | \
    (CREPE_MEM ? CREPE_F_MEM : 0) | (CREPE_I64 ? CREPE_F_I64 : 0) | \
    (CREPE_REG ? CREPE_F_REG : 0) | (CREPE_SAMPLE ? CREPE_F_SAMPLE : 0) | \
    (CREPE_TRACE_ENABLED ? CREPE_F_TRACE : 0) | (CREPE_ARENA_SIZE ? CREPE_F_ARENA : 0) | \
    (CREPE_STREAM_SLOTS ? CREPE_F_STREAM : 0) | (CREPE_SIM ? CREPE_F_SIM : 0)))

#if CREPE_USB_RESET
uint8_t crepe_usb_reset_on;
#define FEATURES_USB ((uint16_t)(crepe_usb_reset_on ? CREPE_F_USB_RESET : 0))
#else
#define FEATURES_USB 0
#endif
#if CREPE_CALL_TASK
extern uint8_t crepe_call_async;
/* calls on the worker: requests are answered during a call */
#define FEATURES_CALL ((uint16_t)(crepe_call_async ? CREPE_F_CALL_TASK : 0))
#else
#define FEATURES_CALL 0
#endif
#if CREPE_NET
#define FEATURES_NET CREPE_F_NET
#else
#define FEATURES_NET 0
#endif
#define FEATURES_NOW ((uint16_t)(FEATURES | FEATURES_USB | FEATURES_CALL | FEATURES_NET))

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }

/* send a response built in `buf` (a frame buffer); remember it when it ends
 * a CALL */
static void reply_from(uint8_t *buf, crepe_len_t plen, uint8_t seq, uint8_t type, uint8_t final_call)
{
    crepe_frame_send(buf, plen, seq, type);
#if CREPE_RETAIN
    if (final_call) {
        retain_len = (crepe_len_t)(plen + 5);
        memcpy(retain_buf, buf, retain_len);
    }
#else
    (void)final_call;
#endif
}

static void reply(crepe_len_t plen, uint8_t seq, uint8_t type, uint8_t final_call)
{
    reply_from(crepe_buf, plen, seq, type, final_call);
}

static void err(uint8_t seq, uint8_t code, uint8_t ndetail, uint16_t detail, uint8_t final_call)
{
    crepe_buf[3] = code;
    put16(crepe_buf + 4, detail);
    reply((crepe_len_t)(1 + ndetail), seq, CREPE_T_ERR, final_call);
}

static void send_hello(uint8_t seq)
{
    uint8_t *p = crepe_buf + 3;
    p[0] = CREPE_PROTO_VER;
    put16(p + 1, FEATURES_NOW);
    put32(p + 3, CREPE_ROM_U32(&RPC_MANIFEST_HASH));
#if defined(CREPE_PORT_AVR)
    put32(p + 7, pgm_read_dword((const uint32_t *)&crepe_build_id));
#else
    put32(p + 7, crepe_build_id); /* a volatile read: the stamped value */
#endif
    p[11] = CREPE_FRAME_MAX;
    put16(p + 12, CREPE_ARENA_SIZE);
    put32(p + 14, CREPE_RAM_START);
    put32(p + 18, CREPE_RAM_END);
    p[22] = CREPE_STREAM_SLOTS;
    p[23] = CREPE_HANDLES;
    reply(24, seq, CREPE_T_HELLO, 0);
}

#if CREPE_SAMPLE
static void smp_init(void);
#endif
#if CREPE_STREAM_SLOTS
static void st_clear(void);
#endif
#if CREPE_ARENA_SIZE
static void arena_clear(void);
#endif


void crepe_init(void)
{
    last_seq = 0;
#if CREPE_CALL_TASK
    call_gen++;
#endif
#if CREPE_ARENA_SIZE
    arena_clear(); /* the shell drops its board variables at this HELLO (review #49 L1) */
#endif
#if CREPE_TXQ
    crepe_txq_init();
#endif
#if CREPE_SAMPLE
    smp_init();
#endif
#if CREPE_STREAM_SLOTS
    st_clear();
#endif
#ifdef CREPE_INIT_HOOK
    CREPE_INIT_HOOK(); /* ESP32: the core dump's report, before the HELLO */
#endif
    send_hello(0);
}

/* A retransmission of the request that ran last: its answer again (or
 * E_RESULT_LOST without RETAIN), never a second run */
static uint8_t resent(uint8_t seq)
{
    if (seq != last_seq)
        return 0;
#if CREPE_RETAIN
    crepe_frame_tx_raw(retain_buf, retain_len);
#else
    err(seq, CREPE_E_RESULT_LOST, 0, 0, 0);
#endif
    return 1;
}

/* A dedup request refused before it ran: forget the SEQ, so a later
 * request whose SEQ comes round to it runs (review #32 L3) */
static void refuse(uint8_t seq, uint8_t code, uint8_t ndetail, uint16_t detail)
{
    last_seq = 0;
    err(seq, code, ndetail, detail, 0);
}

#if CREPE_ARENA_SIZE
/* The arena (docs/protocol.md 5.10): objects at offsets in one block, a
 * handle each; size 0 = a free handle.  At most CREPE_HANDLES objects, so
 * a first fit over the gaps between them is cheap. */
#ifdef CREPE_ARENA_MEM
#define ARENA CREPE_ARENA_MEM
#else
static uint8_t arena_mem[CREPE_ARENA_SIZE] __attribute__((aligned(8)));
#define ARENA arena_mem
#endif
static struct {
    uint16_t off, size;
} arena_obj[CREPE_HANDLES];

static void arena_clear(void) { memset(arena_obj, 0, sizeof arena_obj); }

uint8_t *crepe_arena_ptr(uint16_t handle, uint16_t *size)
{
    if (handle >= CREPE_HANDLES || !arena_obj[handle].size)
        return 0;
    if (size)
        *size = arena_obj[handle].size;
    return ARENA + arena_obj[handle].off;
}

/* the object ending nearest above `at` (the end of the gap starting there) */
static uint16_t gap_end(uint16_t at)
{
    uint16_t end = CREPE_ARENA_SIZE, k;
    for (k = 0; k < CREPE_HANDLES; k++)
        if (arena_obj[k].size && arena_obj[k].off >= at && arena_obj[k].off < end)
            end = arena_obj[k].off;
    return end;
}

/* every gap's start: 0 and each object's end; `largest`/`total` free */
static int32_t arena_fit(uint16_t size, uint8_t align, uint16_t *largest, uint16_t *total)
{
    int32_t best = -1;
    int16_t k;
    *largest = *total = 0;
    for (k = -1; k < (int16_t)CREPE_HANDLES; k++) {
        uint16_t at, end, a;
        if (k >= 0 && !arena_obj[k].size)
            continue;
        at = k < 0 ? 0 : (uint16_t)(arena_obj[k].off + arena_obj[k].size);
        if (k < 0 && gap_end(0) == 0)
            continue;
        end = gap_end(at);
        if (end <= at)
            continue;
        *total = (uint16_t)(*total + (end - at));
        if (end - at > *largest)
            *largest = (uint16_t)(end - at);
        /* aligned in memory, not just in offset (the block may not be) */
        a = (uint16_t)(((uintptr_t)(ARENA + at) + align - 1u) / align * align - (uintptr_t)ARENA);
        if (a >= at && (uint32_t)a + size <= end && (best < 0 || a < best))
            best = a;
    }
    return best;
}

/* ALLOC: size u16 + align u8 -> handle u16 + addr u32 (zeroed) */
static void do_alloc(uint8_t seq, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    uint16_t size, largest, total, h;
    uint8_t align;
    int32_t at;
    if (resent(seq))
        return;
#if CREPE_CALL_TASK
    if (call_running()) { /* the call may use the arena */
        refuse(seq, CREPE_E_BUSY, 0, 0);
        return;
    }
#endif
    if (plen != 3) {
        refuse(seq, CREPE_E_ARGS, 0, 0);
        return;
    }
    size = get16(p);
    align = p[2] ? p[2] : (uint8_t)(sizeof(void *) < 8 ? 8 : sizeof(void *));
    if (!size || align > 16 || (align & (align - 1u))) {
        refuse(seq, CREPE_E_ARGS, 0, 0);
        return;
    }
    for (h = 0; h < CREPE_HANDLES && arena_obj[h].size; h++) {
    }
    at = arena_fit(size, align, &largest, &total);
    if (h == CREPE_HANDLES || at < 0) {
        /* no handle left reads as no room: free and largest say which */
        last_seq = 0;
        p[0] = CREPE_E_ARENA_FULL;
        put16(p + 1, size);
        put16(p + 3, total);
        put16(p + 5, h == CREPE_HANDLES ? 0 : largest);
        reply(7, seq, CREPE_T_ERR, 0);
        return;
    }
    arena_obj[h].off = (uint16_t)at;
    arena_obj[h].size = size;
    memset(ARENA + at, 0, size);
    last_seq = seq;
    p[0] = 0;
    put16(p + 1, h);
    put32(p + 3, CREPE_PTR_TO_ADDR(ARENA + at));
    reply(7, seq, CREPE_T_RET, 1);
}

/* FREE: handle u16; 0xFFFF frees every object */
static void do_free(uint8_t seq, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    uint16_t h;
    if (resent(seq))
        return;
#if CREPE_CALL_TASK
    if (call_running()) { /* the call may use what it frees */
        refuse(seq, CREPE_E_BUSY, 0, 0);
        return;
    }
#endif
    if (plen != 2) {
        refuse(seq, CREPE_E_ARGS, 0, 0);
        return;
    }
    h = get16(p);
    if (h == 0xFFFF) {
        arena_clear();
    } else if (!crepe_arena_ptr(h, 0)) {
        refuse(seq, CREPE_E_BAD_HANDLE, 2, h);
        return;
    } else {
        arena_obj[h].size = 0;
    }
    last_seq = seq;
    p[0] = 0;
    reply(1, seq, CREPE_T_RET, 1);
}
#else
uint8_t *crepe_arena_ptr(uint16_t handle, uint16_t *size)
{
    (void)handle;
    (void)size;
    return 0;
}
#endif

/* Run a CALL laid out in a frame buffer (`p`: its payload, fid then the
 * arguments) and build its answer there: status, exec_us, the results.
 * The payload length of the answer; *type RET or ERR. */
static crepe_len_t run_call(uint8_t *p, crepe_len_t plen, rpc_fn_t fn, rpc_sig_t stub, uint8_t *type)
{
    rpc_args_t a;
    rpc_ret_t r;
    uint8_t rc;
    uint32_t t0;
    a.p = p + 2;
    a.n = (uint8_t)(plen - 2);
    a.bad = 0;
    r.p = p + 5;                     /* status(1) + exec_us(4) precede the value */
    r.end = p + (CREPE_FRAME_MAX - 1);
    r.bad = 0;
    t0 = crepe_micros();
    rc = (uint8_t)stub(fn, &a, &r);
    t0 = crepe_micros() - t0;
    if (rc == RPC_OK && r.bad)
        rc = CREPE_E_TOO_BIG;
    if (rc != RPC_OK) {
        p[0] = rc;
        *type = CREPE_T_ERR;
        return 1;
    }
    p[0] = 0;
    put32(p + 1, t0);
    *type = CREPE_T_RET;
    return (crepe_len_t)(r.p - p);
}

#if CREPE_CALL_TASK
/* ---- calls on a task of their own (docs/protocol.md 5.20) ----------------
 * crepe_poll()'s task checks a CALL, copies it to call_buf, sends BUSY and
 * wakes the port's worker, which runs it there (crepe_call_work).  The
 * answer goes out from crepe_poll()'s task again (crepe_call_poll): every
 * frame and all the protocol's state (SEQ, the kept answer) stay on one
 * task; the worker only runs the function.  call_state hands call_buf
 * from one task to the other. */
uint8_t crepe_call_async;
static uint8_t call_buf[CREPE_FRAME_MAX + 4];
static uint8_t call_state; /* CALL_IDLE, CALL_QUEUED (the worker's), CALL_DONE */
#define CALL_IDLE 0
#define CALL_QUEUED 1
#define CALL_DONE 2
static uint8_t call_seq, call_type;
#if CREPE_NET
/* the link the CALL came on: its answer goes there (12.5), and only while
 * that network session lasts */
static uint8_t call_link;
static int8_t call_slot;
static uint32_t call_sess;
#endif
static uint8_t call_gen_at;           /* call_gen when it started */
static crepe_len_t call_plen;         /* the request's payload, then the answer's */
static rpc_fn_t call_fn;
static rpc_sig_t call_stub;
#if defined(_MSC_VER) && !defined(__clang__)
#if !defined(_M_IX86) && !defined(_M_X64)
#error "CREPE_CALL_TASK with MSVC: x86/x64 only (volatile is acquire/release there, /volatile:ms)"
#endif
/* MSVC on x86/x64: volatile accesses are acquire / release (/volatile:ms) */
#define CALL_LOAD() (*(volatile uint8_t *)&call_state)
#define CALL_STORE(v) (*(volatile uint8_t *)&call_state = (uint8_t)(v))
#else
#define CALL_LOAD() __atomic_load_n(&call_state, __ATOMIC_ACQUIRE)
#define CALL_STORE(v) __atomic_store_n(&call_state, (uint8_t)(v), __ATOMIC_RELEASE)
#endif

static uint8_t call_running(void) { return crepe_call_async && CALL_LOAD() != CALL_IDLE; }

void crepe_call_work(void)
{
    uint8_t type;
    if (CALL_LOAD() != CALL_QUEUED)
        return;
    call_plen = run_call(call_buf + 3, call_plen, call_fn, call_stub, &type);
    call_type = type;
    CALL_STORE(CALL_DONE);
    crepe_port_call_done();
}

void crepe_call_poll(void)
{
    if (CALL_LOAD() != CALL_DONE)
        return;
    if (call_gen_at == call_gen) {
        /* kept for a resend of this CALL only while its SEQ is still the
         * last (stop and wait: the PC resends one only when no BUSY came,
         * and then it has sent nothing else).  Any request since means the
         * PC saw BUSY and never resends the CALL - and a REG write or read
         * among them keeps its own answer for its own resend (review A-L1). */
#if CREPE_NET
        uint8_t rl = crepe_rx_link;
        int8_t rs = crepe_rx_slot;
        if (!CREPE_LINK_IS_NET(call_link) || crepe_net_session(call_slot) == call_sess) {
            crepe_rx_link = call_link; /* poll task: nothing else answers now */
            crepe_rx_slot = call_slot;
            reply_from(call_buf, call_plen, call_seq, call_type, last_seq == call_seq);
        }
        crepe_rx_link = rl;
        crepe_rx_slot = rs;
#else
        reply_from(call_buf, call_plen, call_seq, call_type, last_seq == call_seq);
#endif
    }
    CALL_STORE(CALL_IDLE);
}
#endif

static void do_call(uint8_t seq, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    uint16_t fid;
    uint8_t sig, type;
    rpc_fn_t fn;
    rpc_sig_t stub;

#if CREPE_CALL_TASK
    if (crepe_call_async) {
        crepe_call_poll(); /* an answer ready goes first: this may resend its CALL */
        if (CALL_LOAD() != CALL_IDLE) {
            if (seq == call_seq && call_gen_at == call_gen) {
                /* the running CALL again (its BUSY was lost): BUSY again */
                uint8_t busy[5];
                crepe_frame_send(busy, 0, seq, CREPE_T_BUSY);
                return;
            }
            refuse(seq, CREPE_E_BUSY, 0, 0);
            return;
        }
    }
#endif
    if (plen < 2) {
        refuse(seq, CREPE_E_ARGS, 0, 0);
        return;
    }
    if (resent(seq))
        return;
    fid = get16(p);
    if (fid >= CREPE_ROM_U16(&RPC_TABLE_LEN)) {
        refuse(seq, CREPE_E_UNKNOWN_ID, 2, fid);
        return;
    }
    sig = CREPE_ROM_U8(&RPC_TABLE[fid].sig);
    if (sig >= CREPE_ROM_U8(&RPC_SIGS_LEN)) {
        refuse(seq, CREPE_E_SIG, 1, sig);
        return;
    }
    fn = CREPE_ROM_PTR(rpc_fn_t, &RPC_TABLE[fid].fn);
    stub = CREPE_ROM_PTR(rpc_sig_t, &RPC_SIGS[sig]);
    last_seq = seq;

    {   /* BUSY from a scratch buffer: crepe_buf still holds the arguments */
        uint8_t busy[5];
        crepe_frame_send(busy, 0, seq, CREPE_T_BUSY);
    }
#if CREPE_CALL_TASK
    if (crepe_call_async) {
        memcpy(call_buf, crepe_buf, (size_t)plen + 3);
        call_plen = plen;
        call_seq = seq;
        call_gen_at = call_gen;
#if CREPE_NET
        call_link = crepe_rx_link;
        call_slot = crepe_rx_slot;
        call_sess = CREPE_LINK_IS_NET(call_link) ? crepe_net_session(call_slot) : 0;
#endif
        call_fn = fn;
        call_stub = stub;
        CALL_STORE(CALL_QUEUED);
        crepe_port_call_kick();
        return;
    }
#endif
    plen = run_call(p, plen, fn, stub, &type);
    if (type == CREPE_T_ERR) {
        err(seq, p[0], 0, 0, 1);
        return;
    }
    reply(plen, seq, CREPE_T_RET, 1);
}

#if CREPE_STREAM_SLOTS
/* ---- the scheduler (docs/protocol.md 5.8-5.9) ----------------------------
 * A slot calls its function from crepe_poll() when the period has passed,
 * with the arguments STREAM gave, and sends the result in a DATA frame
 * (slot, sample, ts_us, dropped, then what a RET carries after exec_us).
 * The run is laid out in st_buf as a CALL's in crepe_buf: the arguments 3
 * bytes before the result, so a stub that reads them all before it writes
 * works the same; the DATA header is written over them after the call. */
static struct st_slot {
    uint32_t period, next, runs, count;
    uint16_t fid, sample;
    uint8_t on, alen, dropped;
    uint8_t args[CREPE_STREAM_ARGS];
} st[CREPE_STREAM_SLOTS];
/* a frame: header (3), payload (DATA), CRC (2) - sent as is without LOG */
static uint8_t st_buf[CREPE_FRAME_MAX + 4];
#define ST (st_buf + 3)
static uint8_t st_busy; /* a STREAM function that calls crepe_poll() */
static uint8_t st_gen;  /* counts HELLOs and stop-alls (a start's first run
                         * may call crepe_poll() and meet one) */

static void st_clear(void)
{
    uint8_t i;
    for (i = 0; i < CREPE_STREAM_SLOTS; i++)
        st[i].on = 0;
    st_gen++;
}

/* One run into st_buf: RPC_OK and the DATA payload length in *len. */
static uint8_t st_run(struct st_slot *s, uint32_t now, crepe_len_t *len)
{
    rpc_args_t a;
    rpc_ret_t r;
    uint8_t rc;
    rpc_fn_t fn = CREPE_ROM_PTR(rpc_fn_t, &RPC_TABLE[s->fid].fn);
    rpc_sig_t stub = CREPE_ROM_PTR(rpc_sig_t, &RPC_SIGS[CREPE_ROM_U8(&RPC_TABLE[s->fid].sig)]);
    memcpy(ST + 5, s->args, s->alen);
    a.p = ST + 5;
    a.n = s->alen;
    a.bad = 0;
    r.p = ST + 8;
    r.end = ST + (CREPE_FRAME_MAX - 1);
    r.bad = 0;
    /* a buffer the function writes is parked at st_buf's end (L1:
     * rpc_park_end) */
    st_busy = 1;
    rc = (uint8_t)stub(fn, &a, &r);
    st_busy = 0;
    if (rc == RPC_OK && r.bad)
        rc = CREPE_E_TOO_BIG;
    ST[0] = (uint8_t)(s - st);
    put16(ST + 1, s->sample);
    put32(ST + 3, now);
    ST[7] = s->dropped;
    *len = (crepe_len_t)(r.p - ST);
    return rc;
}

/* The DATA of a run; one the queue cannot take is counted in `dropped`. */
static void st_send(struct st_slot *s, crepe_len_t len)
{
#if CREPE_TXQ
    if (!crepe_txq_put(CREPE_T_DATA, ST, len)) {
        if (s->dropped < 255)
            s->dropped++;
    } else {
        s->dropped = 0;
    }
#else
    crepe_frame_send(st_buf, len, 0, CREPE_T_DATA);
    s->dropped = 0;
#endif
    s->sample++;
    s->runs++;
    if (s->count && s->runs >= s->count)
        s->on = 0; /* the last DATA was the count'th: no word after it */
}

void crepe_stream_poll(void)
{
    uint8_t i;
    if (st_busy)
        return;
    for (i = 0; i < CREPE_STREAM_SLOTS; i++) {
        struct st_slot *s = &st[i];
        uint32_t now;
        crepe_len_t len;
        if (!s->on)
            continue;
        now = crepe_micros();
        if ((int32_t)(now - s->next) < 0)
            continue;
        s->next += s->period;
        if ((int32_t)(now - s->next) >= 0)
            s->next = now + s->period; /* the loop was late: on from now, no burst */
        if (st_run(s, now, &len) != RPC_OK) {
            s->on = 0; /* the same arguments worked at the start: an arena
                        * object freed since, say - the stream ends */
            continue;
        }
        st_send(s, len);
    }
}

/* STREAM: op 1 = start (fid u16, period_us u32, count u16, the arguments as
 * in a CALL): the function runs once now; RET: slot u8, period u32, then
 * DATA sample 0.  op 0 = stop (slot u8, 0xFF all): RET. */
static void do_stream(uint8_t seq, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    struct st_slot *s = 0;
    uint8_t i, rc, gen;
    uint16_t fid;
    uint32_t period, now;
    crepe_len_t len;

    if (plen == 2 && p[0] == 0) {
        if (p[1] != 0xFF && p[1] >= CREPE_STREAM_SLOTS) {
            err(seq, CREPE_E_ARGS, 0, 0, 0);
            return;
        }
        if (p[1] == 0xFF)
            st_clear();
        else
            st[p[1]].on = 0;
        p[0] = 0;
        reply(1, seq, CREPE_T_RET, 0);
        return;
    }
    if (plen < 9 || p[0] != 1) {
        refuse(seq, CREPE_E_ARGS, 0, 0);
        return;
    }
    if (resent(seq))
        return;
#if CREPE_CALL_TASK
    if (call_running()) { /* its first run would hold every answer up */
        refuse(seq, CREPE_E_BUSY, 0, 0);
        return;
    }
#endif
    if (st_busy) {
        /* from a STREAM function's crepe_poll(): st_buf is in use */
        refuse(seq, CREPE_E_NO_SLOT, 0, 0);
        return;
    }
    fid = get16(p + 1);
    period = get16(p + 3) | ((uint32_t)get16(p + 5) << 16);
    if (fid >= CREPE_ROM_U16(&RPC_TABLE_LEN)) {
        refuse(seq, CREPE_E_UNKNOWN_ID, 2, fid);
        return;
    }
    if (CREPE_ROM_U8(&RPC_TABLE[fid].sig) >= CREPE_ROM_U8(&RPC_SIGS_LEN)) {
        refuse(seq, CREPE_E_SIG, 1, CREPE_ROM_U8(&RPC_TABLE[fid].sig));
        return;
    }
    /* the clock compares as int32: a longer period would read as passed */
    if (period == 0 || period > 0x7FFFFFFFu) {
        refuse(seq, CREPE_E_ARGS, 0, 0);
        return;
    }
    if (plen - 9 > CREPE_STREAM_ARGS) {
        refuse(seq, CREPE_E_TOO_BIG, 0, 0);
        return;
    }
    for (i = 0; i < CREPE_STREAM_SLOTS && !s; i++)
        if (!st[i].on)
            s = &st[i];
    if (!s) {
        refuse(seq, CREPE_E_NO_SLOT, 0, 0);
        return;
    }
    last_seq = seq;
    {   /* BUSY as for a CALL: the first run is now */
        uint8_t busy[5];
        crepe_frame_send(busy, 0, seq, CREPE_T_BUSY);
    }
    s->fid = fid;
    s->period = period;
    s->count = get16(p + 7);
    s->alen = (uint8_t)(plen - 9);
    memcpy(s->args, p + 9, s->alen);
    s->sample = 0;
    s->runs = 0;
    s->dropped = 0;
    now = crepe_micros();
    gen = st_gen;
    s->on = 2; /* taken during the first run (no other start gets it) */
    rc = st_run(s, now, &len);
    if (s->on != 2 || gen != st_gen) {
        /* a HELLO or a stop came while it ran: it does not start */
        s->on = 0;
        if (rc == RPC_OK)
            rc = CREPE_E_RESULT_LOST;
    }
    if (rc != RPC_OK) {
        s->on = 0;
        err(seq, rc, 0, 0, 1);
        return;
    }
    s->next = now + period;
    s->on = 1;
    p[0] = 0;
    p[1] = (uint8_t)(s - st);
    put32(p + 2, period);
    reply(6, seq, CREPE_T_RET, 1);
    st_send(s, len); /* sample 0, after the RET that names the slot */
}
#endif

#if CREPE_MEM
static uint32_t get32(const uint8_t *p) { return get16(p) | ((uint32_t)get16(p + 2) << 16); }

static uint8_t *mem_ptr(uint8_t seq, uint32_t addr, crepe_len_t n, crepe_len_t max)
{
    if (n == 0 || n > max) {
        err(seq, CREPE_E_ARGS, 0, 0, 0);
        return 0;
    }
    if (addr < CREPE_RAM_START || addr > CREPE_RAM_END || n > CREPE_RAM_END - addr) {
        err(seq, CREPE_E_RANGE, 0, 0, 0);
        return 0;
    }
#if CREPE_NET
    /* the key and the session keys, on every link (protocol.md 12.1) */
    if (crepe_net_secret_overlaps((uintptr_t)CREPE_ADDR_TO_PTR(addr), n)) {
        err(seq, CREPE_E_RANGE, 0, 0, 0);
        return 0;
    }
#endif
    return CREPE_ADDR_TO_PTR(addr);
}

/* copy with interrupts masked for <= 4 bytes (multi-byte atomicity on AVR) */
static void mem_copy(uint8_t *dst, const uint8_t *src, crepe_len_t n)
{
    if (n <= 4) {
        crepe_irq_t s;
        CREPE_IRQ_SAVE(s);
        while (n--) *dst++ = *src++;
        CREPE_IRQ_RESTORE(s);
    } else {
        memcpy(dst, src, n);
    }
}

static void do_mem(uint8_t seq, uint8_t type, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    uint8_t *m;
    crepe_len_t n;
    if (plen < 5) {
        err(seq, CREPE_E_ARGS, 0, 0, 0);
        return;
    }
    if (type == CREPE_T_MEM_READ) {
        if (plen != 5) {
            err(seq, CREPE_E_ARGS, 0, 0, 0);
            return;
        }
        n = p[4];
        if (!(m = mem_ptr(seq, get32(p), n, CREPE_FRAME_MAX - 2)))
            return;
        mem_copy(p + 1, m, n);
    } else {
        n = (crepe_len_t)(plen - 4);
        if (!(m = mem_ptr(seq, get32(p), n, CREPE_FRAME_MAX - 5)))
            return;
        mem_copy(m, p + 4, n);
        n = 0;
    }
    p[0] = 0;
    reply((crepe_len_t)(1 + n), seq, CREPE_T_RET, 0);
}
#endif

#if CREPE_REG
#if defined(CREPE_PORT_NRF52) && CREPE_NET && CREPE_NET_BLE
#include <nrf_nvic.h>
#include <nrf_sdm.h>
#include <nrf_soc.h>
/* the SoftDevice's peripherals (POWER/CLOCK, RADIO, TIMER0, RTC0, ...; a
 * peripheral's number is its interrupt's and its 4 KB page's) */
static uint8_t reg_softdevice(uint32_t addr, uint32_t n)
{
    uint32_t a = (addr - 0x40000000u) >> 12, b = (addr + n - 1u - 0x40000000u) >> 12;
    return (a < 32u && (__NRF_NVIC_SD_IRQS_0 >> a & 1u)) || (b < 32u && (__NRF_NVIC_SD_IRQS_0 >> b & 1u));
}
#endif
#if !CREPE_MEM
static uint32_t get32(const uint8_t *p) { return get16(p) | ((uint32_t)get16(p + 2) << 16); }
#endif
#ifndef CREPE_REG_PTR
#define CREPE_REG_PTR(a) ((uintptr_t)(a))
#endif

#define X(s, e) {(uint32_t)(s), (uint32_t)(e)},
static const uint32_t reg_ranges[][2] = {CREPE_REG_RANGES};
#undef X
#define REG_NRANGES ((uint8_t)(sizeof reg_ranges / sizeof reg_ranges[0]))

/* A bus error during the accesses becomes E_BUS where the core can ignore
 * it: ARMv7-M / ARMv8-M Mainline with FAULTMASK set and CCR.BFHFNMIGN
 * (precise data bus faults at priority -1 are ignored, the BFSR keeps the
 * cause).  A store's error is imprecise when it went through the write
 * buffer, and that one is not ignored but pended (review #32 M1):
 *   - Cortex-M3/M4 (CPUID): ACTLR.DISDEFWBUF for the accesses makes stores
 *     wait, so their errors are precise;
 *   - elsewhere BusFault is enabled for the accesses, so an imprecise error
 *     pends a BusFault (not a HardFault, which cannot be unpended), and the
 *     pending bit is cleared before FAULTMASK goes.
 * The DSB before the check waits for the stores.  FAULTMASK also holds off
 * interrupts for the few accesses.  Not in TrustZone's non-secure state,
 * where FAULTMASK_NS does not reach priority -1 (review #32 L1). */
#if !defined(CREPE_REG_BEGIN) && (defined(__ARM_ARCH_7M__) || defined(__ARM_ARCH_7EM__) || defined(__ARM_ARCH_8M_MAIN__)) && \
    !defined(CONFIG_TRUSTED_EXECUTION_NONSECURE)
#define CREPE_SCB_CPUID (*(volatile uint32_t *)0xE000ED00u)
#define CREPE_SCB_SHCSR (*(volatile uint32_t *)0xE000ED24u)
#define CREPE_SCB_CFSR (*(volatile uint32_t *)0xE000ED28u)
#define CREPE_SCB_CCR (*(volatile uint32_t *)0xE000ED14u)
#define CREPE_SCB_ACTLR (*(volatile uint32_t *)0xE000E008u)
#define CREPE_BFSR_ERRS 0x0000BF00u /* the BFSR byte of the CFSR */
#define CREPE_SHCSR_BUSFAULTENA (1u << 17)
#define CREPE_SHCSR_BUSFAULTPENDED (1u << 14)
static uint32_t reg_faultmask, reg_ccr, reg_shcsr, reg_actlr;
static uint8_t reg_m3m4;
static void reg_begin(void)
{
    uint32_t part = (CREPE_SCB_CPUID >> 4) & 0xFFFu;
    __asm__ volatile("mrs %0, faultmask" : "=r"(reg_faultmask));
    __asm__ volatile("cpsid f" ::: "memory");
    reg_m3m4 = (uint8_t)(part == 0xC23u || part == 0xC24u);
    if (reg_m3m4) {
        reg_actlr = CREPE_SCB_ACTLR;
        CREPE_SCB_ACTLR = reg_actlr | (1u << 1); /* DISDEFWBUF */
    }
    reg_shcsr = CREPE_SCB_SHCSR;
    CREPE_SCB_SHCSR = reg_shcsr | CREPE_SHCSR_BUSFAULTENA;
    reg_ccr = CREPE_SCB_CCR;
    CREPE_SCB_CFSR = CREPE_BFSR_ERRS;
    CREPE_SCB_CCR = reg_ccr | (1u << 8); /* BFHFNMIGN */
    __asm__ volatile("dsb\n isb" ::: "memory");
}
static uint8_t reg_failed(void)
{
    uint32_t cfsr;
    __asm__ volatile("dsb\n isb" ::: "memory");
    cfsr = CREPE_SCB_CFSR;
    CREPE_SCB_CFSR = cfsr & CREPE_BFSR_ERRS;
    /* an imprecise error pended a BusFault: not taken once FAULTMASK goes */
    CREPE_SCB_SHCSR = (CREPE_SCB_SHCSR & ~(CREPE_SHCSR_BUSFAULTPENDED | CREPE_SHCSR_BUSFAULTENA)) |
                      (reg_shcsr & CREPE_SHCSR_BUSFAULTENA);
    CREPE_SCB_CCR = reg_ccr;
    if (reg_m3m4)
        CREPE_SCB_ACTLR = reg_actlr;
    __asm__ volatile("dsb\n isb" ::: "memory");
    if (!reg_faultmask)
        __asm__ volatile("cpsie f" ::: "memory");
    return (cfsr & 0x0600u) != 0; /* PRECISERR, IMPRECISERR */
}
#define CREPE_REG_BEGIN() reg_begin()
#define CREPE_REG_FAILED() reg_failed()
#endif
#ifndef CREPE_REG_BEGIN
#define CREPE_REG_BEGIN() ((void)0)
#define CREPE_REG_FAILED() 0
#endif

static void do_reg_ranges(uint8_t seq)
{
    uint8_t *p = crepe_buf + 3;
    uint8_t i, n = REG_NRANGES;
    if (n > (CREPE_FRAME_MAX - 3) / 8)
        n = (uint8_t)((CREPE_FRAME_MAX - 3) / 8); /* what fits; the rest is not offered */
    p[0] = 0;
    p[1] = n;
    for (i = 0; i < n; i++) {
        put32(p + 2 + 8 * i, reg_ranges[i][0]);
        put32(p + 6 + 8 * i, reg_ranges[i][1]);
    }
    reply((crepe_len_t)(2 + 8 * n), seq, CREPE_T_RET, 0);
}

/* the whole span [addr, addr + n) inside one range */
static uint8_t reg_allowed(uint32_t addr, uint8_t w, uint32_t n)
{
    uint8_t i;
    (void)w;
    for (i = 0; i < REG_NRANGES; i++)
        if (addr >= reg_ranges[i][0] && addr < reg_ranges[i][1] && n <= reg_ranges[i][1] - addr)
            return 1;
    return 0;
}

static uint32_t reg_get(uintptr_t a, uint8_t w)
{
    if (w == 1)
        return *(volatile uint8_t *)a;
    if (w == 2)
        return *(volatile uint16_t *)a;
    return *(volatile uint32_t *)a;
}

static void reg_set(uintptr_t a, uint8_t w, uint32_t v)
{
    if (w == 1)
        *(volatile uint8_t *)a = (uint8_t)v;
    else if (w == 2)
        *(volatile uint16_t *)a = (uint16_t)v;
    else
        *(volatile uint32_t *)a = v;
}

/* REG_READ: addr u32, width u8, count u8.  REG_WRITE: addr u32, width u8,
 * values (a multiple of width).  Each value one access of that width, in
 * rising address order. */
#if CREPE_FRAME_MAX > 255
#error "do_reg counts values in 8 bits"
#endif
static void do_reg(uint8_t seq, uint8_t type, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    uint32_t addr, v;
    uint8_t w, k, cnt, failed;
    crepe_len_t n;
    if (resent(seq))
        return;
    if (plen < 6) {
        refuse(seq, CREPE_E_ARGS, 0, 0);
        return;
    }
    addr = get32(p);
    w = p[4];
    if (w != 1 && w != 2 && w != 4) {
        refuse(seq, CREPE_E_ARGS, 0, 0);
        return;
    }
    if (type == CREPE_T_REG_READ) {
        cnt = p[5];
        n = (crepe_len_t)(cnt * w);
        if (plen != 6 || cnt == 0 || cnt * w > CREPE_FRAME_MAX - 2) {
            refuse(seq, CREPE_E_ARGS, 0, 0);
            return;
        }
    } else {
        n = (crepe_len_t)(plen - 5);
        /* FRAME_MAX <= 255 keeps the count within 8 bits (review #32 L2) */
        if (n % w) {
            refuse(seq, CREPE_E_ARGS, 0, 0);
            return;
        }
        cnt = (uint8_t)(n / w);
    }
    if (addr & (uint32_t)(w - 1u)) { /* misaligned: E_ARGS (review #32 L4) */
        refuse(seq, CREPE_E_ARGS, 0, 0);
        return;
    }
    if (!reg_allowed(addr, w, n)) {
        refuse(seq, CREPE_E_RANGE, 0, 0);
        return;
    }
#if defined(CREPE_PORT_NRF52) && CREPE_NET && CREPE_NET_BLE
    /* once Bluetooth is on, a write to a register of the SoftDevice's stops
     * the board: refused.  It has a call for GPREGRET (`crepe bootsel
     * --enter`) */
    if (type == CREPE_T_REG_WRITE && reg_softdevice(addr, n)) {
        uint8_t on = 0;
        (void)sd_softdevice_is_enabled(&on);
        if (on && !(addr == 0x4000051Cu && cnt == 1)) {
            refuse(seq, CREPE_E_RANGE, 0, 0);
            return;
        }
        if (on) {
            last_seq = seq;
            if (sd_power_gpregret_clr(0, 0xFFu) != NRF_SUCCESS || sd_power_gpregret_set(0, p[5]) != NRF_SUCCESS) {
                err(seq, CREPE_E_BUS, 0, 0, 1);
                return;
            }
            p[0] = 0;
            reply(1, seq, CREPE_T_RET, 1);
            return;
        }
    }
#endif
    CREPE_REG_BEGIN();
    if (type == CREPE_T_REG_READ) {
        /* the request's fields are in locals: the values go over them */
        for (k = 0; k < cnt; k++) {
            uint8_t *b = p + 1 + (uint16_t)k * w;
            v = reg_get(CREPE_REG_PTR(addr + (uint32_t)k * w), w);
            b[0] = (uint8_t)v;
            if (w > 1)
                b[1] = (uint8_t)(v >> 8);
            if (w > 2) {
                b[2] = (uint8_t)(v >> 16);
                b[3] = (uint8_t)(v >> 24);
            }
        }
        failed = CREPE_REG_FAILED();
    } else {
        for (k = 0; k < cnt; k++) {
            const uint8_t *b = p + 5 + (uint16_t)k * w;
            v = b[0];
            if (w > 1)
                v |= (uint32_t)b[1] << 8;
            if (w > 2)
                v |= (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
            reg_set(CREPE_REG_PTR(addr + (uint32_t)k * w), w, v);
        }
        failed = CREPE_REG_FAILED();
        n = 0;
    }
    last_seq = seq; /* it ran (a write may have stored part): not again */
    if (failed) {
        err(seq, CREPE_E_BUS, 0, 0, 1);
        return;
    }
    p[0] = 0;
    reply((crepe_len_t)(1 + n), seq, CREPE_T_RET, 1);
}
#endif

#if CREPE_SAMPLE
/* ---- variable sampling (docs/protocol.md 5.17) ---------------------------
 * One slot.  crepe_poll() takes a sample when the period has passed: the
 * items are read with interrupts held off (one aligned access for a 1-, 2-
 * or 4-byte item), into a batch that goes to the send queue when it is full,
 * 100 ms old, or the gap to the next sample does not fit its u16.  A batch
 * the queue cannot take is dropped and counted; `first` numbers every sample
 * taken, so the PC sees the gap. */
#define SMP_REG 0x80u /* item: a register (REG ranges), else RAM (MEM range) */
#define SMP_PMAX (CREPE_FRAME_MAX - 1)
#define SMP_BATCH_US 100000u
static struct {
    uint32_t addr[CREPE_SAMPLE_ITEMS];
    uint8_t ks[CREPE_SAMPLE_ITEMS]; /* SMP_REG | size */
    uint8_t n, bytes, per_frame, on, has_reg;
    uint32_t period, next, count, taken, dropped;
    uint8_t batch[SMP_PMAX];
    crepe_len_t blen;
    uint8_t bn;
    uint32_t bt0, blast;
} smp;

static void smp_flush(void)
{
    if (smp.bn && !crepe_txq_put(CREPE_T_SAMPLES, smp.batch, smp.blen))
        smp.dropped += smp.bn;
    smp.bn = 0;
}

/* one item into b, little-endian */
static void smp_read(uint8_t *b, uint32_t addr, uint8_t ks)
{
    uint8_t w = (uint8_t)(ks & 0x0Fu);
    uint32_t v;
#if CREPE_REG
    if (ks & SMP_REG) {
        v = reg_get(CREPE_REG_PTR(addr), w);
        put32(b, v); /* only w bytes are kept: the batch moves on by w */
        return;
    }
#endif
#if CREPE_MEM
    {
        const uint8_t *m = CREPE_ADDR_TO_PTR(addr);
        if (w == 2 && !(addr & 1u)) {
            put16(b, *(volatile const uint16_t *)(const void *)m);
        } else if (w == 4 && !(addr & 3u)) {
            v = *(volatile const uint32_t *)(const void *)m;
            put32(b, v);
        } else {
            uint8_t i;
            for (i = 0; i < w; i++)
                b[i] = ((volatile const uint8_t *)m)[i];
        }
    }
#else
    (void)addr;
    (void)v;
#endif
}

static void smp_take(uint32_t now)
{
    uint8_t *b;
    uint8_t i, tail[4];
    crepe_irq_t s;
    if (smp.bn && now - smp.blast > 0xFFFFu)
        smp_flush(); /* the gap does not fit dt: a batch of its own */
    if (!smp.bn) {
        put32(smp.batch, smp.taken);
        put32(smp.batch + 4, now);
        smp.blen = 8;
        smp.bt0 = smp.blast = now;
    }
    b = smp.batch + smp.blen;
    put16(b, (uint16_t)(now - smp.blast));
    b += 2;
    CREPE_IRQ_SAVE(s);
#if CREPE_REG
    if (smp.has_reg)
        CREPE_REG_BEGIN();
#endif
    for (i = 0; i < smp.n; i++) {
        uint8_t w = (uint8_t)(smp.ks[i] & 0x0Fu);
        /* a register is put as 4 bytes: the last item's may pass the batch */
        if ((smp.ks[i] & SMP_REG) && w < 4 && b + 4 > smp.batch + SMP_PMAX) {
            smp_read(tail, smp.addr[i], smp.ks[i]);
            memcpy(b, tail, w);
        } else {
            smp_read(b, smp.addr[i], smp.ks[i]);
        }
        b += w;
    }
#if CREPE_REG
    if (smp.has_reg)
        (void)CREPE_REG_FAILED(); /* tried at the start; a later fault reads as is */
#endif
    CREPE_IRQ_RESTORE(s);
    smp.blen = (crepe_len_t)(smp.blen + 2 + smp.bytes);
    smp.bn++;
    smp.blast = now;
    smp.taken++;
    if (smp.count && smp.taken >= smp.count)
        smp.on = 0;
    if (!smp.on || smp.bn >= smp.per_frame || smp.blen + 2 + smp.bytes > SMP_PMAX || now - smp.bt0 >= SMP_BATCH_US)
        smp_flush();
}

void crepe_sample_poll(void)
{
    uint32_t now;
    if (!smp.on)
        return;
    now = crepe_micros();
    if ((int32_t)(now - smp.next) >= 0) {
        smp.next += smp.period;
        if ((int32_t)(now - smp.next) >= 0)
            smp.next = now + smp.period; /* the loop was late: on from now, no burst */
        smp_take(now);
    } else if (smp.bn && now - smp.bt0 >= SMP_BATCH_US) {
        smp_flush();
    }
}

static void smp_init(void) { memset(&smp, 0, sizeof smp); }

/* the sampling stops, without a word (a HELLO request) */
static void smp_off(void)
{
    smp.on = 0;
    smp.bn = 0;
}

/* SAMPLE_START: period_us u32, count u32 (0: until SAMPLE_STOP), per_frame
 * u8 (0: as many as fit), then items {addr u32, kind_size u8}.  RET: period. */
static void do_sample_start(uint8_t seq, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    uint8_t i, n, bytes = 0, has_reg = 0, fit;
    uint32_t period;
    if (plen < 14 || (plen - 9) % 5) {
        err(seq, CREPE_E_ARGS, 0, 0, 0);
        return;
    }
    n = (uint8_t)((plen - 9) / 5);
    period = get32(p);
    /* the clock compares as int32: a longer period would read as passed */
    if (n > CREPE_SAMPLE_ITEMS || period == 0 || period > 0x7FFFFFFFu) {
        err(seq, CREPE_E_ARGS, 0, 0, 0);
        return;
    }
    for (i = 0; i < n; i++) {
        const uint8_t *it = p + 9 + 5 * i;
        uint32_t a = get32(it);
        uint8_t ks = it[4], w = (uint8_t)(ks & 0x0Fu);
        if (ks & SMP_REG) {
#if CREPE_REG
            if ((ks & 0x70u) || (w != 1 && w != 2 && w != 4) || (a & (uint32_t)(w - 1u))) {
                err(seq, CREPE_E_ARGS, 0, 0, 0);
                return;
            }
            if (!reg_allowed(a, w, w)) {
                err(seq, CREPE_E_RANGE, 0, 0, 0);
                return;
            }
            has_reg = 1;
#else
            err(seq, CREPE_E_UNSUPPORTED, 1, CREPE_T_REG_READ, 0);
            return;
#endif
        } else {
#if CREPE_MEM
            if ((ks & 0x70u) || (w != 1 && w != 2 && w != 4 && w != 8)) {
                err(seq, CREPE_E_ARGS, 0, 0, 0);
                return;
            }
            if (a < CREPE_RAM_START || a > CREPE_RAM_END || w > CREPE_RAM_END - a
#if CREPE_NET
                || crepe_net_secret_overlaps((uintptr_t)CREPE_ADDR_TO_PTR(a), w)
#endif
            ) {
                err(seq, CREPE_E_RANGE, 0, 0, 0);
                return;
            }
#else
            err(seq, CREPE_E_UNSUPPORTED, 1, CREPE_T_MEM_READ, 0);
            return;
#endif
        }
        bytes = (uint8_t)(bytes + w);
    }
    /* one sample: CREPE_SAMPLE_MAX bytes (interrupts held off that long),
     * and a batch of one must fit a frame */
    if (bytes > CREPE_SAMPLE_MAX || 8 + 2 + bytes > SMP_PMAX) {
        err(seq, CREPE_E_TOO_BIG, 0, 0, 0);
        return;
    }
#if CREPE_REG
    if (has_reg) { /* each register once now: a bus error is said here */
        uint8_t failed;
        CREPE_REG_BEGIN();
        for (i = 0; i < n; i++) {
            const uint8_t *it = p + 9 + 5 * i;
            if (it[4] & SMP_REG)
                (void)reg_get(CREPE_REG_PTR(get32(it)), (uint8_t)(it[4] & 0x0Fu));
        }
        failed = CREPE_REG_FAILED();
        if (failed) {
            err(seq, CREPE_E_BUS, 0, 0, 0);
            return;
        }
    }
#endif
    smp_off();
    for (i = 0; i < n; i++) {
        smp.addr[i] = get32(p + 9 + 5 * i);
        smp.ks[i] = p[13 + 5 * i];
    }
    smp.n = n;
    smp.bytes = bytes;
    smp.has_reg = has_reg;
    smp.period = period;
    smp.count = get32(p + 4);
    fit = (uint8_t)((SMP_PMAX - 8) / (2 + bytes));
    smp.per_frame = (p[8] && p[8] < fit) ? p[8] : fit;
    smp.taken = smp.dropped = 0;
    smp.next = crepe_micros(); /* the first sample at the next poll */
    smp.on = 1;
    p[0] = 0;
    put32(p + 1, period);
    reply(5, seq, CREPE_T_RET, 0);
}

/* SAMPLE_STOP: what is batched goes first.  RET: taken u32, dropped u32 (kept
 * after a stop, so a resent STOP gets the same answer) */
static void do_sample_stop(uint8_t seq, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    if (plen != 0) {
        err(seq, CREPE_E_ARGS, 0, 0, 0);
        return;
    }
    smp.on = 0;
    smp_flush();
    p[0] = 0;
    put32(p + 1, smp.taken);
    put32(p + 5, smp.dropped);
    reply(9, seq, CREPE_T_RET, 0);
}
#endif

#if CREPE_SIM
/* SIM_SET (crepe-sim): kind u8 (0 digital, 1 analog), pin u8, value u16 */
static void do_sim_set(uint8_t seq, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    if (plen != 4 || p[0] > 1) {
        err(seq, CREPE_E_ARGS, 0, 0, 0);
        return;
    }
    if (p[1] >= (p[0] ? CREPE_SIM_ANALOG : CREPE_SIM_PINS)) {
        err(seq, CREPE_E_RANGE, 0, 0, 0);
        return;
    }
    crepe_sim_set(p[0], p[1], get16(p + 2));
    p[0] = 0;
    reply(1, seq, CREPE_T_RET, 0);
}
#endif

#if CREPE_TRACE_ENABLED
/* TRACE_CTL: on u8 (1: on, counts from 0; 0: off).  RET: taken u32, dropped
 * u32 since it was turned on */
static void do_trace_ctl(uint8_t seq, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    uint32_t taken, dropped;
    if (plen != 1 || p[0] > 1) {
        err(seq, CREPE_E_ARGS, 0, 0, 0);
        return;
    }
    crepe_trace_ctl(p[0], &taken, &dropped);
    p[0] = 0;
    put32(p + 1, taken);
    put32(p + 5, dropped);
    reply(9, seq, CREPE_T_RET, 0);
}
#endif

#if CREPE_STREAM_SLOTS || CREPE_CALL_TASK
/* The end of the frame buffer `p` lies in (crepe_codec.c rpc_buf_park):
 * worked out from the pointer, as a STREAM run and a CALL on the worker
 * may build their answers at the same time */
uint8_t *rpc_park_end(const uint8_t *p)
{
    uintptr_t a = (uintptr_t)p;
#if CREPE_STREAM_SLOTS
    if (a >= (uintptr_t)st_buf && a < (uintptr_t)(st_buf + sizeof st_buf))
        return st_buf + sizeof st_buf;
#endif
#if CREPE_CALL_TASK
    if (a >= (uintptr_t)call_buf && a < (uintptr_t)(call_buf + sizeof call_buf))
        return call_buf + sizeof call_buf;
#endif
    (void)a;
    return crepe_buf + sizeof crepe_buf;
}
#endif

#if CREPE_NET
/* One active link (protocol.md 12.5): HELLO makes the link it came on the
 * session's; on another link only a HELLO with take = 1 does, and anything
 * else is answered E_LINK (detail: the active link) with nothing changed. */
static int link_ok(uint8_t seq, uint8_t type, crepe_len_t plen)
{
    uint8_t rx = crepe_rx_link;
    int same = crepe_active_link == rx && (!CREPE_LINK_IS_NET(rx) || crepe_active_slot == crepe_rx_slot);
    if (same || crepe_active_link == CREPE_LINK_NONE || (type == CREPE_T_HELLO && plen >= 1 && crepe_buf[3] == 1)) {
        if (type == CREPE_T_HELLO) {
            if (rx == CREPE_LINK_SERIAL)
                crepe_serial_closed = 0; /* an older close is not this session's (review L1) */
            crepe_net_set_active(rx, CREPE_LINK_IS_NET(rx) ? crepe_rx_slot : -1);
        }
        return 1;
    }
    err(seq, CREPE_E_LINK, 1, crepe_active_link, 0);
    return 0;
}
#endif

void crepe_dispatch(void)
{
    uint8_t seq = crepe_buf[1];
    uint8_t type = crepe_buf[2];
    crepe_len_t plen = (crepe_len_t)(crepe_buf[0] - 1);

#if CREPE_NET
    /* SEQ 0 marks the board's unsolicited frames: an answer with it could
     * not be told from one, and go to the wrong link (the PC's SEQ runs
     * 1..255) */
    if (seq == 0)
        return;
    if (!link_ok(seq, type, plen))
        return; /* refused without touching anything, last_seq included */
#endif

    /* Only a CALL directly after the same CALL is a retransmission (stop and
     * wait: the PC resends before it sends anything else).  Forget the SEQ on
     * any other request, or the PC's SEQ counter, shared by all requests,
     * could come round to it again after 254 PINGs and the new CALL would be
     * taken for the old one. */
    if (!is_dedup_type(type))
        last_seq = 0;

    switch (type) {
    case CREPE_T_HELLO:
#if CREPE_SAMPLE
        smp_off(); /* a new session starts clean */
#endif
#if CREPE_TRACE_ENABLED
        crepe_trace_ctl(0, 0, 0);
#endif
#if CREPE_ARENA_SIZE
        arena_clear(); /* the last session's objects */
#endif
#if CREPE_STREAM_SLOTS
        st_clear();
#endif
#if CREPE_SIM
        crepe_sim_set(0xFF, 0, 0); /* the inputs the last session set */
#endif
#if CREPE_CALL_TASK
        call_gen++; /* a call still running answers no one: dropped */
#endif
        send_hello(seq);
        break;
    case CREPE_T_PING:
        reply(plen, seq, CREPE_T_PONG, 0);
        break;
#if CREPE_NET
    case CREPE_T_RESET:
#if CREPE_CALL_TASK && defined(CREPE_PORT_HOST)
        /* the simulator's restart cannot stop a function that runs on its
         * worker: E_BUSY, and the shell asks for the program's restart */
        if (call_running()) {
            refuse(seq, CREPE_E_BUSY, 0, 0);
            break;
        }
#endif
        /* answered first, so the PC knows it was taken; reached only on the
         * session's link (serial or an authenticated network session) */
        crepe_buf[3] = 0;
        reply(1, seq, CREPE_T_RET, 0);
        crepe_port_restart();
        break;
    case CREPE_T_RELEASE:
        /* the PC ends the session (its shell quits): answered on the link,
         * then no link is active, so another needs no take; reached only on
         * the session's link (or with none active) */
        crepe_buf[3] = 0;
        reply(1, seq, CREPE_T_RET, 0);
        crepe_net_set_active(CREPE_LINK_NONE, -1);
        break;
#endif
    case CREPE_T_CALL:
        do_call(seq, plen);
        break;
#if CREPE_STREAM_SLOTS
    case CREPE_T_STREAM:
        do_stream(seq, plen);
        break;
#endif
#if CREPE_ARENA_SIZE
    case CREPE_T_ALLOC:
        do_alloc(seq, plen);
        break;
    case CREPE_T_FREE:
        do_free(seq, plen);
        break;
#endif
#if CREPE_MEM
    case CREPE_T_MEM_READ:
    case CREPE_T_MEM_WRITE:
        do_mem(seq, type, plen);
        break;
#endif
#if CREPE_REG
    case CREPE_T_REG_RANGES:
        do_reg_ranges(seq);
        break;
    case CREPE_T_REG_READ:
    case CREPE_T_REG_WRITE:
        do_reg(seq, type, plen);
        break;
#endif
#if CREPE_SAMPLE
    case CREPE_T_SAMPLE_START:
        do_sample_start(seq, plen);
        break;
    case CREPE_T_SAMPLE_STOP:
        do_sample_stop(seq, plen);
        break;
#endif
#if CREPE_TRACE_ENABLED
    case CREPE_T_TRACE_CTL:
        do_trace_ctl(seq, plen);
        break;
#endif
#if CREPE_SIM
    case CREPE_T_SIM_SET:
        do_sim_set(seq, plen);
        break;
#endif
    default:
        err(seq, CREPE_E_UNSUPPORTED, 1, type, 0);
        break;
    }
}

#if CREPE_LOG
#include <stdio.h>

void crepe_vlogf(const char *fmt, va_list ap)
{
    char line[CREPE_LOG_LINE];
    int n = vsnprintf(line, sizeof line, fmt, ap);
    if (n < 0)
        return;
    if (n >= (int)sizeof line)
        n = (int)sizeof line - 1;
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
        n--;
    if (n > 0)
        crepe_log(line, (uint16_t)n);
}

void crepe_logf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    crepe_vlogf(fmt, ap);
    va_end(ap);
}

void crepe_log(const char *text, uint16_t len)
{
    if (len > CREPE_FRAME_MAX - 1)
        len = CREPE_FRAME_MAX - 1;
    /* not through crepe_buf: it may hold a request still arriving, or the
     * arguments of the running call (docs/protocol.md 2) */
#if CREPE_TXQ
    crepe_txq_log((const uint8_t *)text, (crepe_len_t)len);
#else
    crepe_frame_send_from((const uint8_t *)text, (crepe_len_t)len, 0, CREPE_T_LOG);
#endif
}
#endif

#endif /* CREPE_ENABLED */
