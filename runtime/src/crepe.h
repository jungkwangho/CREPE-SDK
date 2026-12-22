/* crepe.h - public API of the CREPE firmware runtime. */
#ifndef CREPE_H
#define CREPE_H

#include <stdint.h>
#include <stdarg.h>
#include "crepe_config.h"

/* printf-style checking where the compiler has it */
#if defined(__GNUC__) || defined(__clang__)
#define CREPE_PRINTF_(f, a) __attribute__((format(printf, f, a)))
#else
#define CREPE_PRINTF_(f, a)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* protocol constants (docs/protocol.md) */
#define CREPE_PROTO_VER 1

enum {
    CREPE_T_HELLO = 0x01, CREPE_T_PING = 0x02, CREPE_T_PONG = 0x03,
    CREPE_T_CALL = 0x10, CREPE_T_BUSY = 0x11, CREPE_T_RET = 0x12,
    CREPE_T_ERR = 0x13, CREPE_T_LOG = 0x14, CREPE_T_LOST = 0x15, CREPE_T_RESET = 0x16,
    CREPE_T_RELEASE = 0x17,
    CREPE_T_STREAM = 0x20, CREPE_T_DATA = 0x21, CREPE_T_SIM_SET = 0x60,
    CREPE_T_ALLOC = 0x30, CREPE_T_FREE = 0x31,
    CREPE_T_MEM_READ = 0x40, CREPE_T_MEM_WRITE = 0x41,
    CREPE_T_REG_RANGES = 0x42, CREPE_T_REG_READ = 0x43, CREPE_T_REG_WRITE = 0x44,
    CREPE_T_SAMPLE_START = 0x50, CREPE_T_SAMPLE_STOP = 0x51, CREPE_T_SAMPLES = 0x52,
    CREPE_T_TRACE = 0x53, CREPE_T_TRACE_CTL = 0x54
};

enum {
    CREPE_E_CRC = 0x01, CREPE_E_FRAME = 0x02, CREPE_E_UNSUPPORTED = 0x03,
    CREPE_E_UNKNOWN_ID = 0x04, CREPE_E_ARGS = 0x05, CREPE_E_RESULT_LOST = 0x06,
    CREPE_E_RANGE = 0x07, CREPE_E_ARENA_FULL = 0x08, CREPE_E_BAD_HANDLE = 0x09,
    CREPE_E_NO_SLOT = 0x0A, CREPE_E_SIG = 0x0B, CREPE_E_TOO_BIG = 0x0C,
    CREPE_E_BUS = 0x0D, CREPE_E_BUSY = 0x0E, CREPE_E_LINK = 0x0F
};

enum {
    CREPE_F_ARENA = 1u << 0, CREPE_F_STREAM = 1u << 1, CREPE_F_LOG = 1u << 2,
    CREPE_F_RETAIN = 1u << 3, CREPE_F_MEM = 1u << 4, CREPE_F_I64 = 1u << 5,
    CREPE_F_WDT = 1u << 6, CREPE_F_USB_RESET = 1u << 7, CREPE_F_REG = 1u << 8,
    CREPE_F_SAMPLE = 1u << 9, CREPE_F_TRACE = 1u << 10, CREPE_F_SIM = 1u << 11,
    CREPE_F_CALL_TASK = 1u << 12, CREPE_F_NET = 1u << 13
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
/* printf into one LOG frame: crepe_logf("rpm %d", rpm).  At most
 * CREPE_LOG_LINE - 1 bytes (the rest is cut), formatted on the caller's
 * stack; a trailing newline is dropped (the shell shows a line per frame).
 * From wherever crepe_log() may be called. */
void crepe_logf(const char *fmt, ...) CREPE_PRINTF_(1, 2);
void crepe_vlogf(const char *fmt, va_list ap);
#else
static inline void crepe_log(const char *t, uint16_t n) { (void)t; (void)n; }
static inline void crepe_logf(const char *fmt, ...) { (void)fmt; }
static inline void crepe_vlogf(const char *fmt, va_list ap) { (void)fmt; (void)ap; }
#endif

#if CREPE_SIM
/* crepe-sim's mock HAL (ports/host/crepe_mock_arduino.c): SIM_SET */
void crepe_sim_set(uint8_t kind, uint8_t pin, uint16_t value);
#endif

#if CREPE_TRACE_ENABLED
/* Use CREPE_TRACE(name, value) (below), which picks one by the value's type.
 * From any task or interrupt; nothing is sent until the PC turns traces on. */
void crepe_trace_i32(const char *name, int32_t v);
void crepe_trace_u32(const char *name, uint32_t v);
void crepe_trace_i64(const char *name, int64_t v);
void crepe_trace_u64(const char *name, uint64_t v);
void crepe_trace_f32(const char *name, float v);
void crepe_trace_f64(const char *name, double v);
/* TRACE_CTL (crepe_core.c): on or off; the counts since it was turned on */
void crepe_trace_ctl(uint8_t on, uint32_t *taken, uint32_t *dropped);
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
#if defined(ESP_PLATFORM) && !defined(__ZEPHYR__)
/* The network link (docs/protocol.md 12): the board takes the shell's
 * authenticated TCP connections on `port` (crepe shell --tcp IP:port --key
 * crepe.key), beside the serial link.  Call it after crepe_start() or
 * crepe_begin() (Arduino-ESP32: in setup(), with crepe_poll() in loop()),
 * once the network is up (Wi-Fi joined).  0, or -1 when the
 * port cannot be opened.  It needs the project's key: `crepe key new` in
 * the project folder; without one the build fails here.
 *
 * flags: CREPE_TCP_MDNS also announces the board on mDNS (service
 * _crepe._tcp, named crepe_name()), so `crepe shell --tcp CREPE-xxxx`
 * and `%transport tcp` find it without its address.  It needs ESP-IDF's
 * mdns component (Arduino-ESP32 has it; ESP-IDF: espressif/mdns).  If the
 * program started mDNS itself, its host name stays and the service is
 * added: a program with its own mDNS (mdns_init, Arduino's MDNS.begin)
 * starts it before this call, as a later mdns_init fails (ESP_ERR_INVALID_STATE). */
#define CREPE_TCP_MDNS 0x01
#if CREPE_NET
int crepe_start_tcp(uint16_t port, uint8_t flags);
/* The board's name on the network: the BLE advertising name (and mDNS's).
 * CREPE-xxxx (the end of the chip's MAC) unless set, before the link starts;
 * up to 31 characters. */
void crepe_set_name(const char *name);
const char *crepe_name(void);
#elif defined(__GNUC__)
__attribute__((error("crepe_start_tcp needs the network key: run `crepe key new` in the project folder, then build again")))
int crepe_start_tcp(uint16_t port, uint8_t flags);
#else
int crepe_start_tcp(uint16_t port, uint8_t flags);
#endif
/* The network link over BLE (docs/protocol.md 12.6, ESP-IDF with NimBLE:
 * CONFIG_BT_NIMBLE_ENABLED=y in sdkconfig, and the project's key).
 * crepe_start_ble(name or NULL): CREPE starts NimBLE and advertises the
 * board (crepe shell --ble [name] --key crepe.key); 0, or -1.  A program
 * that runs NimBLE itself calls crepe_ble_register() before the host starts
 * instead, advertises the board itself and passes every GAP event of its
 * connections to crepe_ble_gap_event (a struct ble_gap_event *).  On
 * Bluedroid (the classic ESP32 under Arduino) only crepe_start_ble: CREPE
 * takes BLE's GAP and GATTS callbacks (one each in Bluedroid: a program's
 * own GATT server stops getting events); crepe_ble_register returns -1
 * there.  Zephyr: the service is there from the build; crepe_start_ble
 * turns Bluetooth on and advertises, or a program advertises itself. */
#if CREPE_NET && CREPE_NET_BLE
int crepe_start_ble(const char *name);
int crepe_ble_register(void);
int crepe_ble_gap_event(void *event);
#elif defined(__GNUC__)
__attribute__((error("crepe_start_ble needs Bluetooth (ESP-IDF: NimBLE or Bluedroid in sdkconfig; Arduino-ESP32: -DCREPE_NET_BLE=1 in build_flags) and the network key (crepe key new)")))
int crepe_start_ble(const char *name);
#else
int crepe_start_ble(const char *name);
#endif
#endif
#if defined(CREPE_PORT_ZEPHYR)
/* Zephyr: the TCP link (ports/zephyr/crepe_net_zephyr.c) and the BLE link
 * (ports/zephyr/crepe_ble_zephyr.c).  The board's name: CREPE-xxxx (the end of
 * the chip's ID, CONFIG_HWINFO) unless set, before a link starts.
 *
 * crepe_start_tcp(port, flags): as on ESP-IDF, but it may be called before
 * the network is up.  CREPE_TCP_MDNS uses Zephyr's mDNS responder
 * (CONFIG_MDNS_RESPONDER, CONFIG_DNS_SD, CONFIG_NET_HOSTNAME_ENABLE). */
#define CREPE_TCP_MDNS 0x01
#if CREPE_NET && CREPE_NET_TCP
int crepe_start_tcp(uint16_t port, uint8_t flags);
#elif defined(__GNUC__)
__attribute__((error("crepe_start_tcp needs TCP sockets (Zephyr: CONFIG_NETWORKING, CONFIG_NET_IPV4, CONFIG_NET_TCP and CONFIG_NET_SOCKETS) and the network key (crepe key new)")))
int crepe_start_tcp(uint16_t port, uint8_t flags);
#endif
#if CREPE_NET
void crepe_set_name(const char *name);
const char *crepe_name(void);
#endif
#if CREPE_NET && CREPE_NET_BLE
int crepe_start_ble(const char *name);
int crepe_ble_register(void);
int crepe_ble_gap_event(void *event);
#elif defined(__GNUC__)
__attribute__((error("crepe_start_ble needs Bluetooth (Zephyr: CONFIG_BT=y and CONFIG_BT_PERIPHERAL=y in prj.conf) and the network key (crepe key new)")))
int crepe_start_ble(const char *name);
#endif
#endif
#if defined(CREPE_PORT_NRF52)
/* Adafruit nRF52 Arduino core: the BLE link (ports/arduino/crepe_ble_bluefruit.cpp),
 * with -DCREPE_NET_BLE=1 in build_flags and the project's key.
 * crepe_start_ble(name or NULL), in setup() after crepe_begin(): CREPE starts
 * Bluefruit and advertises.  A program that runs Bluefruit itself calls
 * crepe_ble_register() after Bluefruit.begin() instead and advertises itself.
 * The board's name: CREPE-xxxx unless set before. */
#if CREPE_NET && CREPE_NET_BLE
int crepe_start_ble(const char *name);
int crepe_ble_register(void);
int crepe_ble_gap_event(void *event);
void crepe_set_name(const char *name);
const char *crepe_name(void);
#else
__attribute__((error("crepe_start_ble needs -DCREPE_NET_BLE=1 in build_flags (platformio.ini) and the network key (crepe key new)")))
int crepe_start_ble(const char *name);
#endif
#endif
#if CREPE_CALL_TASK
/* Calls on a task of their own (crepe_config.h, docs/protocol.md 5.20).
 * The port's crepe_start() makes a worker that runs crepe_call_work() each
 * time crepe_port_call_kick() wakes it, then sets crepe_call_async. */
extern uint8_t crepe_call_async;
void crepe_call_work(void);           /* the worker: run the CALL waiting */
void crepe_call_poll(void);           /* crepe_poll(): send its answer once ready */
void crepe_port_call_kick(void);      /* wake the worker: a CALL waits */
void crepe_port_call_done(void);      /* wake crepe_poll()'s task: an answer waits */
uint8_t crepe_port_in_call_task(void); /* 1 on the worker */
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
#if CREPE_SAMPLE
void crepe_sample_poll(void); /* crepe_poll() calls it */
#endif
#if CREPE_STREAM_SLOTS
void crepe_stream_poll(void); /* crepe_poll() calls it */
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
static inline void crepe_logf(const char *fmt, ...) { (void)fmt; }
static inline void crepe_vlogf(const char *fmt, va_list ap) { (void)fmt; (void)ap; }
static inline void crepe_begin(uint32_t baud) { (void)baud; }
static inline void crepe_start(uint32_t baud) { (void)baud; }
#define CREPE_TCP_MDNS 0x01
static inline int crepe_start_tcp(uint16_t port, uint8_t flags) { (void)port; (void)flags; return -1; }
static inline int crepe_start_ble(const char *name) { (void)name; return -1; }
#endif

#ifdef __cplusplus
}
#endif

/* CREPE_TRACE("motor.rpm", rpm): the value (an integer or a floating-point
 * number) with its name and the time, shown by the shell as a [trace] line.
 * From any task or interrupt (not ESP32 ESP_INTR_FLAG_IRAM ones: the code and
 * the name are in flash).  While a shell has traces on, a task's trace is sent
 * before it returns (about 3 ms for a 30-byte frame at 115200 baud), so the
 * firmware's timing differs with and without a shell listening.  Off
 * (CREPE_TRACE_ENABLED 0, a release build): the value is not evaluated.
 * C++: overloads, declared outside extern "C" (include crepe.h outside your
 * own extern "C" block).  C11: _Generic.  Before C11: every value as int64,
 * so a float loses its fraction; call crepe_trace_f32/f64 for those. */
#if CREPE_ENABLED && CREPE_TRACE_ENABLED
#include <limits.h>
#if LONG_MAX > 2147483647L
#define crepe_trace_long_ crepe_trace_i64
#define crepe_trace_ulong_ crepe_trace_u64
#else
#define crepe_trace_long_(n, v) crepe_trace_i32((n), (int32_t)(v))
#define crepe_trace_ulong_(n, v) crepe_trace_u32((n), (uint32_t)(v))
#endif
#ifdef __cplusplus
static inline void crepe_trace_(const char *n, signed char v) { crepe_trace_i32(n, v); }
static inline void crepe_trace_(const char *n, unsigned char v) { crepe_trace_u32(n, v); }
static inline void crepe_trace_(const char *n, char v) { crepe_trace_i32(n, v); }
static inline void crepe_trace_(const char *n, bool v) { crepe_trace_u32(n, v); }
static inline void crepe_trace_(const char *n, short v) { crepe_trace_i32(n, v); }
static inline void crepe_trace_(const char *n, unsigned short v) { crepe_trace_u32(n, v); }
static inline void crepe_trace_(const char *n, int v) { crepe_trace_i32(n, (int32_t)v); }
static inline void crepe_trace_(const char *n, unsigned v) { crepe_trace_u32(n, (uint32_t)v); }
static inline void crepe_trace_(const char *n, long v) { crepe_trace_long_(n, v); }
static inline void crepe_trace_(const char *n, unsigned long v) { crepe_trace_ulong_(n, v); }
static inline void crepe_trace_(const char *n, long long v) { crepe_trace_i64(n, v); }
static inline void crepe_trace_(const char *n, unsigned long long v) { crepe_trace_u64(n, v); }
static inline void crepe_trace_(const char *n, float v) { crepe_trace_f32(n, v); }
static inline void crepe_trace_(const char *n, double v) { crepe_trace_f64(n, v); }
static inline void crepe_trace_(const char *n, long double v) { crepe_trace_f64(n, (double)v); }
#define CREPE_TRACE(name, v) crepe_trace_((name), (v))
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
static inline void crepe_trace_l_(const char *n, long v) { crepe_trace_long_(n, v); }
static inline void crepe_trace_ul_(const char *n, unsigned long v) { crepe_trace_ulong_(n, v); }
static inline void crepe_trace_ld_(const char *n, long double v) { crepe_trace_f64(n, (double)v); }
/* (v) + 0: qualifiers gone on every compiler (a volatile float stays a
 * float), and the small integer types become int (review #42 L4) */
#define CREPE_TRACE(name, v) _Generic((v) + 0, \
    unsigned int: crepe_trace_u32, unsigned long: crepe_trace_ul_, long: crepe_trace_l_, \
    long long: crepe_trace_i64, unsigned long long: crepe_trace_u64, \
    float: crepe_trace_f32, double: crepe_trace_f64, long double: crepe_trace_ld_, \
    default: crepe_trace_i32)((name), (v))
#else
/* before C11: as a 64-bit integer (a float loses its fraction) */
#define CREPE_TRACE(name, v) crepe_trace_i64((name), (int64_t)(v))
#endif
#else
#define CREPE_TRACE(name, v) ((void)sizeof(v))
#endif

/* Arduino: CrepeLog is a Print stream whose lines go to the shell as LOG
 * frames - CrepeLog.println(x), CrepeLog.printf(...) where the core's Print
 * has printf.  A line goes when it ends ('\n') or CREPE_LOG_LINE - 1 bytes
 * fill it; Serial.print beside the link still shows as loose [log] text,
 * but not from interrupts or other tasks while a frame is being sent.
 * One line buffer: for one task (the loop).  Written from two at once
 * (ESP32 tasks, RP2040 core 1) the lines mix, but nothing outside the
 * buffer is written.  With LOG off (AVR default) or CREPE compiled out
 * (CREPE_ENABLED=0), CrepeLog drops what it gets: the sketch still builds. */
#if defined(__cplusplus) && defined(ARDUINO) && !(CREPE_ENABLED && CREPE_LOG)
#include <Print.h>
class CrepeLogClass : public Print {
public:
    size_t write(uint8_t) override { return 1; }
    size_t write(const uint8_t *, size_t n) override { return n; }
    using Print::write;
};
static CrepeLogClass CrepeLog;
#elif defined(__cplusplus) && defined(ARDUINO)
#include <Print.h>
class CrepeLogClass : public Print {
public:
    size_t write(uint8_t c) override;
    size_t write(const uint8_t *p, size_t n) override;
    using Print::write;
private:
    char line_[CREPE_LOG_LINE];
    uint16_t n_ = 0;
};
extern CrepeLogClass CrepeLog;
#endif
#endif /* CREPE_H */
