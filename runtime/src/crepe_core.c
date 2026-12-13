/* crepe_core.c - dispatcher: HELLO, PING, CALL (with SEQ de-duplication),
 * MEM_READ / MEM_WRITE.  docs/protocol.md 3-5.
 */
#include <string.h>
#include "crepe.h"
#include "crepe_rpc.h"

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

/* Requests whose retransmission must not run twice (docs/protocol.md 3).
 * Phase 1 implements only CALL; ALLOC / FREE / STREAM join it when they are
 * implemented (stage 4) - add them here, not just in their handlers. */
static uint8_t is_dedup_type(uint8_t type)
{
    return type == CREPE_T_CALL;
}

#if CREPE_RETAIN
static uint8_t retain_buf[CREPE_FRAME_MAX + 4];
static crepe_len_t retain_len;
#endif

#define FEATURES ((uint16_t)( \
    (CREPE_LOG ? CREPE_F_LOG : 0) | (CREPE_RETAIN ? CREPE_F_RETAIN : 0) | \
    (CREPE_MEM ? CREPE_F_MEM : 0) | (CREPE_I64 ? CREPE_F_I64 : 0)))

#if CREPE_USB_RESET
uint8_t crepe_usb_reset_on;
#define FEATURES_NOW ((uint16_t)(FEATURES | (crepe_usb_reset_on ? CREPE_F_USB_RESET : 0)))
#else
#define FEATURES_NOW FEATURES
#endif

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }

/* send a response built in crepe_buf; remember it when it ends a CALL */
static void reply(crepe_len_t plen, uint8_t seq, uint8_t type, uint8_t final_call)
{
    crepe_frame_send(crepe_buf, plen, seq, type);
#if CREPE_RETAIN
    if (final_call) {
        retain_len = (crepe_len_t)(plen + 5);
        memcpy(retain_buf, crepe_buf, retain_len);
    }
#else
    (void)final_call;
#endif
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

void crepe_init(void)
{
    last_seq = 0;
#ifdef CREPE_INIT_HOOK
    CREPE_INIT_HOOK(); /* ESP32: the core dump's report, before the HELLO */
#endif
    send_hello(0);
}

static void do_call(uint8_t seq, crepe_len_t plen)
{
    uint8_t *p = crepe_buf + 3;
    uint16_t fid;
    uint8_t sig, rc;
    rpc_fn_t fn;
    rpc_sig_t stub;
    rpc_args_t a;
    rpc_ret_t r;
    uint32_t t0;

    if (plen < 2) {
        err(seq, CREPE_E_ARGS, 0, 0, 0);
        return;
    }
    if (seq == last_seq) {           /* retransmission: never run twice */
#if CREPE_RETAIN
        crepe_frame_tx_raw(retain_buf, retain_len);
#else
        err(seq, CREPE_E_RESULT_LOST, 0, 0, 0);
#endif
        return;
    }
    fid = get16(p);
    if (fid >= CREPE_ROM_U16(&RPC_TABLE_LEN)) {
        err(seq, CREPE_E_UNKNOWN_ID, 2, fid, 0);
        return;
    }
    sig = CREPE_ROM_U8(&RPC_TABLE[fid].sig);
    if (sig >= CREPE_ROM_U8(&RPC_SIGS_LEN)) {
        err(seq, CREPE_E_SIG, 1, sig, 0);
        return;
    }
    fn = CREPE_ROM_PTR(rpc_fn_t, &RPC_TABLE[fid].fn);
    stub = CREPE_ROM_PTR(rpc_sig_t, &RPC_SIGS[sig]);
    last_seq = seq;

    {   /* BUSY from a scratch buffer: crepe_buf still holds the arguments */
        uint8_t busy[5];
        crepe_frame_send(busy, 0, seq, CREPE_T_BUSY);
    }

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
        err(seq, rc, 0, 0, 1);
        return;
    }
    p[0] = 0;
    put32(p + 1, t0);
    reply((crepe_len_t)(r.p - p), seq, CREPE_T_RET, 1);
}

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

void crepe_dispatch(void)
{
    uint8_t seq = crepe_buf[1];
    uint8_t type = crepe_buf[2];
    crepe_len_t plen = (crepe_len_t)(crepe_buf[0] - 1);

    /* Only a CALL directly after the same CALL is a retransmission (stop and
     * wait: the PC resends before it sends anything else).  Forget the SEQ on
     * any other request, or the PC's SEQ counter, shared by all requests,
     * could come round to it again after 254 PINGs and the new CALL would be
     * taken for the old one. */
    if (!is_dedup_type(type))
        last_seq = 0;

    switch (type) {
    case CREPE_T_HELLO:
        send_hello(seq);
        break;
    case CREPE_T_PING:
        reply(plen, seq, CREPE_T_PONG, 0);
        break;
    case CREPE_T_CALL:
        do_call(seq, plen);
        break;
#if CREPE_MEM
    case CREPE_T_MEM_READ:
    case CREPE_T_MEM_WRITE:
        do_mem(seq, type, plen);
        break;
#endif
    default:
        err(seq, CREPE_E_UNSUPPORTED, 1, type, 0);
        break;
    }
}

#if CREPE_LOG
void crepe_log(const char *text, uint16_t len)
{
    if (len > CREPE_FRAME_MAX - 1)
        len = CREPE_FRAME_MAX - 1;
    /* not through crepe_buf: it may hold a request still arriving, or the
     * arguments of the running call (docs/protocol.md 2) */
    crepe_frame_send_from((const uint8_t *)text, (crepe_len_t)len, 0, CREPE_T_LOG);
}
#endif

#endif /* CREPE_ENABLED */
