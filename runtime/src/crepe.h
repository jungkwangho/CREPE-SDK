/* crepe.h - public API of the CREPE firmware runtime. */
#ifndef CREPE_H
#define CREPE_H

#include <stdint.h>
#include "crepe_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* protocol constants (docs/protocol.md) */
#define CREPE_PROTO_VER 1

enum {
    CREPE_T_HELLO = 0x01, CREPE_T_PING = 0x02, CREPE_T_PONG = 0x03,
    CREPE_T_CALL = 0x10, CREPE_T_BUSY = 0x11, CREPE_T_RET = 0x12,
    CREPE_T_ERR = 0x13, CREPE_T_LOG = 0x14, CREPE_T_LOST = 0x15,
    CREPE_T_STREAM = 0x20, CREPE_T_DATA = 0x21,
    CREPE_T_ALLOC = 0x30, CREPE_T_FREE = 0x31,
    CREPE_T_MEM_READ = 0x40, CREPE_T_MEM_WRITE = 0x41,
    CREPE_T_REG_RANGES = 0x42, CREPE_T_REG_READ = 0x43, CREPE_T_REG_WRITE = 0x44
};

enum {
    CREPE_E_CRC = 0x01, CREPE_E_FRAME = 0x02, CREPE_E_UNSUPPORTED = 0x03,
    CREPE_E_UNKNOWN_ID = 0x04, CREPE_E_ARGS = 0x05, CREPE_E_RESULT_LOST = 0x06,
    CREPE_E_RANGE = 0x07, CREPE_E_ARENA_FULL = 0x08, CREPE_E_BAD_HANDLE = 0x09,
    CREPE_E_NO_SLOT = 0x0A, CREPE_E_SIG = 0x0B, CREPE_E_TOO_BIG = 0x0C,
    CREPE_E_BUS = 0x0D
};

enum {
    CREPE_F_ARENA = 1u << 0, CREPE_F_STREAM = 1u << 1, CREPE_F_LOG = 1u << 2,
    CREPE_F_RETAIN = 1u << 3, CREPE_F_MEM = 1u << 4, CREPE_F_I64 = 1u << 5,
    CREPE_F_WDT = 1u << 6, CREPE_F_USB_RESET = 1u << 7, CREPE_F_REG = 1u << 8
};

#if CREPE_ENABLED

/* Reset protocol state and announce the board with an unsolicited HELLO. */
void crepe_init(void);
/* Non-blocking: drain received bytes from the port and run complete frames. */
void crepe_poll(void);
#if CREPE_LOG
/* Send user text as a LOG frame (truncated to the frame size).  Safe while a
 * request is being received or a call runs (crepe_buf is not touched); not
 * from an interrupt.  From another task than crepe_poll()'s only where the
 * port locks whole frames (CREPE_TX_LOCK, crepe_config.h: ESP-IDF does). */
void crepe_log(const char *text, uint16_t len);
#else
static inline void crepe_log(const char *t, uint16_t n) { (void)t; (void)n; }
#endif

#if defined(ARDUINO)
/* Arduino: Serial.begin(baud) + crepe_init(). Call crepe_poll() in loop(). */
void crepe_begin(uint32_t baud);
#elif defined(__ZEPHYR__) && defined(CONFIG_CREPE)
/* Zephyr (ports/zephyr): open the link + crepe_init(); then call
 * crepe_poll() often.  crepe_start(): the same, and a thread of its own
 * runs crepe_poll(). */
void crepe_begin(uint32_t baud);
void crepe_start(uint32_t baud);
#elif defined(ESP_PLATFORM)
/* ESP-IDF (ports/espidf): open the link + crepe_init(); then call
 * crepe_poll() often.  crepe_start(): the same, and a FreeRTOS task of its
 * own runs crepe_poll(). */
void crepe_begin(uint32_t baud);
void crepe_start(uint32_t baud);
#endif
/* Runtime-owned main() ports (STM32Cube): optional user hooks. */
void user_setup(void);
void user_loop(void);

/* ---- port hooks: implemented once per port (runtime/ports/...) ---------- */
int16_t crepe_port_getc(void);       /* next received byte, or -1 if none */
void crepe_port_putc(uint8_t b);     /* queue one byte for transmission */
void crepe_port_flush(void);         /* end of frame: push queued bytes out */
uint32_t crepe_micros(void);         /* free-running microsecond counter */

/* ---- frame layer (exposed for tests) ------------------------------------ */
extern uint8_t crepe_buf[CREPE_FRAME_MAX + 4];
/* Feed one received byte. Returns 1 when crepe_buf holds a valid frame,
 * 0 otherwise. May itself send ERR E_CRC / E_FRAME. */
uint8_t crepe_frame_feed(uint8_t b);
/* Fill header+CRC of raw[] (payload already at raw+3) and transmit it. */
void crepe_frame_send(uint8_t *raw, crepe_len_t plen, uint8_t seq, uint8_t type);
/* Transmit an already complete raw frame (LEN..CRC) COBS-encoded. */
void crepe_frame_tx_raw(const uint8_t *raw, crepe_len_t n);
/* Build and transmit a frame whose payload lies elsewhere (not crepe_buf);
 * built only with CREPE_LOG. */
void crepe_frame_send_from(const uint8_t *payload, crepe_len_t plen, uint8_t seq, uint8_t type);
#if CREPE_TXQ
/* The send queue (crepe_txq.c).  crepe_frame_out: send_from by the owner of
 * the transmitter (no queue, no ownership); the others take it. */
void crepe_frame_out(const uint8_t *payload, crepe_len_t plen, uint8_t seq, uint8_t type);
void crepe_txq_init(void);
uint8_t crepe_txq_put(uint8_t type, const uint8_t *p, crepe_len_t n);
uint8_t crepe_tx_begin(uint8_t wait);
void crepe_tx_end(void);
void crepe_txq_poll(void);
void crepe_txq_log(const uint8_t *text, crepe_len_t len);
#endif
uint16_t crepe_crc16(const uint8_t *p, crepe_len_t n);
/* Run the frame currently in crepe_buf. */
void crepe_dispatch(void);
#if CREPE_USB_RESET
/* Set by the port once its reset interrupt runs (before crepe_init): HELLO
 * says USB_RESET only then, so a sketch that brings its own port and calls
 * crepe_init() alone does not promise a reset nobody performs (review #10 L4). */
extern uint8_t crepe_usb_reset_on;
#endif

#else /* release build: everything disappears */
static inline void crepe_init(void) {}
static inline void crepe_poll(void) {}
static inline void crepe_log(const char *t, uint16_t n) { (void)t; (void)n; }
static inline void crepe_begin(uint32_t baud) { (void)baud; }
static inline void crepe_start(uint32_t baud) { (void)baud; }
#endif

#ifdef __cplusplus
}
#endif
#endif /* CREPE_H */
