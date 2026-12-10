/* crepe_config.h - build-time configuration of the CREPE runtime.
 *
 * Every option can be overridden with -D on the compiler command line
 * (PlatformIO: build_flags = -D CREPE_FRAME_MAX=48).  Defaults follow
 * docs/protocol.md section 6.
 */
#ifndef CREPE_CONFIG_H
#define CREPE_CONFIG_H

#include <stdint.h>

#ifndef CREPE_ENABLED
#define CREPE_ENABLED 1
#endif

/* ---- port selection ----------------------------------------------------
 * CREPE_PORT_* names the chip family: frame size, RAM window, interrupt
 * masking.  The four port hooks (crepe.h) come from ports/ for the Arduino
 * and STM32Cube frameworks; with any other framework, or none, the project's
 * own crepe_port.c supplies them (templates/crepe_port.c).  A chip not listed
 * here is CREPE_PORT_GENERIC: 32-bit defaults, and %peek/%poke only when the
 * build defines CREPE_RAM_START and CREPE_RAM_END. */
#if defined(CREPE_PORT_HOST)
/* host build (unit tests, crepe-sim) */
#elif defined(__AVR__)
#define CREPE_PORT_AVR 1
#elif defined(ARDUINO_ARCH_STM32)
/* STM32 Arduino core (STM32duino), e.g. Blue Pill: uses ports/arduino */
#define CREPE_PORT_STM32DUINO 1
#elif defined(USE_HAL_DRIVER) && (defined(STM32F4) || defined(STM32F4xx) || defined(STM32F401xE) || defined(STM32F1))
/* STM32Cube (its HAL); a bare STM32 project without it is GENERIC: PlatformIO
 * defines the chip macros there too */
#define CREPE_PORT_STM32 1
#elif defined(ARDUINO_ARCH_RP2040) || defined(PICO_RP2040)
#define CREPE_PORT_RP2040 1
#elif defined(ARDUINO_ARCH_ESP32) || defined(ESP_PLATFORM)
#define CREPE_PORT_ESP32 1 /* ESP32-C3 (RISC-V), ESP32-S3 (Xtensa) */
#else
#define CREPE_PORT_GENERIC 1
#endif
#if defined(CREPE_PORT_STM32) || defined(CREPE_PORT_STM32DUINO) || defined(CREPE_PORT_RP2040)
#define CREPE_CORTEX_M 1 /* PRIMASK interrupt masking, plain ROM tables */
#endif

/* ---- frame size --------------------------------------------------------- */
#ifndef CREPE_FRAME_MAX
#if defined(CREPE_PORT_AVR) && (defined(__AVR_ATmega32U4__) || defined(__AVR_ATmega16U4__) || \
                                defined(__AVR_AT90USB1286__) || defined(__AVR_AT90USB646__))
/* native USB (Pro Micro, Leonardo): USB CDC takes whole packets */
#define CREPE_FRAME_MAX 64
#elif defined(CREPE_PORT_AVR)
/* a USB-serial chip (Uno, Nano, Mega): the core's receive ring is 64 B, 63
 * usable, and the largest frame on the wire is FRAME_MAX + 7.  56 fits a
 * whole request while loop() is in delay(); 64 lost the end of requests
 * over 63 B, and the PC's resends mostly met the delay() again. */
#define CREPE_FRAME_MAX 56
#else
#define CREPE_FRAME_MAX 255
#endif
#endif
#if CREPE_FRAME_MAX < 26 || CREPE_FRAME_MAX > 255
#error "CREPE_FRAME_MAX must be 26..255 (HELLO needs LEN 25)"
#endif

/* raw frame = LEN SEQ TYPE PAYLOAD CRC2 = FRAME_MAX + 4 bytes */
#if CREPE_FRAME_MAX + 4 <= 255
typedef uint8_t crepe_len_t;
#else
typedef uint16_t crepe_len_t;
#endif

/* ---- features (HELLO flags) --------------------------------------------- */
#ifndef CREPE_RETAIN
#if defined(CREPE_PORT_AVR)
#define CREPE_RETAIN 0
#else
#define CREPE_RETAIN 1
#endif
#endif

#ifndef CREPE_LOG
#if defined(CREPE_PORT_AVR)
#define CREPE_LOG 0
#else
#define CREPE_LOG 1
#endif
#endif

#ifndef CREPE_MEM
#if defined(CREPE_PORT_GENERIC) && !defined(CREPE_RAM_END)
#define CREPE_MEM 0 /* the RAM of an unknown chip is not known */
#else
#define CREPE_MEM 1
#endif
#endif

#ifndef CREPE_I64
#if defined(CREPE_PORT_AVR)
#define CREPE_I64 0
#else
#define CREPE_I64 1
#endif
#endif

/* Not implemented in phase 1 - must stay 0 (docs/protocol.md 5.8-5.10). */
#define CREPE_ARENA_SIZE 0
#define CREPE_STREAM_SLOTS 0
#define CREPE_HANDLES 0
#define CREPE_WDT 0

/* PC-driven reset over native USB (docs/protocol.md 6, USB_RESET): the PC
 * sets the CDC line coding to CREPE_RESET_BAUD and a timer interrupt reboots
 * the board, even while a called function never returns.  RP2040/RP2350 on
 * the Arduino-Pico (earlephilhower) core (ports/arduino).  Arduino's Mbed
 * core also defines ARDUINO_ARCH_RP2040 but has no TinyUSB or pico-sdk
 * headers, so it is left out (review M3): there the RESET button stops a
 * call. */
#ifndef CREPE_USB_RESET
#if defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED) && !defined(CREPE_PORT_HOST)
#define CREPE_USB_RESET 1
#else
#define CREPE_USB_RESET 0
#endif
#endif
#define CREPE_RESET_BAUD 1800u /* not 1200: that one enters the UF2 bootloader */

#ifndef CREPE_BUILD_ID
#define CREPE_BUILD_ID 0u
#endif

/* ---- ROM placement of generated tables ---------------------------------- */
#if defined(CREPE_PORT_AVR)
#include <avr/pgmspace.h>
#define RPC_ROM PROGMEM
#define CREPE_ROM_U8(p) pgm_read_byte(p)
#define CREPE_ROM_U16(p) pgm_read_word(p)
#define CREPE_ROM_U32(p) pgm_read_dword(p)
#define CREPE_ROM_PTR(T, p) ((T)pgm_read_word(p))
#else
#define RPC_ROM
#define CREPE_ROM_U8(p) (*(const uint8_t *)(p))
#define CREPE_ROM_U16(p) (*(const uint16_t *)(p))
#define CREPE_ROM_U32(p) (*(const uint32_t *)(p))
#define CREPE_ROM_PTR(T, p) (*(const T *)(p))
#endif

/* ---- RAM window for MEM_READ / MEM_WRITE, interrupt masking ------------- */
#if defined(CREPE_PORT_AVR)
#include <avr/io.h>
#ifndef CREPE_RAM_START
#define CREPE_RAM_START ((uint32_t)RAMSTART)
#endif
#ifndef CREPE_RAM_END
#define CREPE_RAM_END ((uint32_t)RAMEND + 1u)
#endif
#define CREPE_ADDR_TO_PTR(a) ((uint8_t *)(uint16_t)(a))
#define CREPE_IRQ_SAVE(s) do { (s) = SREG; __asm__ __volatile__("cli" ::: "memory"); } while (0)
#define CREPE_IRQ_RESTORE(s) do { SREG = (s); } while (0)
typedef uint8_t crepe_irq_t;

#elif defined(CREPE_PORT_ESP32)
/* internal data RAM of the chip, from the data segment up to SOC_DRAM_HIGH
 * (C3 ..0x3FCE0000, S3 ..0x3FD00000); PSRAM and RTC memory are outside */
#include "soc/soc.h"
#include "freertos/FreeRTOS.h"
/* The low part of the internal SRAM holds code (IRAM).  On the C3 the
 * permission control (PMS) faults a data read there - %peek of SOC_DRAM_LOW
 * panicked the board - so the window starts at the data segment the linker
 * places after the code (_data_start). */
#ifndef CREPE_RAM_START
#ifdef __cplusplus
extern "C" char _data_start[];
#else
extern char _data_start[];
#endif
#define CREPE_RAM_START ((uint32_t)(uintptr_t)_data_start)
#endif
#ifndef CREPE_RAM_END
#define CREPE_RAM_END ((uint32_t)SOC_DRAM_HIGH)
#endif
#define CREPE_ADDR_TO_PTR(a) ((uint8_t *)(uintptr_t)(a))
/* a spinlock critical section: masks interrupts on this core and keeps the
 * other core (S3) out of the copy */
#ifdef __cplusplus
extern "C" portMUX_TYPE crepe_mux;
#else
extern portMUX_TYPE crepe_mux;
#endif
#define CREPE_IRQ_SAVE(s) do { (s) = 0; portENTER_CRITICAL(&crepe_mux); } while (0)
#define CREPE_IRQ_RESTORE(s) do { (void)(s); portEXIT_CRITICAL(&crepe_mux); } while (0)
typedef uint8_t crepe_irq_t;

#elif defined(CREPE_CORTEX_M)
#ifndef CREPE_RAM_START
#define CREPE_RAM_START 0x20000000u
#endif
#ifndef CREPE_RAM_END
#if defined(CREPE_PORT_RP2040)
#define CREPE_RAM_END 0x20042000u /* 264 KB: SRAM0-3 striped + SRAM4/5 */
#elif defined(STM32F401xE)
#define CREPE_RAM_END 0x20018000u /* 96 KB */
#elif defined(STM32F103xB) || defined(STM32F103x8)
#define CREPE_RAM_END 0x20005000u /* 20 KB (F103C8 / CB) */
#else
#error "define CREPE_RAM_END for this STM32"
#endif
#endif
#define CREPE_ADDR_TO_PTR(a) ((uint8_t *)(uintptr_t)(a))
static inline uint32_t crepe_irq_save_(void) { uint32_t s; __asm__ __volatile__("mrs %0, primask\n cpsid i" : "=r"(s) :: "memory"); return s; }
#define CREPE_IRQ_SAVE(s) do { (s) = crepe_irq_save_(); } while (0)
#define CREPE_IRQ_RESTORE(s) do { __asm__ __volatile__("msr primask, %0" :: "r"(s) : "memory"); } while (0)
typedef uint32_t crepe_irq_t;

#elif defined(CREPE_PORT_GENERIC)
/* -D CREPE_RAM_START=0x20000000 -D CREPE_RAM_END=0x20010000 turns on
 * %peek/%poke.  Copies of 4 bytes or less are not made atomic here. */
#ifndef CREPE_RAM_START
#define CREPE_RAM_START 0u
#endif
#ifndef CREPE_RAM_END
#define CREPE_RAM_END 0u
#endif
#define CREPE_ADDR_TO_PTR(a) ((uint8_t *)(uintptr_t)(a))
#define CREPE_IRQ_SAVE(s) ((s) = 0)
#define CREPE_IRQ_RESTORE(s) ((void)(s))
typedef uint8_t crepe_irq_t;

#else /* host: a virtual RAM window at a fixed fake address */
#ifndef CREPE_HOST_RAM_SIZE
#define CREPE_HOST_RAM_SIZE 4096u
#endif
#define CREPE_RAM_START 0x20000000u
#define CREPE_RAM_END (CREPE_RAM_START + CREPE_HOST_RAM_SIZE)
extern uint8_t crepe_host_ram[];
#define CREPE_ADDR_TO_PTR(a) (crepe_host_ram + ((a) - CREPE_RAM_START))
#define CREPE_IRQ_SAVE(s) ((s) = 0)
#define CREPE_IRQ_RESTORE(s) ((void)(s))
typedef uint8_t crepe_irq_t;
#endif

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "CREPE runtime assumes a little-endian target"
#endif

#endif /* CREPE_CONFIG_H */
