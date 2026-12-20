/* crepe_frame.c - COBS framing, bit-wise CRC-16/CCITT-FALSE, streaming decoder.
 *
 * Wire format (docs/protocol.md 2):
 *   0x00 | COBS(LEN SEQ TYPE PAYLOAD CRC_LO CRC_HI) | 0x00
 *
 * One buffer (crepe_buf) is shared by receive and transmit: a frame is decoded
 * into it, dispatched synchronously, and the response is built in place.
 */
#include "crepe.h"
#if CREPE_NET
#include "crepe_net.h"
#endif

#if CREPE_ENABLED

uint8_t crepe_buf[CREPE_FRAME_MAX + 4];

static crepe_len_t rx_pos;   /* decoded bytes so far */
static uint8_t rx_left;      /* bytes left in the current COBS block */
static uint8_t rx_code;      /* code byte of the current block (0xFF = no zero follows) */
static uint8_t rx_over;      /* segment longer than the buffer */

#ifdef CREPE_TX_LOCK
void CREPE_TX_LOCK(void);
void CREPE_TX_UNLOCK(void);
#define TX_LOCK() CREPE_TX_LOCK()
#define TX_UNLOCK() CREPE_TX_UNLOCK()
#else
#define TX_LOCK() ((void)0)
#define TX_UNLOCK() ((void)0)
#endif

#if CREPE_NET
/* frames go to the link crepe_tx_link names: the serial port, or the
 * network session as one FRAME record (crepe_net_flush, under TX_LOCK) */
#define OUT_PUTC(b) (CREPE_LINK_IS_NET(crepe_tx_link) ? crepe_net_putc(b) : crepe_port_putc(b))
#define OUT_FLUSH() (CREPE_LINK_IS_NET(crepe_tx_link) ? crepe_net_flush() : crepe_port_flush())

/* Where a frame goes (protocol.md 12.5), chosen under TX_LOCK for each
 * frame: an answer to the link of the request it answers (crepe_rx_link,
 * which only the poll task sets and only the poll task answers on); anything
 * unsolicited - LOG, DATA, SAMPLES, LOST, the boot HELLO, from any task - to
 * the session's link, or to serial when there is none. */
static void pick(uint8_t reply)
{
    if (reply) {
        crepe_tx_link = crepe_rx_link;
        crepe_tx_slot = crepe_rx_slot;
    } else if (CREPE_LINK_IS_NET(crepe_active_link)) {
        crepe_tx_link = crepe_active_link;
        crepe_tx_slot = crepe_active_slot;
    } else {
        crepe_tx_link = CREPE_LINK_SERIAL;
        crepe_tx_slot = -1;
    }
}
#define PICK(reply) pick(reply)
#else
#define PICK(reply) ((void)0)
#define OUT_PUTC(b) crepe_port_putc(b)
#define OUT_FLUSH() crepe_port_flush()
#endif

static uint16_t crc_update(uint16_t crc, const uint8_t *p, crepe_len_t n)
{
    while (n--) {
        uint8_t i;
        crc ^= (uint16_t)*p++ << 8;
        for (i = 0; i < 8; i++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

uint16_t crepe_crc16(const uint8_t *p, crepe_len_t n)
{
    return crc_update(0xFFFF, p, n);
}

static void rx_reset(void)
{
    rx_pos = 0;
    rx_left = 0;
    rx_code = 0xFF;
    rx_over = 0;
}

static void rx_put(uint8_t b)
{
    if (rx_pos < (crepe_len_t)sizeof(crepe_buf))
        crepe_buf[rx_pos++] = b;
    else
        rx_over = 1;
}

static void tx_raw_to(const uint8_t *raw, crepe_len_t n, uint8_t reply);

/* a bad frame: the ERR (SEQ 0) answers the link it came on */
static void send_err0(uint8_t code)
{
    uint8_t raw[6];
    uint16_t crc;
    raw[0] = 2;
    raw[1] = 0;
    raw[2] = CREPE_T_ERR;
    raw[3] = code;
    crc = crepe_crc16(raw, 4);
    raw[4] = (uint8_t)crc;
    raw[5] = (uint8_t)(crc >> 8);
    tx_raw_to(raw, 6, 1);
}

uint8_t crepe_frame_feed(uint8_t b)
{
    if (b != 0) {
        if (rx_left == 0) {          /* code byte starts a new block */
            if (rx_code != 0xFF)
                rx_put(0);
            rx_code = b;
            rx_left = (uint8_t)(b - 1);
        } else {
            rx_put(b);
            rx_left--;
        }
        return 0;
    }

    /* delimiter: judge the segment */
    {
        crepe_len_t n = rx_pos;
        uint8_t bad_cobs = (uint8_t)(rx_left != 0 || rx_over);
        uint8_t len;
        rx_reset();
        if (bad_cobs) {
            send_err0(CREPE_E_FRAME);
            return 0;
        }
        if (n < 5)                   /* empty segment or line noise */
            return 0;
        len = crepe_buf[0];
        /* a uint8_t LEN cannot exceed 255: the check only for smaller frames
         * (gcc -Wtype-limits: "comparison is always false") */
#if CREPE_FRAME_MAX < 255
        if (len > CREPE_FRAME_MAX) {
            send_err0(CREPE_E_FRAME);
            return 0;
        }
#endif
        if (len == 0 || n != (crepe_len_t)(len + 4)) {
            send_err0(CREPE_E_FRAME);
            return 0;
        }
        if (crepe_crc16(crepe_buf, (crepe_len_t)(len + 2)) !=
            (uint16_t)(crepe_buf[n - 2] | ((uint16_t)crepe_buf[n - 1] << 8))) {
            send_err0(CREPE_E_CRC);
            return 0;
        }
        return 1;
    }
}

static void tx_block(const uint8_t *p, crepe_len_t run)
{
    OUT_PUTC((uint8_t)(run + 1));
    while (run--)
        OUT_PUTC(*p++);
}

/* an answer (SEQ != 0) goes back to the request's link */
void crepe_frame_tx_raw(const uint8_t *raw, crepe_len_t n)
{
    tx_raw_to(raw, n, (uint8_t)(raw[1] != 0));
}

static void tx_raw_to(const uint8_t *raw, crepe_len_t n, uint8_t reply)
{
    crepe_len_t i, start = 0;
    (void)reply;
#if CREPE_TXQ
    /* what is queued goes first, so a LOG stays before its call's RET */
    crepe_tx_begin(1);
#endif
    TX_LOCK();
    PICK(reply);
    OUT_PUTC(0);
    for (i = 0; i < n; i++) {
        if (raw[i] == 0) {                       /* zero ends a block */
            tx_block(raw + start, (crepe_len_t)(i - start));
            start = (crepe_len_t)(i + 1);
        } else if ((crepe_len_t)(i + 1 - start) == 254) { /* full 0xFF block */
            tx_block(raw + start, 254);
            start = (crepe_len_t)(i + 1);
        }
    }
    tx_block(raw + start, (crepe_len_t)(n - start)); /* final block, maybe empty */
    OUT_PUTC(0);
    OUT_FLUSH();
    TX_UNLOCK();
#if CREPE_TXQ
    crepe_tx_end();
#endif
}

#if CREPE_LOG
/* A frame whose payload lies outside crepe_buf (LOG), sent as three pieces
 * (header, payload, CRC) without copying.  Only LOG needs it, so boards
 * without LOG (AVR) keep the smaller single-buffer encoder above. */
typedef struct {
    const uint8_t *p[3];
    crepe_len_t n[3];
} pieces_t;

static uint8_t piece_at(const pieces_t *s, crepe_len_t i)
{
    uint8_t k;
    for (k = 0; k < 2 && i >= s->n[k]; k++)
        i = (crepe_len_t)(i - s->n[k]);
    return s->p[k][i];
}

static void tx_piece_block(const pieces_t *s, crepe_len_t at, crepe_len_t run)
{
    OUT_PUTC((uint8_t)(run + 1));
    while (run--)
        OUT_PUTC(piece_at(s, at++));
}

#if CREPE_TXQ
void crepe_frame_send_from(const uint8_t *payload, crepe_len_t plen, uint8_t seq, uint8_t type)
{
    crepe_tx_begin(1);
    crepe_frame_out(payload, plen, seq, type);
    crepe_tx_end();
}

void crepe_frame_out(const uint8_t *payload, crepe_len_t plen, uint8_t seq, uint8_t type)
#else
void crepe_frame_send_from(const uint8_t *payload, crepe_len_t plen, uint8_t seq, uint8_t type)
#endif
{
    uint8_t hdr[3], crc2[2];
    uint16_t crc;
    pieces_t s;
    crepe_len_t i, start = 0, n = (crepe_len_t)(plen + 5);
    hdr[0] = (uint8_t)(plen + 1);
    hdr[1] = seq;
    hdr[2] = type;
    crc = crc_update(crc_update(0xFFFF, hdr, 3), payload, plen);
    crc2[0] = (uint8_t)crc;
    crc2[1] = (uint8_t)(crc >> 8);
    s.p[0] = hdr; s.n[0] = 3;
    s.p[1] = payload; s.n[1] = plen;
    s.p[2] = crc2; s.n[2] = 2;
    TX_LOCK();
    PICK(seq != 0);
    OUT_PUTC(0);
    for (i = 0; i < n; i++) {
        if (piece_at(&s, i) == 0) {
            tx_piece_block(&s, start, (crepe_len_t)(i - start));
            start = (crepe_len_t)(i + 1);
        } else if ((crepe_len_t)(i + 1 - start) == 254) {
            tx_piece_block(&s, start, 254);
            start = (crepe_len_t)(i + 1);
        }
    }
    tx_piece_block(&s, start, (crepe_len_t)(n - start));
    OUT_PUTC(0);
    OUT_FLUSH();
    TX_UNLOCK();
}
#endif

void crepe_frame_send(uint8_t *raw, crepe_len_t plen, uint8_t seq, uint8_t type)
{
    uint16_t crc;
    raw[0] = (uint8_t)(plen + 1);
    raw[1] = seq;
    raw[2] = type;
    crc = crepe_crc16(raw, (crepe_len_t)(plen + 3));
    raw[plen + 3] = (uint8_t)crc;
    raw[plen + 4] = (uint8_t)(crc >> 8);
    crepe_frame_tx_raw(raw, (crepe_len_t)(plen + 5));
}

void crepe_poll(void)
{
    int16_t c;
#if CREPE_CALL_TASK
    /* a called function's own crepe_poll() on the worker: crepe_poll()'s
     * task goes on polling meanwhile, two would take each other's bytes */
    if (crepe_call_async && crepe_port_in_call_task())
        return;
    crepe_call_poll(); /* the worker's answer, once ready */
#endif
#ifdef CREPE_POLL_HOOK
    CREPE_POLL_HOOK(); /* ESP32, UNO R4: drop the copy of the report the shell has shown */
#endif
#if CREPE_SAMPLE
    crepe_sample_poll(); /* a sample when its time has come; batches to the queue */
#endif
#if CREPE_STREAM_SLOTS
    crepe_stream_poll(); /* STREAM functions whose time has come */
#endif
#if CREPE_TXQ
    crepe_txq_poll(); /* what interrupts and other tasks queued */
#endif
#if CREPE_NET
    crepe_port_net_poll(); /* accept, read the sockets: crepe_net_accept / rx */
    crepe_net_tick();
    {
        /* a verified frame from the network session: fed whole, so a
         * serial frame half in the buffer is dropped (its PC resends) */
        int s;
        size_t n, i;
        const uint8_t *w;
        while ((w = crepe_net_frame(&s, &n)) != 0) {
            uint8_t done = 0;
            rx_reset();
            crepe_rx_link = CREPE_NET_LINK_OF(s);
            crepe_rx_slot = (int8_t)s; /* the answer goes back where it came from */
            for (i = 0; i < n && !done; i++)
                if (crepe_frame_feed(w[i])) {
                    crepe_dispatch();
                    done = 1;
                }
            crepe_net_frame_done(s);
            rx_reset();
        }
    }
    if ((c = crepe_port_getc()) < 0)
        return;
    crepe_rx_link = CREPE_LINK_SERIAL;
    crepe_rx_slot = -1;
    do {
        if (crepe_frame_feed((uint8_t)c))
            crepe_dispatch();
    } while ((c = crepe_port_getc()) >= 0);
#else
    while ((c = crepe_port_getc()) >= 0) {
        if (crepe_frame_feed((uint8_t)c))
            crepe_dispatch();
    }
#endif
}

#endif /* CREPE_ENABLED */
