/* crepe_port_espidf.c - ESP-IDF port (framework = espidf, without Arduino).
 * ESP-IDF 5.3 or later (usb_serial_jtag_is_driver_installed).
 *
 * The link to the PC:
 *   USB Serial/JTAG  the chip's own USB port (ESP32-C3, -S3, -C6, -H2, ...:
 *                    the default where the chip has one).  Opening the port
 *                    does not reset the board; the PC resets it with RTS.
 *   UART             CREPE_IDF_UART=0 (1, 2): the default on chips without
 *                    USB Serial/JTAG (ESP32 classic, -S2).  UART0 is the USB
 *                    port of a DevKit (CP2102 / CH340, esptool auto-reset).
 * Choose with build_flags = -D CREPE_IDF_UART=0 (a UART) or -1 (USB
 * Serial/JTAG).  UART1 and UART2 need their pins:
 * -D CREPE_IDF_UART_TX=n -D CREPE_IDF_UART_RX=n.
 *
 * app_main:
 *     #include <crepe.h>
 *     void app_main(void) { crepe_start(115200); ... }
 * crepe_start() opens the link and runs crepe_poll() in a FreeRTOS task of
 * its own; app_main can return or go on with its own work, and any task may
 * call crepe_log() (whole frames are sent under a mutex: CREPE_TX_LOCK).  Or
 * call crepe_begin(115200) and then crepe_poll() often from your own loop.
 *
 * With crepe_start() called functions run on a task of their own, crepe_call
 * (CREPE_CALL_STACK bytes of stack, default 6144; raise it for functions
 * with big locals or printf), while the crepe task (CREPE_TASK_STACK, 6144:
 * %repeat functions run on it) answers watches, %repeat and traces
 * meanwhile (docs/protocol.md 5.20; -DCREPE_CALL_TASK=0: on the crepe task
 * as before).  crepe_call has priority CREPE_CALL_PRIORITY (one below the
 * crepe task's CREPE_TASK_PRIORITY, 2), so the crepe task answers whatever
 * the call does.  A %repeat function then runs beside a call (on a
 * two-core chip at the same moment): one that shares data, a bus or a
 * peripheral with the functions you call must guard it.  A long function
 * that never waits starves that core's idle task, and the task watchdog
 * then complains: wait with vTaskDelay() in long loops.
 *
 * The network link (docs/protocol.md 12): crepe_start_tcp(port, flags), once
 * Wi-Fi is up, takes the shell's authenticated TCP connections beside the
 * serial link (crepe shell --tcp IP:port --key crepe.key).  It needs the
 * project's key (`crepe key new`: the build then has CREPE_NET=1 and crepe
 * bind writes the key into crepe_key.c); the crepe task reads the sockets
 * in crepe_poll().  The firmware file holds the key.
 *
 * Keep other output off the link: crepe_begin() sends ESP-IDF's log output
 * (ESP_LOGx, from tasks; not the early/ISR logs) to the shell as LOG frames
 * (CREPE_LOG_REDIRECT; with -DCREPE_LOG_REDIRECT=0 it turns them off, as
 * they would break up frames).  printf() and the console still write to the
 * link unless the console is off or elsewhere: in sdkconfig.defaults
 *     CONFIG_ESP_CONSOLE_NONE=y
 *     CONFIG_ESP_CONSOLE_SECONDARY_NONE=y
 * (delete sdkconfig.<env> so the next build takes them).  crepe_log() sends
 * text the shell shows.
 */
#if defined(ESP_PLATFORM) && !defined(ARDUINO) && !defined(CREPE_PORT_HOST) && !defined(__ZEPHYR__)
#include "crepe.h"

#if CREPE_ENABLED
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/soc_caps.h"
#if CREPE_NET
#include "crepe_net.h"
#endif

#ifndef CREPE_IDF_UART
#if SOC_USB_SERIAL_JTAG_SUPPORTED
#define CREPE_IDF_UART (-1)
#else
#define CREPE_IDF_UART 0
#endif
#endif

#ifndef CREPE_TASK_STACK
#define CREPE_TASK_STACK 6144 /* %repeat functions run on it (and calls without CREPE_CALL_TASK) */
#endif
#ifndef CREPE_CALL_STACK
#define CREPE_CALL_STACK CREPE_TASK_STACK /* called functions run on it */
#endif
#ifndef CREPE_CALL_PRIORITY
/* one below the crepe task: it answers whatever the call does (review A-L3) */
#define CREPE_CALL_PRIORITY (CREPE_TASK_PRIORITY > 1 ? CREPE_TASK_PRIORITY - 1 : 1)
#endif
#ifndef CREPE_TASK_PRIORITY
#define CREPE_TASK_PRIORITY 2
#endif

#if CREPE_IDF_UART < 0
#if !SOC_USB_SERIAL_JTAG_SUPPORTED
#error "CREPE: this chip has no USB Serial/JTAG; build with -D CREPE_IDF_UART=0"
#endif
#include "driver/usb_serial_jtag.h"
#include "hal/usb_serial_jtag_ll.h"
#ifndef USB_SERIAL_JTAG_LL_INTR_MASK
#define USB_SERIAL_JTAG_LL_INTR_MASK 0x7ffff /* every interrupt (low-level header of another IDF version) */
#endif
#else
#include "driver/uart.h"
#if CREPE_IDF_UART != 0 && (!defined(CREPE_IDF_UART_TX) || !defined(CREPE_IDF_UART_RX))
/* their default pins may be the flash's (GPIO9/10 on the ESP32) */
#error "CREPE: UART1 and UART2 need their pins: -D CREPE_IDF_UART_TX=n -D CREPE_IDF_UART_RX=n"
#endif
/* UART0: its own pins, set again.  With the console off
 * (CONFIG_ESP_CONSOLE_NONE) the bootloader releases them - TX back to a
 * plain GPIO, RX disconnected - so leaving them unchanged kept the link
 * silent both ways (user test, ESP32-WROOM, ESP-IDF 6.1). */
#include "soc/uart_pins.h"
#ifndef CREPE_IDF_UART_TX
#define CREPE_IDF_UART_TX U0TXD_GPIO_NUM
#endif
#ifndef CREPE_IDF_UART_RX
#define CREPE_IDF_UART_RX U0RXD_GPIO_NUM
#endif
#endif

/* how long a frame may wait for the PC: a closed USB port must not stall
 * the board */
#define CREPE_TX_WAIT pdMS_TO_TICKS(100)

/* a frame is written in one piece (COBS adds 2 bytes per 254, plus the
 * delimiter): one driver call per frame, not per byte */
static uint8_t tx[CREPE_FRAME_MAX + 16];
static uint16_t tx_n;
/* the byte the polling task waited for, handed to crepe_poll() first */
static int16_t peeked = -1;

/* whole frames from any task (crepe_config.h CREPE_TX_LOCK) */
static StaticSemaphore_t tx_mutex_mem;
static SemaphoreHandle_t tx_mutex;

void crepe_tx_lock(void)
{
    if (tx_mutex)
        xSemaphoreTake(tx_mutex, portMAX_DELAY);
}

void crepe_tx_unlock(void)
{
    if (tx_mutex)
        xSemaphoreGive(tx_mutex);
}

static int read_byte(uint8_t *b, TickType_t wait)
{
#if CREPE_IDF_UART < 0
    return usb_serial_jtag_read_bytes(b, 1, wait);
#else
    return uart_read_bytes(CREPE_IDF_UART, b, 1, wait);
#endif
}

int16_t crepe_port_getc(void)
{
    uint8_t b;
    if (peeked >= 0) {
        int16_t v = peeked;
        peeked = -1;
        return v;
    }
    return read_byte(&b, 0) == 1 ? b : -1;
}

void crepe_port_flush(void)
{
    if (tx_n == 0)
        return;
#if CREPE_IDF_UART < 0
    usb_serial_jtag_write_bytes(tx, tx_n, CREPE_TX_WAIT);
#else
    uart_write_bytes(CREPE_IDF_UART, tx, tx_n);
#endif
    tx_n = 0;
}

void crepe_port_putc(uint8_t b)
{
    if (tx_n >= sizeof tx)
        crepe_port_flush();
    tx[tx_n++] = b;
}

uint32_t crepe_micros(void) { return (uint32_t)esp_timer_get_time(); }

#if CREPE_LOG_REDIRECT
#include <stdio.h>
/* ESP_LOGx output into LOG frames, a line per frame.  ESP-IDF prints a line
 * in pieces (the "I (193) wifi:" prefix, then the text: user test showed
 * every Wi-Fi line split in two), so the pieces are kept until the newline.
 * One task's line at a time: another task's piece sends the kept one first.
 * The colour codes of CONFIG_LOG_COLORS the shell shows as dots. */
static SemaphoreHandle_t log_mutex;
static StaticSemaphore_t log_mutex_mem;
static char log_line[CREPE_LOG_LINE];
static size_t log_n;
static TaskHandle_t log_owner;

/* lines logged inside the send path (log_vprintf), told with the next one */
static volatile uint16_t log_dropped;

static void log_send(void)
{
    size_t n = log_n;
    if (log_dropped) {
        uint16_t d = log_dropped;
        log_dropped = 0;
        crepe_logf("crepe: %u log line(s) dropped in the send path", (unsigned)d);
    }
    while (n > 0 && (log_line[n - 1] == '\n' || log_line[n - 1] == '\r'))
        n--;
    if (n > 0)
        crepe_log(log_line, (uint16_t)n);
    log_n = 0;
}

static int log_vprintf(const char *fmt, va_list ap)
{
    /* a line logged inside the send path (NimBLE logs from
     * ble_gatts_notify_custom, which crepe calls under TX_LOCK) cannot become
     * a frame: the TX mutex is held by this very task, and taking it again
     * would wait for ever.  Dropped. */
    if (!xPortInIsrContext() && tx_mutex && xSemaphoreGetMutexHolder(tx_mutex) == xTaskGetCurrentTaskHandle()) {
        if (strchr(fmt, '\n') && log_dropped < 0xFFFF)
            log_dropped++; /* a line (its pieces come one call each) */
        return 0;
    }
    if (xPortInIsrContext() || xSemaphoreTake(log_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        crepe_vlogf(fmt, ap); /* as it comes */
        return 0;
    }
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    if (log_n > 0 && log_owner != me)
        log_send();
    log_owner = me;
    int k = vsnprintf(log_line + log_n, sizeof log_line - log_n, fmt, ap);
    if (k > 0) {
        size_t room = sizeof log_line - 1 - log_n;
        log_n += (size_t)k < room ? (size_t)k : room; /* a longer line is cut */
        /* each line of the text its own frame; the rest waits for its newline */
        char *nl;
        while ((nl = memchr(log_line, '\n', log_n)) != NULL) {
            size_t len = (size_t)(nl - log_line) + 1;
            size_t rest = log_n - len;
            log_n = len;
            log_send();
            memmove(log_line, nl + 1, rest);
            log_n = rest;
        }
        if (log_n >= sizeof log_line - 1)
            log_send();
    }
    xSemaphoreGive(log_mutex);
    return k;
}
#endif

void crepe_begin(uint32_t baud)
{
    if (!tx_mutex)
        tx_mutex = xSemaphoreCreateMutexStatic(&tx_mutex_mem);
#if !CREPE_LOG_REDIRECT
    esp_log_level_set("*", ESP_LOG_NONE); /* ESP_LOGx would break up frames */
#endif
#if CREPE_IDF_UART < 0
    (void)baud; /* USB: no line speed */
    usb_serial_jtag_driver_config_t c = {
        .tx_buffer_size = 512,
        .rx_buffer_size = 512,
    };
    if (!usb_serial_jtag_is_driver_installed()) {
        /* interrupts another firmware enabled (Arduino's USB driver: bus
         * reset, ...) survive a reset over USB, which leaves the USB
         * peripheral as it was; the driver's ISR clears only its own, so one
         * of those pending would fire forever: crepe_start() never returns
         * and the board never answers (user test: C3 SuperMini and XIAO
         * ESP32-S3 silent after their first ESP-IDF upload, until unplugged).
         * A driver the program installed before crepe_begin() gets no such
         * cleaning: install it after, or let CREPE install it. */
        usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
        usb_serial_jtag_driver_install(&c);
    }
#else
    uart_config_t c = {
        .baud_rate = (int)baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_is_driver_installed(CREPE_IDF_UART))
        uart_driver_delete(CREPE_IDF_UART); /* the console's, at another speed */
    uart_driver_install(CREPE_IDF_UART, 1024, 0, 0, NULL, 0);
    uart_param_config(CREPE_IDF_UART, &c);
    uart_set_pin(CREPE_IDF_UART, CREPE_IDF_UART_TX, CREPE_IDF_UART_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
#endif
    crepe_init();
#if CREPE_LOG_REDIRECT
    /* last: the driver is in place and the boot HELLO went first (the
     * driver's own install log lines went to the console, which is off) */
    if (!log_mutex)
        log_mutex = xSemaphoreCreateMutexStatic(&log_mutex_mem);
    esp_log_set_vprintf(log_vprintf);
#endif
}

#if CREPE_NET
/* RESET (crepe_net_lwip.c): the serial side's output out first */
void crepe_port_net_drain(void)
{
#if CREPE_IDF_UART < 0
    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100));
#else
    uart_wait_tx_done(CREPE_IDF_UART, pdMS_TO_TICKS(100));
#endif
}
#define net_open() crepe_net_lwip_open()
#else
static int net_open(void) { return 0; }
#endif

#if CREPE_CALL_TASK
static uint8_t call_kicked; /* the crepe task's own: a call just went to the worker */
#endif

static void crepe_task(void *arg)
{
    (void)arg;
    for (;;) {
        /* sleep until a byte comes (or 10 ms pass) instead of spinning; with
         * a network connection open the sockets are read every tick */
        uint8_t b;
        if (peeked < 0 && read_byte(&b, net_open() ? 1 : pdMS_TO_TICKS(10)) == 1)
            peeked = b;
        crepe_poll();
#if CREPE_CALL_TASK
        if (call_kicked) {
            /* a short call: its answer at once, not after the next 10 ms
             * read (review A-M1); a long one is answered after a read */
            call_kicked = 0;
            /* two ticks: at least one whole tick, wherever in a tick it
             * started (1000 Hz: one tick may be almost nothing; re-check L1) */
            if (ulTaskNotifyTake(pdTRUE, 2))
                crepe_poll();
        }
#endif
    }
}

#if CREPE_CALL_TASK
/* calls on a task of their own (crepe_core.c) */
static TaskHandle_t call_task, poll_task;

void crepe_port_call_kick(void)
{
    if (xTaskGetCurrentTaskHandle() == poll_task) {
        ulTaskNotifyTake(pdTRUE, 0); /* a stale "done" from a long call */
        call_kicked = 1;
    }
    xTaskNotifyGive(call_task);
}
void crepe_port_call_done(void)
{
    if (poll_task)
        xTaskNotifyGive(poll_task);
}
uint8_t crepe_port_in_call_task(void) { return call_task && xTaskGetCurrentTaskHandle() == call_task; }

static void call_main(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        crepe_call_work();
    }
}
#endif

void crepe_start(uint32_t baud)
{
#if CREPE_CALL_TASK
    /* before crepe_begin(): its boot HELLO already says CALL_TASK (a shell
     * that takes the boot HELLO saw the board without it: user test, C3).
     * No memory for it: calls run on the crepe task, as with crepe_begin() */
    if (xTaskCreate(call_main, "crepe_call", CREPE_CALL_STACK, NULL, CREPE_CALL_PRIORITY, &call_task) == pdPASS)
        crepe_call_async = 1;
#endif
    crepe_begin(baud);
#if CREPE_CALL_TASK
    if (xTaskCreate(crepe_task, "crepe", CREPE_TASK_STACK, NULL, CREPE_TASK_PRIORITY, &poll_task) != pdPASS)
#else
    if (xTaskCreate(crepe_task, "crepe", CREPE_TASK_STACK, NULL, CREPE_TASK_PRIORITY, NULL) != pdPASS)
#endif
        crepe_log("crepe: no memory for the crepe task", 35); /* the shell shows it if it listens */
}

#endif /* CREPE_ENABLED */
#endif
