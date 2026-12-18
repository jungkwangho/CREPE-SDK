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
 * Called functions run on the crepe task: CREPE_TASK_STACK bytes of stack
 * (default 6144; raise it for functions with big locals or printf), priority
 * CREPE_TASK_PRIORITY (2).  A long function that never waits starves that
 * core's idle task, and the task watchdog then complains: wait with
 * vTaskDelay() in long loops.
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

#ifndef CREPE_IDF_UART
#if SOC_USB_SERIAL_JTAG_SUPPORTED
#define CREPE_IDF_UART (-1)
#else
#define CREPE_IDF_UART 0
#endif
#endif

#ifndef CREPE_TASK_STACK
#define CREPE_TASK_STACK 6144 /* called functions run on it */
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
/* ESP_LOGx output, a line per call: into a LOG frame (crepe_vlogf drops the
 * newline).  The colour codes of CONFIG_LOG_COLORS the shell shows as dots. */
static int log_vprintf(const char *fmt, va_list ap)
{
    crepe_vlogf(fmt, ap);
    return 0;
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
    esp_log_set_vprintf(log_vprintf);
#endif
}

static void crepe_task(void *arg)
{
    (void)arg;
    for (;;) {
        /* sleep until a byte comes (or 10 ms pass) instead of spinning */
        uint8_t b;
        if (peeked < 0 && read_byte(&b, pdMS_TO_TICKS(10)) == 1)
            peeked = b;
        crepe_poll();
    }
}

void crepe_start(uint32_t baud)
{
    crepe_begin(baud);
    if (xTaskCreate(crepe_task, "crepe", CREPE_TASK_STACK, NULL, CREPE_TASK_PRIORITY, NULL) != pdPASS)
        crepe_log("crepe: no memory for the crepe task", 35); /* the shell shows it if it listens */
}

#endif /* CREPE_ENABLED */
#endif
