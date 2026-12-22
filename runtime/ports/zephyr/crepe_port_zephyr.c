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
 * With crepe_start() a called function runs on a second thread
 * (CONFIG_CREPE_CALL_THREAD, CONFIG_CREPE_CALL_THREAD_STACK_SIZE; one
 * priority below the CREPE thread): the CREPE thread answers watches,
 * %repeat and traces meanwhile (docs/protocol.md 5.20).  A %repeat function
 * then runs beside a call: one that shares data, a bus or a peripheral with
 * the functions you call must guard it.
 *
 * printk() (CONFIG_PRINTK=y) and printf() go to the shell as LOG frames, a
 * line each (CREPE_LOG_REDIRECT; crepe_begin() installs the hooks).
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
#if CREPE_NET
#include "crepe_net.h"
#endif

#if CREPE_ENABLED
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/ring_buffer.h>
#include <string.h>
#if CREPE_LOG_REDIRECT
#include <zephyr/sys/libc-hooks.h>
#ifdef CONFIG_PRINTK
#include <zephyr/sys/printk-hooks.h>
#endif
#endif
#if CREPE_USB_RESET
#include <zephyr/sys/reboot.h>
#if defined(CONFIG_SOC_FAMILY_RPI_PICO)
#include <pico/bootrom.h>
#endif
#endif
/* nRF52 boards built for the Adafruit UF2 bootloader (the uf2 board
 * variants: nice!nano, Pro Micro nRF52840, Feather; the image after the
 * SoftDevice): GPREGRET 0x57 and a reset start its UF2 drive, as the
 * Adafruit nRF52 Arduino core's 1200 baud touch does.  Keyed on the UF2
 * output, which every such board in Zephyr turns on; a board without that
 * bootloader built with CONFIG_BUILD_OUTPUT_UF2 by hand would only restart
 * (nRF review L6). */
#if (defined(CONFIG_SOC_SERIES_NRF52) || defined(CONFIG_SOC_SERIES_NRF52X)) && defined(CONFIG_BUILD_OUTPUT_UF2)
#define CREPE_NRF_UF2 1
#include <soc.h>
static void crepe_nrf_uf2_boot(void)
{
    NRF_POWER->GPREGRET = 0x57u; /* DFU_MAGIC_UF2_RESET */
    NVIC_SystemReset();
}
#endif
#if defined(CONFIG_BOARD_ARDUINO_UNO_R4)
#include <zephyr/init.h>
#include <soc.h>
#endif

#if defined(CONFIG_CREPE_CRASH_DUMP)
#include <zephyr/fatal.h>
#include <zephyr/sys/reboot.h>
#if defined(CONFIG_CPU_CORTEX_M)
#include <cmsis_core.h>
#elif defined(CONFIG_XTENSA)
#include <xtensa_asm2_context.h> /* the exception frame (arch/xtensa/include) */
#include <xtensa/hal.h>          /* xthal_window_spill */
#elif defined(CONFIG_RISCV)
#include <soc/soc.h> /* SOC_IROM_LOW ... (hal_espressif) */
#endif
#if defined(CONFIG_SOC_FAMILY_RPI_PICO)
#include <pico/bootrom.h>
#endif
/* The crash report the shell reads by name after the board restarted
 * (core/src/crash.rs reads the same layout): little-endian words, the
 * magic written last, a CRC-32 over the words between magic and crc. */
#define CREPE_DUMP_MAGIC 0x31445243u /* "CRD1" */
#define CREPE_DUMP_STACK 64          /* words from the stack pointer */
#define CREPE_DUMP_BOOT_MS 5000u     /* a crash before this is a boot crash */
struct crepe_dump {
    uint32_t magic;
    uint32_t size;     /* sizeof(struct crepe_dump) */
    uint32_t build_id; /* the firmware that crashed */
    uint32_t reason;   /* origin << 16 | code: 1 = Zephyr's k_fatal reason
                        * (Cortex-M), 2 = EXCCAUSE (Xtensa), 3 = mcause
                        * (RISC-V), as the ESP-IDF port writes them */
    uint32_t regs[17]; /* Cortex-M: r0-r12, sp, lr, pc, xpsr (r4-r11: 0
                        * unless CONFIG_EXTRA_EXCEPTION_INFO); Xtensa: a2,
                        * a3 at 2, 3, sp, a0, pc; RISC-V: a0-a7, sp, ra,
                        * mepc, mstatus */
    uint32_t fault[4]; /* CFSR, HFSR, MMFAR, BFAR (0 on ARMv6-M); Xtensa:
                        * EXCCAUSE, EXCVADDR, -, Zephyr's reason + 1;
                        * RISC-V: mcause, mtval, -, Zephyr's reason + 1 */
    uint32_t stack_len;
    uint32_t stack[CREPE_DUMP_STACK]; /* Cortex-M: the stack from sp;
                        * Xtensa: the backtrace (call pcs); RISC-V: the
                        * stack's words that point into code */
    uint32_t crc;
};
__noinit struct crepe_dump crepe_dump;
extern const volatile uint32_t crepe_build_id;

static uint32_t crepe_crc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

static uint32_t crepe_dump_crc(const struct crepe_dump *d)
{
    return crepe_crc32((const uint8_t *)&d->size, (uint32_t)((uintptr_t)&d->crc - (uintptr_t)&d->size));
}

#if defined(CONFIG_CPU_CORTEX_M)
/* Where the crashed code's stack was, or 0.  The esf Zephyr hands the hook
 * is a copy on the interrupt stack (review #21 M1): a fault in thread mode
 * (Zephyr clears the copy's IPSR) stacked its frame at PSP, which is still
 * there in handler mode; checked against the copy's pc.  A nested fault's
 * frame is on MSP, known only with CONFIG_EXTRA_EXCEPTION_INFO. */
static uint32_t crepe_fault_frame(const struct arch_esf *esf)
{
    uint32_t f = 0;
#if defined(CONFIG_EXTRA_EXCEPTION_INFO)
    if (esf->basic.xpsr & 0x1FFu)
        f = esf->extra_info.msp;
    else
#endif
    if ((esf->basic.xpsr & 0x1FFu) == 0)
        f = __get_PSP();
    if (f < CREPE_RAM_START || f + 32u > CREPE_RAM_END || (f & 3u) != 0)
        return 0;
    if (((const uint32_t *)(uintptr_t)f)[6] != esf->basic.pc)
        return 0;
    return f;
}

/* The registers, fault status and stack of a Cortex-M fault */
static void crepe_dump_cpu(struct crepe_dump *d, unsigned int reason, const struct arch_esf *esf)
{
    uint32_t sp = 0;
    d->reason = (1u << 16) | (reason & 0xFFFFu);
    if (esf) {
        d->regs[0] = esf->basic.r0;
        d->regs[1] = esf->basic.r1;
        d->regs[2] = esf->basic.r2;
        d->regs[3] = esf->basic.r3;
        d->regs[12] = esf->basic.r12;
        d->regs[14] = esf->basic.lr;
        d->regs[15] = esf->basic.pc;
        d->regs[16] = esf->basic.xpsr;
        sp = crepe_fault_frame(esf);
        if (sp) {
            /* the stack before the exception: after the stacked frame (the
             * FP part too, when EXC_RETURN says it was stacked) and the
             * alignment word xPSR bit 9 says was added */
            /* the FP part is known from EXC_RETURN, which only the extra
             * info carries.  Without it (selecting it also turns on
             * Zephyr's printed stack traces, +8 KB on the UNO R4: re-check
             * L2) sp is 72 bytes low after an FP frame and the first 18
             * stack words are FP registers; the call scan still works */
            uint32_t frame = 32u;
#if defined(CONFIG_EXTRA_EXCEPTION_INFO) && defined(CONFIG_FPU) && defined(CONFIG_FPU_SHARING)
            if ((esf->extra_info.exc_return & (1u << 4)) == 0)
                frame += 72u;
#endif
            sp += frame + ((esf->basic.xpsr & (1u << 9)) ? 4u : 0u);
        }
        d->regs[13] = sp;
#if defined(CONFIG_EXTRA_EXCEPTION_INFO)
        if (esf->extra_info.callee) {
            const _callee_saved_t *c = esf->extra_info.callee;
            d->regs[4] = c->v1;
            d->regs[5] = c->v2;
            d->regs[6] = c->v3;
            d->regs[7] = c->v4;
            d->regs[8] = c->v5;
            d->regs[9] = c->v6;
            d->regs[10] = c->v7;
            d->regs[11] = c->v8;
        }
#endif
    }
#if defined(CONFIG_ARMV7_M_ARMV8_M_MAINLINE)
    d->fault[0] = SCB->CFSR;
    d->fault[1] = SCB->HFSR;
    d->fault[2] = SCB->MMFAR;
    d->fault[3] = SCB->BFAR;
#endif
    if (sp >= CREPE_RAM_START && sp < CREPE_RAM_END && (sp & 3u) == 0) {
        while (d->stack_len < CREPE_DUMP_STACK && sp + 4u <= CREPE_RAM_END) {
            d->stack[d->stack_len++] = *(const uint32_t *)(uintptr_t)sp;
            sp += 4u;
        }
    }
}
#elif defined(CONFIG_XTENSA)
/* Xtensa (Zephyr on the ESP32, ESP32-S3).  The esf points at a pointer to
 * the base save area: pc, a0, EXCCAUSE, EXCVADDR; the interrupted stack
 * starts above it.  The backtrace is read as Zephyr's own
 * (xtensa_backtrace.c): below each frame's sp the base save area holds
 * the caller's a0 and sp, once the register windows are spilled (Zephyr
 * does not spill on entry). */
static uint32_t crepe_xt_code(uint32_t a)
{
    /* a return address: the window increment in the top two bits */
    return (a & 0x3FFFFFFFu) | 0x40000000u;
}

static void crepe_dump_cpu(struct crepe_dump *d, unsigned int reason, const struct arch_esf *esf)
{
    const _xtensa_irq_bsa_t *bsa;
    uint32_t sp, next;
    d->reason = 2u << 16;
    d->fault[3] = reason + 1u; /* Zephyr's reason (review #26 L2) */
    /* esf itself may be wild: Zephyr passes an invalid one on too
     * (review #26 L1) */
    if (!esf || (uint32_t)(uintptr_t)esf < CREPE_RAM_START || (uint32_t)(uintptr_t)esf + 4u > CREPE_RAM_END ||
        ((uintptr_t)esf & 3u) != 0)
        return;
    bsa = *(const _xtensa_irq_bsa_t *const *)esf;
    if ((uint32_t)(uintptr_t)bsa < CREPE_RAM_START || (uint32_t)(uintptr_t)bsa + sizeof *bsa > CREPE_RAM_END)
        return;
    d->reason |= bsa->exccause & 0xFFFFu;
    d->fault[0] = bsa->exccause;
    d->fault[1] = bsa->excvaddr;
    d->regs[2] = bsa->a2;
    d->regs[3] = bsa->a3;
    d->regs[15] = bsa->pc;
    d->regs[14] = bsa->a0 ? crepe_xt_code(bsa->a0) : 0;
    sp = (uint32_t)(uintptr_t)bsa + sizeof *bsa;
    d->regs[1] = d->regs[13] = sp;
    xthal_window_spill();
    /* entries as ESP-IDF gives them: the call instruction (address - 3);
     * the first is a0's, which the shell shows as a0 */
    next = bsa->a0;
    while (next && d->stack_len < CREPE_DUMP_STACK && sp >= CREPE_RAM_START + 16u && sp <= CREPE_RAM_END &&
           (sp & 3u) == 0) {
        const uint32_t *save = (const uint32_t *)(uintptr_t)sp;
        uint32_t up = save[-3];
        d->stack[d->stack_len++] = crepe_xt_code(next) - 3u;
        next = save[-4];
        if (up <= sp)
            break; /* a caller's frame is above */
        sp = up;
    }
}
#elif defined(CONFIG_RISCV)
/* RISC-V (Zephyr on the ESP32-C3, C6, H2).  The esf is on the crashed
 * code's stack, which goes on above it (with CONFIG_USERSPACE it keeps
 * sp); mcause and mtval are still the exception's.  The stack's words
 * that point into code (the return addresses among them, which the shell
 * picks by the call before each), as the ESP-IDF port keeps them. */
static void crepe_dump_cpu(struct crepe_dump *d, unsigned int reason, const struct arch_esf *esf)
{
    uint32_t mcause, mtval, sp, w;
    __asm__ volatile("csrr %0, mcause" : "=r"(mcause));
    __asm__ volatile("csrr %0, mtval" : "=r"(mtval));
    d->reason = (3u << 16) | (mcause & 0xFFFFu);
    d->fault[0] = mcause;
    d->fault[1] = mtval;
    d->fault[3] = reason + 1u; /* Zephyr's reason (review #26 L2) */
    if (!esf)
        return;
    d->regs[0] = esf->a0;
    d->regs[1] = esf->a1;
    d->regs[2] = esf->a2;
    d->regs[3] = esf->a3;
    d->regs[4] = esf->a4;
    d->regs[5] = esf->a5;
#if !defined(CONFIG_RISCV_ISA_RV32E)
    d->regs[6] = esf->a6;
    d->regs[7] = esf->a7;
#endif
    d->regs[14] = esf->ra;
    d->regs[15] = esf->mepc;
    d->regs[16] = esf->mstatus;
#if defined(CONFIG_USERSPACE)
    sp = esf->sp;
#else
    sp = (uint32_t)(uintptr_t)esf + sizeof *esf;
#endif
    d->regs[13] = sp;
    /* a few KB of stack, stopping at the end of RAM */
    for (uint32_t k = 0; k < 1024u && d->stack_len < CREPE_DUMP_STACK; k++, sp += 4u) {
        if (sp < CREPE_RAM_START || sp + 4u > CREPE_RAM_END || (sp & 3u) != 0)
            break;
        w = *(const uint32_t *)(uintptr_t)sp;
        if ((w & 1u) == 0 && ((w >= SOC_IROM_LOW && w < SOC_IROM_HIGH) || (w >= SOC_IRAM_LOW && w < SOC_IRAM_HIGH)))
            d->stack[d->stack_len++] = w;
    }
}
#endif

/* A crash at every boot: stop where the board can be reflashed.  Halting
 * with USB attached leaves the PC's port open on a device that never
 * answers, and a program holding it can hang until RESET (user test,
 * Windows; re-check L1): boards with a bootloader the runtime can enter go
 * there instead (the port goes away, F5 uploads without a button; the
 * bootloader may overwrite the kept report). */
static void crepe_crash_stop(unsigned int reason)
{
#if defined(CONFIG_SOC_FAMILY_RPI_PICO)
    reset_usb_boot(0, 0);
#elif defined(CONFIG_BOARD_ARDUINO_UNO_R4)
    R_SYSTEM->PRCR = 0xA502u; /* the DFU bootloader, as the 1200 touch does */
    *(volatile uint32_t *)&R_SYSTEM->VBTBKR[0] = 0x07738135u;
    R_SYSTEM->PRCR = 0xA500u;
    NVIC_SystemReset();
#elif defined(CREPE_NRF_UF2)
    crepe_nrf_uf2_boot();
#endif
    k_fatal_halt(reason);
}

/* Zephyr's fatal error hook (weak in the kernel): the report, then a restart
 * so the shell can connect and show it */
void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
    struct crepe_dump *d = &crepe_dump;
    uint32_t i;
    /* a crash soon after boot while this firmware's report is still
     * unread: a crash at every boot, which would restart without end
     * (review #21 M2); keep the first report and stop, so the board can be
     * reflashed.  A later crash replaces an unread report and restarts:
     * a board used without the shell keeps running (re-check M1) */
    if (k_uptime_get_32() < CREPE_DUMP_BOOT_MS && d->magic == CREPE_DUMP_MAGIC && d->size == sizeof *d &&
        d->build_id == crepe_build_id && d->crc == crepe_dump_crc(d)) {
        crepe_crash_stop(reason);
    }
    d->magic = 0;
    d->size = sizeof *d;
    d->build_id = crepe_build_id;
    for (i = 0; i < 17; i++)
        d->regs[i] = 0;
    for (i = 0; i < 4; i++)
        d->fault[i] = 0;
    for (i = 0; i < CREPE_DUMP_STACK; i++)
        d->stack[i] = 0;
    d->stack_len = 0;
    crepe_dump_cpu(d, reason, esf);
    d->crc = crepe_dump_crc(d);
    d->magic = CREPE_DUMP_MAGIC;
#ifdef CONFIG_REBOOT
    sys_reboot(SYS_REBOOT_COLD);
#else
    k_fatal_halt(reason);
#endif
}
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
    {
        uint32_t dtr = 0;
        int got = uart_line_ctrl_get(link, UART_LINE_CTRL_DTR, &dtr) == 0;
        /* the touch closes the port at 1200 baud (DTR off), as the Arduino
         * core asks: a terminal that opens the port at 1200 keeps DTR on
         * and is not sent to the bootloader (review #20 L2) */
        if (baud == 1200 && got && dtr)
            baud = 0;
#if CREPE_NET
        /* the PC closed the port (DTR on, then off): the serial session
         * ends, a BLE or TCP connect needs no take (user request) */
        static uint8_t dtr_seen;
        if (got && dtr) {
            dtr_seen = 1;
            crepe_serial_closed = 0; /* opened again before the tick saw it (review L1) */
        } else if (got && dtr_seen) {
            dtr_seen = 0;
            crepe_serial_closed = 1;
        }
#endif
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
#elif defined(CREPE_NRF_UF2)
        /* 1200 baud: the Adafruit bootloader's UF2 drive (NICENANO ...) */
        if (baud == 1200)
            crepe_nrf_uf2_boot();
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

#if CREPE_LOG_REDIRECT
/* printk() and printf(): a character at a time, a LOG frame per line (or
 * per CREPE_LOG_LINE - 1 bytes).  Shared by every thread: the line is taken
 * under a spinlock and sent outside it. */
static char out_line[CREPE_LOG_LINE];
static uint16_t out_n;
static struct k_spinlock out_lock;

static int out_char(int c)
{
    char copy[CREPE_LOG_LINE];
    uint16_t n = 0;
    k_spinlock_key_t k = k_spin_lock(&out_lock);
    if (c != '\r') {
        if (c != '\n')
            out_line[out_n++] = (char)c;
        if (c == '\n' || out_n >= sizeof out_line - 1) {
            n = out_n;
            memcpy(copy, out_line, n);
            out_n = 0;
        }
    }
    k_spin_unlock(&out_lock, k);
    if (n)
        crepe_log(copy, n);
    return c;
}
#endif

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
#if CREPE_LOG_REDIRECT
    /* last, and only on a link that is there: printk from an interrupt
     * reaches crepe_log too, which queues it (CREPE_TXQ; the TX lock skips
     * its mutex in an ISR) */
#ifdef CONFIG_PRINTK
    __printk_hook_install(out_char);
#endif
    __stdout_hook_install(out_char);
#endif
}

static K_THREAD_STACK_DEFINE(crepe_stack, CONFIG_CREPE_THREAD_STACK_SIZE);
static struct k_thread crepe_thread;

#if CREPE_CALL_TASK
/* calls on a thread of their own (crepe_core.c) */
static K_THREAD_STACK_DEFINE(call_stack, CONFIG_CREPE_CALL_THREAD_STACK_SIZE);
static struct k_thread call_thread;
static K_SEM_DEFINE(call_sem, 0, 1);

void crepe_port_call_kick(void) { k_sem_give(&call_sem); }
void crepe_port_call_done(void) { k_sem_give(&rx_sem); } /* the answer goes out at once */
uint8_t crepe_port_in_call_task(void) { return k_current_get() == &call_thread; }

static void call_main(void *a, void *b, void *c)
{
    (void)a;
    (void)b;
    (void)c;
    for (;;) {
        k_sem_take(&call_sem, K_FOREVER);
        crepe_call_work();
    }
}
#endif

/* crepe_ble_zephyr.c: a PC wrote, connected or went - and is this the
 * crepe thread (the one that may send to the network, with the call
 * thread) */
void crepe_port_zephyr_wake(void) { k_sem_give(&rx_sem); }
#if CREPE_NET
int crepe_net_zephyr_wait_ms(void); /* crepe_ble_zephyr.c */
#endif
int crepe_port_zephyr_is_poller(void) { return k_current_get() == &crepe_thread; }

static void crepe_main(void *a, void *b, void *c)
{
    (void)a;
    (void)b;
    (void)c;
    for (;;) {
        /* sleep until a byte comes (or 10 ms pass; 1 ms with a TCP
         * connection) instead of spinning */
#if CREPE_NET
        k_sem_take(&rx_sem, K_MSEC(crepe_net_zephyr_wait_ms()));
#else
        k_sem_take(&rx_sem, K_MSEC(10));
#endif
        crepe_poll();
    }
}

void crepe_start(uint32_t baud)
{
    if (started)
        return;
    started = 1;
#if CREPE_CALL_TASK
    /* one priority below the CREPE thread: it answers whatever the call
     * does, time slicing or not (review A-L3) */
    k_thread_create(&call_thread, call_stack, K_THREAD_STACK_SIZEOF(call_stack), call_main, NULL, NULL, NULL,
                    CONFIG_CREPE_THREAD_PRIORITY + 1, 0, K_NO_WAIT);
    k_thread_name_set(&call_thread, "crepe_call");
    crepe_call_async = 1; /* before the boot HELLO (crepe_begin) says the features */
#endif
    crepe_begin(baud);
    k_thread_create(&crepe_thread, crepe_stack, K_THREAD_STACK_SIZEOF(crepe_stack), crepe_main, NULL, NULL,
                    NULL, CONFIG_CREPE_THREAD_PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(&crepe_thread, "crepe");
}

#endif /* CREPE_ENABLED */
#endif
