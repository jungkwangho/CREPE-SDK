/* SPDX-License-Identifier: MPL-2.0 */
/*
 * The crash report on Arduino Cortex-M boards: the RP2040 with the
 * Arduino-Pico core, the UNO R4, the Adafruit nRF52 core (FreeRTOS: a
 * fault in a task stacks on its PSP) (CREPE_CRASH_CORTEXM in
 * crepe_config.h).  A hard fault saves the registers, the fault status and
 * the top of the stack in RAM the startup code leaves alone, then restarts
 * the board; the shell reads crepe_dump by name (with the ELF) when it
 * connects next and shows where and why it stopped.  The record is the one
 * the Zephyr port writes (core/src/crash.rs), origin 4: the code is the
 * exception number (3: a hard fault; the configurable faults escalate to it
 * unless the application enables them).
 *
 * The core's own handler is replaced: HardFault_Handler is weak on the
 * UNO R4 Minima (FSP) and isr_hardfault on the Arduino-Pico core.  The
 * UNO R4 WiFi defines its own (cm_backtrace, BACKTRACE_SUPPORT) and the
 * Mbed RP2040 core too: no report there.  -DCREPE_NO_CRASH_DUMP: off.
 *
 * On the UNO R4 the bootloader runs at every reset and uses the RAM from
 * 0x20000000 to 0x200029d0 (its stack top in dfu_minima.hex), where
 * .noinit lies: the record is also copied to the VBATT backup registers
 * (VBTBKR, 512 bytes, kept over a reset; the bootloader uses only its
 * first word, the double-tap magic) and copied back at every start (user
 * test: the board restarted with no report).  The copy stays until the
 * shell has cleared the record (review #31 M1: a second reset before the
 * shell connects would lose it).
 *
 * On the nRF52 the Adafruit bootloader runs at every reset too and uses
 * the RAM after the SoftDevice's (0x20006000 on: board test, the record
 * after .data came back zeroed).  The record lies at a fixed address in
 * the SoftDevice's RAM instead, below the application RAM of the nRF52840
 * and nRF52833 linker scripts (0x20006000; the nRF52832's starts at
 * 0x20003600: no report there), which nothing uses while Bluefruit is not
 * started (board test: kept over a reset).  With Bluefruit the SoftDevice
 * may take it at the next start and the report is lost (or, if a record
 * survives there, it is shown and its magic cleared in the SoftDevice's
 * RAM).  A stay in the bootloader's UF2 or DFU mode starts the SoftDevice
 * too, so a boot-time crash loop that stopped in the UF2 drive (GPREGRET
 * 0x57) probably loses its report (not tested).
 * So in a build with CREPE's BLE link (CREPE_NET_BLE) the record is copied
 * into the application's RAM before setup(), and the shell reads the copy:
 * the fault writes at the fixed address, whatever the SoftDevice had there
 * (the board restarts anyway).  The copy lives until the next restart.
 * The core's own HardFault_Handler is strong in utility/debug.cpp, which a
 * sketch links with dbgMemInfo() or CFG_DEBUG (board test: "multiple
 * definition"): CREPE takes the bus, usage and memory faults instead,
 * enabled at start (a bad pointer, an undefined instruction, an unaligned
 * multiple load); a fault the CPU escalates to a hard fault still goes
 * to the core's handler, which restarts without a report: one in a handler
 * at priority 0 (the SoftDevice's top levels once Bluefruit runs, another
 * fault handler), with PRIMASK or FAULTMASK set, or before this file's
 * constructor ran (a sketch's static constructors may run earlier).  A bad
 * write usually arrives late, through the write buffer: an imprecise bus
 * fault, its pc past the store and no BFAR.
 */
#include "crepe.h"

#if CREPE_ENABLED && defined(CREPE_CRASH_CORTEXM)
#include <stdint.h>
#if defined(CREPE_PORT_RP2040)
#include <pico/bootrom.h>
#define CREPE_NOINIT __attribute__((section(".uninitialized_data.crepe_dump")))
#elif defined(CREPE_PORT_NRF52)
#include <nrf.h>
#define CREPE_DUMP_AT 0x20005C00 /* in the SoftDevice's RAM, below 0x20006000 */
#define CREPE_STR_(x) #x
#define CREPE_STR(x) CREPE_STR_(x)
#else
#include "bsp_api.h"
#define CREPE_NOINIT __attribute__((section(".noinit.crepe_dump")))
#endif

#define CREPE_DUMP_MAGIC 0x31445243u /* "CRD1" */
#define CREPE_DUMP_STACK 64
#define CREPE_DUMP_BOOT_MS 5000u
struct crepe_dump {
    uint32_t magic;
    uint32_t size;
    uint32_t build_id;
    uint32_t reason;   /* 4 << 16 | the exception number */
    uint32_t regs[17]; /* r0-r12, sp, lr, pc, xpsr */
    uint32_t fault[4]; /* CFSR, HFSR, MMFAR, BFAR (0 on ARMv6-M) */
    uint32_t stack_len;
    uint32_t stack[CREPE_DUMP_STACK];
    uint32_t crc;
};
#if defined(CREPE_PORT_NRF52) && CREPE_NET && CREPE_NET_BLE
#define CREPE_DUMP_COPY 1
_Static_assert(CREPE_DUMP_AT + sizeof(struct crepe_dump) <= 0x20006000u, "below the application RAM of the nRF52840/52833 linker scripts");
struct crepe_dump crepe_dump; /* what the shell reads */
#elif defined(CREPE_PORT_NRF52)
/* an absolute symbol the shell finds by name, as the others */
_Static_assert(sizeof(struct crepe_dump) == 364u, "the .size below");
_Static_assert(CREPE_DUMP_AT + 364u <= 0x20006000u, "below the application RAM of the nRF52840/52833 linker scripts");
__asm__(".global crepe_dump\n.type crepe_dump, %object\n.set crepe_dump, " CREPE_STR(CREPE_DUMP_AT) "\n.size crepe_dump, 364\n");
extern struct crepe_dump crepe_dump;
#else
CREPE_NOINIT struct crepe_dump crepe_dump;
#endif
extern const volatile uint32_t crepe_build_id;
unsigned long millis(void);

static uint32_t crepe_dump_crc(const struct crepe_dump *d)
{
    const uint8_t *p = (const uint8_t *)&d->size;
    uint32_t n = (uint32_t)((uintptr_t)&d->crc - (uintptr_t)&d->size), c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

#if defined(CREPE_PORT_RENESAS)
/* the copy in VBTBKR, after the bootloader's double-tap word */
#define CREPE_VBT_OFFSET 16u
_Static_assert(CREPE_VBT_OFFSET + sizeof(struct crepe_dump) <= 512u, "the record fits in VBTBKR");
static volatile uint8_t *crepe_vbt(void)
{
    return &R_SYSTEM->VBTBKR[CREPE_VBT_OFFSET];
}

static void crepe_vbt_copy(volatile uint8_t *to, const volatile uint8_t *from, uint32_t n)
{
    R_SYSTEM->PRCR = 0xA502u; /* PRC1: VBTBKR writable */
    while (n--)
        *to++ = *from++;
    R_SYSTEM->PRCR = 0xA500u;
}

static void crepe_vbt_clear(void)
{
    static const uint8_t zero[4] = {0, 0, 0, 0};
    crepe_vbt_copy(crepe_vbt(), zero, 4u);
}

static uint8_t crepe_vbt_loaded;

/* Before setup(): a record the fault left in VBTBKR goes back to
 * crepe_dump, where the shell reads it; a damaged copy is cleared */
__attribute__((constructor)) static void crepe_dump_restore(void)
{
    struct crepe_dump *d = &crepe_dump;
    uint8_t *p = (uint8_t *)d;
    const volatile uint8_t *v = crepe_vbt();
    uint32_t i;
    if (v[0] != (CREPE_DUMP_MAGIC & 0xFFu) || v[1] != ((CREPE_DUMP_MAGIC >> 8) & 0xFFu) ||
        v[2] != ((CREPE_DUMP_MAGIC >> 16) & 0xFFu) || v[3] != (CREPE_DUMP_MAGIC >> 24))
        return;
    for (i = 0; i < sizeof *d; i++)
        p[i] = v[i];
    if (d->size != sizeof *d || d->crc != crepe_dump_crc(d)) {
        d->magic = 0;
        crepe_vbt_clear();
        return;
    }
    crepe_vbt_loaded = 1;
}

/* From crepe_poll(): the shell cleared the record after showing it (or
 * found it from another build): the copy goes too */
void crepe_r4_crash_poll(void)
{
    if (crepe_vbt_loaded && crepe_dump.magic != CREPE_DUMP_MAGIC) {
        crepe_vbt_loaded = 0;
        crepe_vbt_clear();
    }
}
#endif

#if defined(CREPE_DUMP_COPY)
/* before setup(), while the SoftDevice is still off */
__attribute__((constructor)) static void crepe_dump_take(void)
{
    struct crepe_dump *at = (struct crepe_dump *)CREPE_DUMP_AT;
    if (at->magic == CREPE_DUMP_MAGIC && at->size == sizeof *at && at->crc == crepe_dump_crc(at))
        crepe_dump = *at;
    at->magic = 0;
}
#endif

static int crepe_in_ram(uint32_t a, uint32_t n)
{
    return a >= CREPE_RAM_START && a + n <= CREPE_RAM_END && (a & 3u) == 0;
}

__attribute__((noreturn)) static void crepe_reset(void)
{
    __asm__ volatile("dsb" ::: "memory");
    *(volatile uint32_t *)0xE000ED0Cu = 0x05FA0004u; /* AIRCR: SYSRESETREQ */
    __asm__ volatile("dsb" ::: "memory");
    for (;;) {
    }
}

/* A crash at every boot: stop where the board can be reflashed (the
 * Zephyr port does the same): the bootloader, which F5 uploads to */
static void crepe_crash_stop(void)
{
#if defined(CREPE_PORT_RP2040)
    reset_usb_boot(0, 0);
#elif defined(CREPE_PORT_NRF52)
    NRF_POWER->GPREGRET = 0x57u; /* the Adafruit bootloader's UF2 drive */
    crepe_reset();
#else
    R_SYSTEM->PRCR = 0xA502u; /* the DFU bootloader, as the 1200 touch does */
    *(volatile uint32_t *)&R_SYSTEM->VBTBKR[0] = 0x07738135u;
    R_SYSTEM->PRCR = 0xA500u;
    crepe_reset();
#endif
}

/* frame: what the CPU stacked (r0-r3, r12, lr, pc, xpsr); callee: r8-r11,
 * r4-r7 as the entry below pushed them */
__attribute__((used, noreturn)) void crepe_cortexm_fault(const uint32_t *frame, uint32_t exc_return,
                                                         const uint32_t *callee)
{
    struct crepe_dump *d = &crepe_dump;
    uint32_t i, ipsr, sp = 0;
#if defined(CREPE_PORT_NRF52)
    /* the SoftDevice's watch on its RAM and registers: off, or the writes
     * below are a fault of their own */
    NRF_MWU->INTENCLR = 0xFFFFFFFFu;
    NRF_MWU->NMIENCLR = 0xFFFFFFFFu;
    NRF_MWU->REGIONENCLR = 0xFFFFFFFFu;
#endif
    if (millis() < CREPE_DUMP_BOOT_MS && d->magic == CREPE_DUMP_MAGIC && d->size == sizeof *d &&
        d->build_id == crepe_build_id && d->crc == crepe_dump_crc(d))
        crepe_crash_stop();
#if defined(CREPE_DUMP_COPY)
    d = (struct crepe_dump *)CREPE_DUMP_AT;
#endif
    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    d->magic = 0;
    d->size = sizeof *d;
    d->build_id = crepe_build_id;
    d->reason = (4u << 16) | (ipsr & 0x1FFu);
    for (i = 0; i < 4; i++) {
        d->regs[4 + i] = callee[4 + i];
        d->regs[8 + i] = callee[i];
        d->fault[i] = 0;
    }
    d->regs[13] = 0;
    d->stack_len = 0;
    if (crepe_in_ram((uint32_t)(uintptr_t)frame, 32u)) {
        for (i = 0; i < 4; i++)
            d->regs[i] = frame[i];
        d->regs[12] = frame[4];
        d->regs[14] = frame[5];
        d->regs[15] = frame[6];
        d->regs[16] = frame[7];
        /* the stack before the exception: after the frame, its FP part
         * (EXC_RETURN bit 4 clear) and the alignment word (xPSR bit 9) */
        sp = (uint32_t)(uintptr_t)frame + 32u + ((exc_return & (1u << 4)) ? 0u : 72u) +
             ((frame[7] & (1u << 9)) ? 4u : 0u);
        d->regs[13] = sp;
        while (d->stack_len < CREPE_DUMP_STACK && crepe_in_ram(sp, 4u)) {
            d->stack[d->stack_len++] = *(const uint32_t *)(uintptr_t)sp;
            sp += 4u;
        }
    } else {
        for (i = 0; i < 4; i++)
            d->regs[i] = 0;
        d->regs[12] = d->regs[14] = d->regs[15] = d->regs[16] = 0;
    }
    for (i = d->stack_len; i < CREPE_DUMP_STACK; i++)
        d->stack[i] = 0;
#if defined(__ARM_ARCH_7M__) || defined(__ARM_ARCH_7EM__) || defined(__ARM_ARCH_8M_MAIN__)
    d->fault[0] = *(volatile uint32_t *)0xE000ED28u; /* CFSR */
    d->fault[1] = *(volatile uint32_t *)0xE000ED2Cu; /* HFSR */
    d->fault[2] = *(volatile uint32_t *)0xE000ED34u; /* MMFAR */
    d->fault[3] = *(volatile uint32_t *)0xE000ED38u; /* BFAR */
#endif
    d->crc = crepe_dump_crc(d);
    d->magic = CREPE_DUMP_MAGIC;
#if defined(CREPE_PORT_RENESAS)
    crepe_vbt_copy(crepe_vbt(), (const volatile uint8_t *)d, sizeof *d);
#endif
    crepe_reset();
}

/* The entry: the frame from the stack EXC_RETURN names, r4-r11 pushed
 * (ARMv6-M: through the low registers) */
#if defined(CREPE_PORT_RP2040)
#define CREPE_HARDFAULT isr_hardfault
#elif defined(CREPE_PORT_NRF52)
#define CREPE_HARDFAULT crepe_fault_entry
#else
#define CREPE_HARDFAULT HardFault_Handler
#endif
__attribute__((naked)) void CREPE_HARDFAULT(void)
{
    __asm__ volatile(
        "movs r0, #4          \n"
        "mov r1, lr           \n"
        "tst r0, r1           \n"
        "beq 1f               \n"
        "mrs r0, psp          \n"
        "b 2f                 \n"
        "1: mrs r0, msp       \n"
        "2: push {r4-r7}      \n"
        "mov r4, r8           \n"
        "mov r5, r9           \n"
        "mov r6, r10          \n"
        "mov r7, r11          \n"
        "push {r4-r7}         \n"
        "mov r2, sp           \n"
        "ldr r3, =crepe_cortexm_fault \n"
        "bx r3                \n"
        ".ltorg               \n");
}

#if defined(CREPE_PORT_NRF52)
void MemoryManagement_Handler(void) __attribute__((alias("crepe_fault_entry")));
void BusFault_Handler(void) __attribute__((alias("crepe_fault_entry")));
void UsageFault_Handler(void) __attribute__((alias("crepe_fault_entry")));

/* the three faults reach their own handlers instead of escalating to the
 * core's hard fault (division by zero still gives 0: CCR is left alone) */
__attribute__((constructor)) static void crepe_faults_on(void)
{
    *(volatile uint32_t *)0xE000ED24u |= (1u << 16) | (1u << 17) | (1u << 18); /* SHCSR */
    __asm__ volatile("dsb\n isb" ::: "memory");
}
#endif
#endif
