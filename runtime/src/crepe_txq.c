/* crepe_txq.c - the send queue (docs/protocol.md 5.7, 5.16).
 *
 * One sender at a time owns the transmitter.  A frame that cannot be sent at
 * once - crepe_log() from an interrupt, or from a task while another sends -
 * is put in a ring buffer instead, and the next owner sends it: crepe_poll(),
 * an answer, or the next crepe_log() from a task.  Only whole frames go out,
 * in the order they were queued, and the queue is emptied before an answer,
 * so a LOG stays before the RET of the call that printed it.
 *
 * Records are [type][len][payload] and never wrap: one that does not fit
 * before the end of the buffer starts again at 0, after a 0 byte (no record
 * type is 0).  Space is taken and filled under the queue lock, so a record is
 * complete once it can be seen; the owner sends it from the buffer and frees
 * it after.  A full queue drops the frame and counts it: the count goes out
 * as a LOST frame (5.16) once the frames queued before the drops are sent.
 */
#include "crepe.h"

#if CREPE_ENABLED && CREPE_TXQ

#include <string.h>

/* ---- queue lock: excludes interrupts and the other core ----------------- */
#if CREPE_TXQ_SPIN
/* RP2040 (Arduino-Pico): PRIMASK masks this core only; core 1 (setup1/loop1)
 * may log at the same moment (review #37 point 1) - a hardware spinlock */
#include <hardware/sync.h>
#include <pico/platform.h>
static spin_lock_t *volatile spin;
typedef uint32_t txq_irq_t;
#define VIA_SPIN 0x80000000u /* the unlock takes the path the lock took (review #38 L4) */
static txq_irq_t txq_lock(void)
{
    crepe_irq_t s;
    spin_lock_t *l = spin;
    if (l)
        return spin_lock_blocking(l) | VIA_SPIN;
    CREPE_IRQ_SAVE(s); /* before crepe_init: core 0 only (core1_refused) */
    return s;
}
static void txq_unlock(txq_irq_t s)
{
    if (s & VIA_SPIN)
        spin_unlock(spin, s & ~VIA_SPIN);
    else
        CREPE_IRQ_RESTORE(s);
}
/* without the spinlock (before crepe_init, or none was free) PRIMASK does
 * not keep core 1 out: its output is dropped, not mixed */
static uint8_t core1_refused(void)
{
    return !spin && get_core_num() != 0;
}
#define LOCK(s) ((s) = txq_lock())
#define UNLOCK(s) txq_unlock(s)
#else
#define core1_refused() 0
typedef crepe_irq_t txq_irq_t;
#define LOCK(s) CREPE_TXQ_LOCK(s)
#define UNLOCK(s) CREPE_TXQ_UNLOCK(s)
#endif

/* ---- in an interrupt: queue, never send (a port's mutex or a blocking
 * write must not run there) ------------------------------------------------ */
#if defined(CREPE_IN_ISR)
/* the port's own (crepe_config.h) */
#elif defined(CREPE_PORT_HOST)
extern uint8_t crepe_host_in_isr;
#define CREPE_IN_ISR() (crepe_host_in_isr != 0)
#elif defined(CREPE_PORT_ZEPHYR)
#include <zephyr/kernel.h>
#define CREPE_IN_ISR() k_is_in_isr()
#elif defined(CREPE_PORT_ESP32)
#include "freertos/FreeRTOS.h"
#define CREPE_IN_ISR() xPortInIsrContext()
#elif defined(CREPE_CORTEX_M)
static inline uint32_t txq_ipsr(void)
{
    uint32_t r;
    __asm__ __volatile__("mrs %0, ipsr" : "=r"(r));
    return r;
}
#define CREPE_IN_ISR() (txq_ipsr() != 0)
#else
#define CREPE_IN_ISR() 0
#endif

/* May the calling task send a frame itself (else it is queued for
 * crepe_poll)?  On lwIP a frame to the network link is a send() on a socket:
 * from lwIP's own thread that waits for that thread, for ever, with
 * TX_LOCK held (an ESP_LOG line of the netif glue, redirected: review M1),
 * and from the Wi-Fi task it holds that task while the peer does not read.
 * So while the session is on the network only the task that polls and the
 * call worker send; the others' frames wait in the queue. */
#if CREPE_NET && defined(ESP_PLATFORM) && !defined(__ZEPHYR__) && !defined(CREPE_PORT_HOST)
uint8_t crepe_net_lwip_may_send(void);
#define TX_DIRECT() crepe_net_lwip_may_send()
#elif CREPE_NET && defined(CREPE_PORT_ZEPHYR)
/* the same on Zephyr's Bluetooth: a notification waits for a buffer that
 * Bluetooth's threads free (ports/zephyr/crepe_ble_zephyr.c) */
uint8_t crepe_net_zephyr_may_send(void);
#define TX_DIRECT() crepe_net_zephyr_may_send()
#elif CREPE_NET && defined(CREPE_PORT_NRF52)
/* and on Bluefruit (ports/arduino/crepe_ble_bluefruit.cpp) */
uint8_t crepe_net_nrf52_may_send(void);
#define TX_DIRECT() crepe_net_nrf52_may_send()
#else
#define TX_DIRECT() 1
#endif

/* ---- waiting for the transmitter (an answer, while a task's crepe_log
 * sends): let that task run - it may have a lower priority on one core ---- */
#if defined(CREPE_TX_WAIT)
/* the port's own */
#elif defined(CREPE_PORT_ZEPHYR)
#define CREPE_TX_WAIT() k_msleep(1)
#elif defined(CREPE_PORT_ESP32)
#include "freertos/task.h"
#define CREPE_TX_WAIT() vTaskDelay(1)
#elif defined(CREPE_PORT_NRF52)
#include <FreeRTOS.h>
#include <task.h>
#define CREPE_TX_WAIT() vTaskDelay(1)
#else
#define CREPE_TX_WAIT() ((void)0) /* the owner is on the other core */
#endif

#if defined(CREPE_PORT_ESP32) && defined(IRAM_ATTR)
/* an ISR that runs while the flash cache is off (ESP_INTR_FLAG_IRAM) must
 * call crepe_txq_log() itself: crepe_log() is in flash (review #38 L3) */
#define TXQ_IRAM IRAM_ATTR
#else
#define TXQ_IRAM
#endif

#define QSIZE ((uint16_t)CREPE_TXQ_SIZE)

static uint8_t q[CREPE_TXQ_SIZE];
static volatile uint16_t qh;     /* where the next record goes */
static volatile uint16_t qt;     /* the oldest record */
static volatile uint16_t qn;     /* records in the queue */
static volatile uint16_t lost;   /* frames dropped since the last LOST (stops at 65535) */
static volatile uint8_t owned;   /* a sender owns the transmitter */
#if CREPE_TRACE_ENABLED
static volatile uint8_t trace_on;
static volatile uint32_t trace_n;       /* traces taken since turned on */
static volatile uint32_t trace_dropped; /* of those, not queued */
#endif

void crepe_txq_init(void)
{
    txq_irq_t s;
#if CREPE_TXQ_SPIN
    if (!spin) {
        int n = spin_lock_claim_unused(false);
        if (n >= 0)
            spin = spin_lock_instance((uint)n);
    }
#endif
    /* what was queued before (a crepe_init again) is not sent */
    LOCK(s);
#if CREPE_TRACE_ENABLED
    trace_on = 0; /* until the PC turns them on */
#endif
    qh = qt = qn = 0;
    lost = 0;
    owned = 0;
    UNLOCK(s);
}

/* A record into the queue; the caller holds the lock.  0: no room. */
static uint8_t TXQ_IRAM put_locked(uint8_t type, const uint8_t *p, crepe_len_t n)
{
    uint16_t need = (uint16_t)(n + 2), at = 0;
    /* empty: from the start, so any record that fits the buffer fits (no
     * record is out while qn is 0: the drain lowers it after the send) */
    if (qn == 0)
        qh = qt = 0;
    if (qh >= qt && !(qh == qt && qn)) {  /* free: [qh, end) and [0, qt) */
        if (QSIZE - qh >= need) {
            at = qh;
        } else if (qt >= need) {
            if (qh < QSIZE)
                q[qh] = 0;                    /* the rest of the buffer is skipped */
            at = 0;
        } else {
            return 0;
        }
    } else if (qt - qh >= need) {         /* free: [qh, qt) */
        at = qh;
    } else {
        return 0;
    }
    q[at] = type;
    q[at + 1] = (uint8_t)n;
    memcpy(q + at + 2, p, n);
    qh = (uint16_t)(at + need);
    qn++;
    return 1;
}

uint8_t TXQ_IRAM crepe_txq_put(uint8_t type, const uint8_t *p, crepe_len_t n)
{
    uint8_t ok;
    txq_irq_t s;
    if (core1_refused())
        return 0;
    LOCK(s);
    ok = put_locked(type, p, n);
    if (!ok && type == CREPE_T_LOG && lost != 0xFFFF)
        lost++; /* LOST is about log output; the sampler counts its own (review #39 L2) */
    UNLOCK(s);
    return ok;
}

/* Send what is queued now; the caller owns the transmitter.  Only that:
 * an interrupt that queues as fast as the wire empties would otherwise keep
 * the sender here for ever (review #38 M1) - what it adds waits for the next
 * sender, and the queue drops and counts the excess. */
static void drain(void)
{
    uint16_t left;
    txq_irq_t s0;
    LOCK(s0);
    left = qn;
    UNLOCK(s0);
    for (;;) {
        uint8_t type;
        uint8_t *rec;
        uint16_t dropped;
        txq_irq_t s;
        LOCK(s);
        dropped = 0;
        rec = 0;
        if (left && qn) {
            if (qt >= QSIZE || q[qt] == 0)
                qt = 0;
            rec = q + qt;
        } else {
            /* the drops came after what was queued: said after it, once */
            dropped = lost;
            lost = 0;
        }
        UNLOCK(s);
        if (!rec) {
            if (dropped) {
                uint8_t c[2];
                c[0] = (uint8_t)dropped;
                c[1] = (uint8_t)(dropped >> 8);
                crepe_frame_out(c, 2, 0, CREPE_T_LOST);
            }
            return;
        }
        left--;
        type = rec[0];
        /* the record stays taken while it is sent: writers keep off it */
        crepe_frame_out(rec + 2, rec[1], 0, type);
        LOCK(s);
        qt = (uint16_t)(qt + rec[1] + 2);
        qn--;
        UNLOCK(s);
    }
}

static uint8_t try_own(void)
{
    uint8_t ok;
    txq_irq_t s;
    LOCK(s);
    ok = !owned;
    if (ok)
        owned = 1;
    UNLOCK(s);
    return ok;
}

uint8_t crepe_tx_begin(uint8_t wait)
{
    while (!try_own()) {
        if (!wait)
            return 0;
        CREPE_TX_WAIT();
    }
    drain();
    return 1;
}

void crepe_tx_end(void)
{
    drain();
    owned = 0;
}

void crepe_txq_poll(void)
{
    if (CREPE_IN_ISR())
        return;
    if (crepe_tx_begin(0))
        crepe_tx_end();
}


/* A frame from a task goes out now, after what an interrupt queued (begin) -
 * also while a call runs (BUSY), when crepe_poll() does not (review #37 point
 * 2); from an interrupt, or while another task sends, it is queued and goes
 * later, in order.  0: dropped (the queue was full). */
static uint8_t TXQ_IRAM txq_send(uint8_t type, const uint8_t *p, crepe_len_t n)
{
    if (CREPE_IN_ISR() || !TX_DIRECT() || !crepe_tx_begin(0))
        return crepe_txq_put(type, p, n);
    crepe_frame_out(p, n, 0, type);
    crepe_tx_end();
    return 1;
}

void TXQ_IRAM crepe_txq_log(const uint8_t *text, crepe_len_t len)
{
    if (core1_refused())
        return;
    (void)txq_send(CREPE_T_LOG, text, len);
}

#if CREPE_TRACE_ENABLED

void crepe_trace_ctl(uint8_t on, uint32_t *taken, uint32_t *dropped)
{
    txq_irq_t s;
    LOCK(s);
    if (on) {
        trace_n = 0;
        trace_dropped = 0;
    }
    trace_on = on;
    if (taken)
        *taken = trace_n;
    if (dropped)
        *dropped = trace_dropped;
    UNLOCK(s);
}

/* TRACE: n u16 (the trace's number: a gap is a dropped one), ts_us u32,
 * kind u8, the value (4 or 8 bytes, little-endian), name_len u8, the name */
static void trace_put(const char *name, uint8_t kind, const void *v, uint8_t size)
{
    uint8_t rec[16 + CREPE_TRACE_NAME];
    uint8_t len = 0, i, ok;
    uint32_t n, ts;
    txq_irq_t s;
    if (!trace_on || !name || core1_refused())
        return;
    while (len < CREPE_TRACE_NAME && name[len])
        len++;
    rec[6] = kind;
    memcpy(rec + 7, v, size); /* every target is little-endian */
    rec[7 + size] = len;
    memcpy(rec + 8 + size, name, len);
    /* the number, the time and the place in the queue under one lock: the
     * frames go out in the order of their numbers and times, whoever traces
     * (review #42 M1) */
    LOCK(s);
    n = trace_n++;
    ts = crepe_micros();
    rec[0] = (uint8_t)n;
    rec[1] = (uint8_t)(n >> 8);
    for (i = 0; i < 4; i++)
        rec[2 + i] = (uint8_t)(ts >> (8 * i));
    ok = put_locked(CREPE_T_TRACE, rec, (crepe_len_t)(8 + size + len));
    if (!ok)
        trace_dropped++;
    UNLOCK(s);
    /* a task sends it now (with what was queued before it), also while a call
     * runs; an interrupt, or a task while another sends, leaves it queued */
    if (ok && !CREPE_IN_ISR() && TX_DIRECT() && crepe_tx_begin(0))
        crepe_tx_end();
}

/* Not for interrupts that run with the flash cache off (ESP32
 * ESP_INTR_FLAG_IRAM): the name, crepe_micros() and these are in flash. */
void crepe_trace_i32(const char *name, int32_t v) { trace_put(name, 0, &v, 4); }
void crepe_trace_u32(const char *name, uint32_t v) { trace_put(name, 1, &v, 4); }
void crepe_trace_f32(const char *name, float v) { trace_put(name, 2, &v, 4); }
void crepe_trace_i64(const char *name, int64_t v) { trace_put(name, 3, &v, 8); }
void crepe_trace_u64(const char *name, uint64_t v) { trace_put(name, 4, &v, 8); }
void crepe_trace_f64(const char *name, double v)
{
#if defined(__SIZEOF_DOUBLE__) && __SIZEOF_DOUBLE__ == 4
    trace_put(name, 2, &v, 4); /* AVR: double is a float */
#else
    trace_put(name, 5, &v, 8);
#endif
}
#endif

#endif /* CREPE_ENABLED && CREPE_TXQ */
