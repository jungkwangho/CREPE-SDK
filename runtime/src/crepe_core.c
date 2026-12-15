/* crepe_core.c - dispatcher: HELLO, PING, CALL (with SEQ de-duplication),
 * MEM_READ / MEM_WRITE, REG_RANGES / REG_READ / REG_WRITE.  docs/protocol.md 3-5.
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

/* Requests whose retransmission must not run twice (docs/protocol.md 3):
 * CALL, and the register accesses (a register read may clear what it
 * reads, a write may push into a FIFO).  ALLOC / FREE / STREAM join them
 * when they are implemented (stage 4) - add them here, not just in their
 * handlers. */
static uint8_t is_dedup_type(uint8_t type)
{
    return type == CREPE_T_CALL || type == CREPE_T_REG_READ || type == CREPE_T_REG_WRITE;
}

#if CREPE_RETAIN
static uint8_t retain_buf[CREPE_FRAME_MAX + 4];
static crepe_len_t retain_len;
#endif

#define FEATURES ((uint16_t)( \
    (CREPE_LOG ? CREPE_F_LOG : 0) | (CREPE_RETAIN ? CREPE_F_RETAIN : 0) | \
    (CREPE_MEM ? CREPE_F_MEM : 0) | (CREPE_I64 ? CREPE_F_I64 : 0) | \
    (CREPE_REG ? CREPE_F_REG : 0)))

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
#if CREPE_TXQ
    crepe_txq_init();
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

#if CREPE_REG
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
#if CREPE_REG
    case CREPE_T_REG_RANGES:
        do_reg_ranges(seq);
        break;
    case CREPE_T_REG_READ:
    case CREPE_T_REG_WRITE:
        do_reg(seq, type, plen);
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
#if CREPE_TXQ
    crepe_txq_log((const uint8_t *)text, (crepe_len_t)len);
#else
    crepe_frame_send_from((const uint8_t *)text, (crepe_len_t)len, 0, CREPE_T_LOG);
#endif
}
#endif

#endif /* CREPE_ENABLED */
