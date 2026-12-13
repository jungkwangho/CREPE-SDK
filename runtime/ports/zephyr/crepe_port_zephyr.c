/* crepe_port_zephyr.c - Zephyr port (the module of runtime/zephyr).
 *
 * The link to the PC is a UART device of the devicetree:
 *   chosen crepe,uart       when the board or an overlay names one
 *   chosen zephyr,console   otherwise (then turn the console off in
 *                           prj.conf: CONFIG_CONSOLE=n, CONFIG_LOG=n)
 * Any UART driver with the interrupt API will do: a chip's UART, the
 * USB Serial/JTAG of the ESP32-C3/-S3, a USB CDC ACM UART.
 *
 * main():
 *     #include <crepe.h>
 *     int main(void) { crepe_start(115200); ... }
 * crepe_start() opens the link and runs crepe_poll() in a thread of its own
 * (CONFIG_CREPE_THREAD_STACK_SIZE, CONFIG_CREPE_THREAD_PRIORITY); main()
 * can return or go on with its own work, and any thread may call
 * crepe_log() (whole frames are sent under a mutex: CREPE_TX_LOCK).  Or
 * call crepe_begin(115200) and then crepe_poll() often from your own loop.
 *
 * Received bytes go from the UART interrupt into a ring buffer
 * (CONFIG_CREPE_RX_BUFFER_SIZE): none are lost while a called function runs.
 *
 * Over USB CDC ACM the PC resets the board by setting the line coding to
 * CREPE_RESET_BAUD (1800): a timer sees it and reboots, even while a called
 * function never returns (HELLO says USB_RESET).  Over a UART the PC resets
 * the board as its USB-serial chip allows (DTR/RTS), or the RESET button.
 */
#if defined(__ZEPHYR__) && defined(CONFIG_CREPE) && !defined(CREPE_PORT_HOST)
#include "crepe.h"

#if CREPE_ENABLED
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/ring_buffer.h>
#if CREPE_USB_RESET
#include <zephyr/sys/reboot.h>
#if defined(CONFIG_SOC_FAMILY_RPI_PICO)
#include <pico/bootrom.h>
#endif
#endif
#if defined(CONFIG_BOARD_ARDUINO_UNO_R4)
#include <zephyr/init.h>
#include <soc.h>
#endif

#if defined(CONFIG_BOARD_ARDUINO_UNO_R4) && (defined(CONFIG_USB_DEVICE_STACK_NEXT) || defined(CONFIG_USB_DEVICE_STACK))
/* Arduino UNO R4: the RA4M1 runs at 5 V, so its USB transceiver needs the
 * chip's own 3.3 V regulator (USBMC.VDCEN), which Zephyr's USB driver
 * leaves off: no USB device appears without it (user test, UNO R4 Minima;
 * the Arduino core sets it the same way).  The module is started first: a
 * write to a stopped module is lost, as when the application enables USB
 * itself later in main() (review #20 L3). */
static int crepe_r4_usb_regulator(void)
{
    R_BSP_MODULE_START(FSP_IP_USBFS, 0);
    R_USB_FS0->USBMC_b.VDCEN = 1;
    return 0;
}
SYS_INIT(crepe_r4_usb_regulator, APPLICATION, 99);
#endif

#if DT_HAS_CHOSEN(crepe_uart)
#define CREPE_UART_NODE DT_CHOSEN(crepe_uart)
#elif DT_HAS_CHOSEN(zephyr_console)
#define CREPE_UART_NODE DT_CHOSEN(zephyr_console)
#else
#error "CREPE: no link to the PC: name a UART in the devicetree (chosen { crepe,uart = &uart0; };)"
#endif

static const struct device *const link = DEVICE_DT_GET(CREPE_UART_NODE);

/* USB CDC ACM drops what does not fit its TX buffer when the sender does not
 * wait (review #12 M1): frames go out through the interrupt API there, and
 * the thread waits as long as they move */
#define CREPE_LINK_CDC DT_NODE_HAS_COMPAT(CREPE_UART_NODE, zephyr_cdc_acm_uart)

#if CREPE_USB_RESET && DT_NODE_HAS_COMPAT(CREPE_UART_NODE, zephyr_cdc_acm_uart)
/* held for three checks (40-60 ms), as the Arduino ports do (review #10 M1);
 * a timer runs from the clock interrupt: a called function that never
 * returns does not stop it, and the USB stack's thread (cooperative) keeps
 * taking the PC's SET_LINE_CODING */
static void reset_check(struct k_timer *t)
{
    static uint8_t held;
    uint32_t baud = 0;
    (void)t;
    /* the line coding the PC last set: uart_config_get() (runtime
     * configuration, on by default) - uart_line_ctrl_get() needs
     * CONFIG_UART_LINE_CTRL and refused (-ENOTSUP) without it (user test) */
#ifdef CONFIG_UART_USE_RUNTIME_CONFIGURE
    struct uart_config c;
    if (uart_config_get(link, &c) == 0)
        baud = c.baudrate;
#else /* CONFIG_UART_LINE_CTRL (crepe_config.h: CREPE_USB_RESET needs one) */
    uart_line_ctrl_get(link, UART_LINE_CTRL_BAUD_RATE, &baud);
#endif
#ifdef CONFIG_UART_LINE_CTRL
    /* the touch closes the port at 1200 baud (DTR off), as the Arduino core
     * asks: a terminal that opens the port at 1200 keeps DTR on and is not
     * sent to the bootloader (review #20 L2) */
    if (baud == 1200) {
        uint32_t dtr = 0;
        if (uart_line_ctrl_get(link, UART_LINE_CTRL_DTR, &dtr) == 0 && dtr)
            baud = 0;
    }
#endif
    if (baud != CREPE_RESET_BAUD && baud != 1200) {
        held = 0;
    } else if (++held >= 3) {
#if defined(CONFIG_SOC_FAMILY_RPI_PICO)
        /* 1200 baud: the ROM's USB boot (the RPI-RP2 drive), as the
         * Arduino-Pico core and picotool expect - uploads need no button */
        if (baud == 1200)
            reset_usb_boot(0, 0);
#elif defined(CONFIG_BOARD_ARDUINO_UNO_R4)
        /* 1200 baud: the board's DFU bootloader (the Arduino core's
         * double-tap word in VBTBKR[0], then a reset), which keeps the
         * image at 0x4000: dfu-util uploads need no button */
        if (baud == 1200) {
            R_SYSTEM->PRCR = 0xA502u; /* PRC1: the backup registers */
            *(volatile uint32_t *)&R_SYSTEM->VBTBKR[0] = 0x07738135u;
            R_SYSTEM->PRCR = 0xA500u;
            NVIC_SystemReset();
        }
#endif
        if (baud == CREPE_RESET_BAUD)
            sys_reboot(SYS_REBOOT_COLD);
    }
}
static K_TIMER_DEFINE(reset_timer, reset_check, NULL);

static void usb_reset_start(void)
{
    k_timer_start(&reset_timer, K_MSEC(20), K_MSEC(20));
    crepe_usb_reset_on = 1;
}
#else
static void usb_reset_start(void) {}
#endif

RING_BUF_DECLARE(rx_ring, CONFIG_CREPE_RX_BUFFER_SIZE);
static K_SEM_DEFINE(rx_sem, 0, 1);
static K_MUTEX_DEFINE(tx_mutex);

/* a frame is written in one piece at its end (COBS adds 2 bytes per 254,
 * plus the delimiter) */
static uint8_t tx[CREPE_FRAME_MAX + 16];
static uint16_t tx_n;
static uint8_t started;

void crepe_tx_lock(void)
{
    if (!k_is_in_isr())
        k_mutex_lock(&tx_mutex, K_FOREVER);
}

void crepe_tx_unlock(void)
{
    if (!k_is_in_isr())
        k_mutex_unlock(&tx_mutex);
}

#if CREPE_LINK_CDC
static volatile uint16_t tx_pos, tx_len;
static K_SEM_DEFINE(tx_done, 0, 1);
#endif

static void link_isr(const struct device *dev, void *user)
{
    (void)user;
    /* once per interrupt (void in Zephyr 4.5, int before: not tested) */
    uart_irq_update(dev);
    while (uart_irq_rx_ready(dev) > 0) {
        uint8_t buf[32];
        int n = uart_fifo_read(dev, buf, sizeof buf);
        if (n <= 0)
            break;
        /* a full buffer drops the rest: the PC sends the request again */
        ring_buf_put(&rx_ring, buf, (uint32_t)n);
        k_sem_give(&rx_sem);
    }
#if CREPE_LINK_CDC
    if (tx_pos < tx_len && uart_irq_tx_ready(dev) > 0) {
        int n = uart_fifo_fill(dev, &tx[tx_pos], tx_len - tx_pos);
        if (n > 0)
            tx_pos += (uint16_t)n;
    }
    /* tx_len 0: no frame (an RX interrupt between frames) */
    if (tx_len != 0 && tx_pos >= tx_len) {
        uart_irq_tx_disable(dev);
        k_sem_give(&tx_done);
    }
#endif
}

int16_t crepe_port_getc(void)
{
    uint8_t b;
    return ring_buf_get(&rx_ring, &b, 1) == 1 ? b : -1;
}

void crepe_port_flush(void)
{
#if CREPE_LINK_CDC
    if (tx_n == 0)
        return;
    tx_pos = 0; /* tx_len is 0 here: the interrupt leaves the frame alone */
    k_sem_reset(&tx_done);
    tx_len = tx_n;
    uart_irq_tx_enable(link);
    /* as long as the frame moves; 100 ms without progress (no PC reading
     * the port) gives it up, so crepe_log() callers never hang */
    for (;;) {
        uint16_t before = tx_pos;
        if (k_sem_take(&tx_done, K_MSEC(100)) == 0)
            break;
        if (tx_pos == before) {
            uart_irq_tx_disable(link);
            break;
        }
    }
    tx_len = 0;
#else
    for (uint16_t i = 0; i < tx_n; i++)
        uart_poll_out(link, tx[i]);
#endif
    tx_n = 0;
}

void crepe_port_putc(uint8_t b)
{
    if (tx_n >= sizeof tx)
        crepe_port_flush();
    tx[tx_n++] = b;
}

uint32_t crepe_micros(void)
{
#ifdef CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER
    return (uint32_t)k_cyc_to_us_floor64(k_cycle_get_64());
#else
    return (uint32_t)k_ticks_to_us_floor64((uint64_t)k_uptime_ticks());
#endif
}

void crepe_begin(uint32_t baud)
{
    if (!device_is_ready(link))
        return; /* nothing to answer on: the shell finds no board */
#ifdef CONFIG_UART_USE_RUNTIME_CONFIGURE
    struct uart_config c;
    if (baud && uart_config_get(link, &c) == 0 && c.baudrate != baud) {
        c.baudrate = baud;
        uart_configure(link, &c); /* USB serial has no line speed: refused, fine */
    }
#else
    (void)baud;
#endif
    uart_irq_rx_disable(link);
    uart_irq_tx_disable(link);
    uart_irq_callback_user_data_set(link, link_isr, NULL);
    /* what came before the shell (the boot's output echoed back, noise) */
    uint8_t junk;
    while (uart_poll_in(link, &junk) == 0) {
    }
    uart_irq_rx_enable(link);
    usb_reset_start(); /* before the boot HELLO, which says so */
    crepe_init();
}

static K_THREAD_STACK_DEFINE(crepe_stack, CONFIG_CREPE_THREAD_STACK_SIZE);
static struct k_thread crepe_thread;

static void crepe_main(void *a, void *b, void *c)
{
    (void)a;
    (void)b;
    (void)c;
    for (;;) {
        /* sleep until a byte comes (or 10 ms pass) instead of spinning */
        k_sem_take(&rx_sem, K_MSEC(10));
        crepe_poll();
    }
}

void crepe_start(uint32_t baud)
{
    if (started)
        return;
    started = 1;
    crepe_begin(baud);
    k_thread_create(&crepe_thread, crepe_stack, K_THREAD_STACK_SIZEOF(crepe_stack), crepe_main, NULL, NULL,
                    NULL, CONFIG_CREPE_THREAD_PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(&crepe_thread, "crepe");
}

#endif /* CREPE_ENABLED */
#endif
