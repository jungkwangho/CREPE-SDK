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
 * masking.  The four port hooks (crepe.h) come from ports/ for the Arduino,
 * STM32Cube and ESP-IDF frameworks; with any other framework, or none, the project's
 * own crepe_port.c supplies them (templates/crepe_port.c).  A chip not listed
 * here is CREPE_PORT_GENERIC: 32-bit defaults, and %peek/%poke only when the
 * build defines CREPE_RAM_START and CREPE_RAM_END. */
#if defined(CREPE_PORT_HOST)
/* host build (unit tests, crepe-sim) */
#elif defined(__ZEPHYR__) && defined(CONFIG_CREPE)
/* Zephyr with the module (runtime/zephyr, ports/zephyr); before the chip
 * families: Zephyr's Espressif HAL defines ESP_PLATFORM too.  Zephyr without
 * the module (PlatformIO's framework = zephyr, the project's own
 * crepe_port.c) is GENERIC (review #12 M2). */
#define CREPE_PORT_ZEPHYR 1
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
#elif defined(ARDUINO_ARCH_RENESAS)
#define CREPE_PORT_RENESAS 1 /* Arduino UNO R4 (RA4M1, Cortex-M4) */
#elif defined(ARDUINO_NRF52_ADAFRUIT)
/* Adafruit nRF52 core (nRF52840 Feather, Pro Micro nRF52840 / nice!nano):
 * FreeRTOS, Serial = TinyUSB CDC.  Interrupts are masked with BASEPRI, as
 * the core's FreeRTOS does, never PRIMASK: the SoftDevice's levels (radio,
 * once Bluefruit.begin() runs) must keep running (nRF review L1).  The
 * register probes of %reg/%peek/%sample (reg_begin: FAULTMASK) still hold
 * every interrupt off for a few accesses each. */
#define CREPE_PORT_NRF52 1
#elif (defined(ARDUINO_ARCH_ESP32) || defined(ESP_PLATFORM)) && !defined(__ZEPHYR__)
#define CREPE_PORT_ESP32 1 /* ESP32-C3 (RISC-V), ESP32-S3 (Xtensa) */
#else
#define CREPE_PORT_GENERIC 1
#endif
#if defined(CREPE_PORT_STM32) || defined(CREPE_PORT_STM32DUINO) || defined(CREPE_PORT_RP2040) || defined(CREPE_PORT_RENESAS) || defined(CREPE_PORT_NRF52)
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

/* LOG redirect (design doc 5): the platform's own text output goes into LOG
 * frames the shell shows, instead of onto the link as loose bytes or nowhere:
 *   - ESP-IDF: ESP_LOGx (esp_log_set_vprintf); without it the port turns
 *     ESP_LOGx off, as it would break up frames.
 *   - Zephyr: printk() and printf() (their character hooks), line by line.
 * crepe_logf() (printf into a LOG frame) and, on Arduino, the CrepeLog
 * stream (CrepeLog.println(x)) are there whenever LOG is.  CREPE_LOG_LINE:
 * the longest line, formatted on the caller's stack (cut there). */
#ifndef CREPE_LOG_REDIRECT
#define CREPE_LOG_REDIRECT CREPE_LOG
#endif
#if CREPE_LOG_REDIRECT && !CREPE_LOG
#error "CREPE_LOG_REDIRECT needs CREPE_LOG"
#endif
/* crepe-sim's mock HAL (ports/host/mock/Arduino.h): SIM_SET sets its inputs.
 * tools/build_host.py builds the simulator with it; never on a board. */
#ifndef CREPE_SIM
#define CREPE_SIM 0
#endif
#if CREPE_SIM && !defined(CREPE_PORT_HOST)
#error "CREPE_SIM is the simulator's (CREPE_PORT_HOST)"
#endif
#define CREPE_SIM_PINS 64
#define CREPE_SIM_ANALOG 16
#ifndef CREPE_LOG_LINE
#define CREPE_LOG_LINE 128
#endif
#if CREPE_LOG_LINE < 8 || CREPE_LOG_LINE > 255
#error "CREPE_LOG_LINE: 8..255"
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

/* The arena (docs/protocol.md 5.10): board memory the shell's `board`
 * variables live in, past the call that used them.  1 KB on 32-bit boards;
 * AVR has 2-2.5 KB of RAM: off unless the build sets a size.  Up to 65535
 * bytes; CREPE_HANDLES objects at a time (at most 255). */
#ifndef CREPE_ARENA_SIZE
#if defined(CREPE_PORT_AVR) || defined(CREPE_PORT_GENERIC)
/* GENERIC: the shell reads board variables with MEM_READ, which needs the
 * RAM window such a build may not have */
#define CREPE_ARENA_SIZE 0
#else
#define CREPE_ARENA_SIZE 1024
#endif
#endif
#ifndef CREPE_HANDLES
#define CREPE_HANDLES (CREPE_ARENA_SIZE ? 16 : 0)
#endif
#if CREPE_ARENA_SIZE > 65535 || CREPE_HANDLES > 255 || (CREPE_ARENA_SIZE && !CREPE_HANDLES)
#error "CREPE_ARENA_SIZE is at most 65535 and needs 1..255 CREPE_HANDLES"
#endif
/* The scheduler (docs/protocol.md 5.8-5.9, `%repeat`): STREAM slots, each a
 * function crepe_poll() calls at a period, its result sent in a DATA frame.
 * Four slots on 32-bit boards; 0 leaves it out.  AVR: off - it takes about
 * 1.1 KB of flash and 100 B of RAM (Uno), past the 3.5 KB the runtime is
 * meant to stay under, and the design drops it first there; a build turns
 * it on with -DCREPE_STREAM_SLOTS=1.  CREPE_STREAM_ARGS: the argument bytes
 * a slot keeps (16 on AVR, 32 elsewhere). */
#ifndef CREPE_STREAM_SLOTS
#if defined(CREPE_PORT_AVR)
#define CREPE_STREAM_SLOTS 0
#else
#define CREPE_STREAM_SLOTS 4
#endif
#endif
#ifndef CREPE_STREAM_ARGS
#if defined(CREPE_PORT_AVR)
#define CREPE_STREAM_ARGS 16
#else
#define CREPE_STREAM_ARGS 32
#endif
#endif
#if CREPE_STREAM_SLOTS > 32 || (CREPE_STREAM_SLOTS && (CREPE_STREAM_ARGS < 1 || CREPE_STREAM_ARGS + 9 > CREPE_FRAME_MAX - 1))
#error "CREPE_STREAM_SLOTS: 0..32; CREPE_STREAM_ARGS: 1..CREPE_FRAME_MAX-10"
#endif
#define CREPE_WDT 0

/* PC-driven reset over native USB (docs/protocol.md 6, USB_RESET): the PC
 * sets the CDC line coding to CREPE_RESET_BAUD and a timer interrupt reboots
 * the board, even while a called function never returns (ports/arduino):
 *   - RP2040/RP2350 on the Arduino-Pico (earlephilhower) core.  Arduino's
 *     Mbed core also defines ARDUINO_ARCH_RP2040 but has no TinyUSB or
 *     pico-sdk headers, so it is left out (review M3).
 *   - ATmega32U4 (Pro Micro, Leonardo, Micro) on the Arduino AVR core: uses
 *     Timer0's compare B interrupt; a sketch that needs TIMER0_COMPB_vect
 *     itself builds with -DCREPE_USB_RESET=0.  (Not tested with USBCON:
 *     <avr/io.h> defines it, and crepe_core.c, which sets the HELLO bit,
 *     does not include it.)
 *   - STM32 on the STM32duino core with USB CDC as Serial: only when the
 *     build sets -DCREPE_USB_RESET=1 (the Black Pill F411 example does; not
 *     yet run on a board, review #50 M1).  The core takes SET_LINE_CODING in
 *     its USB interrupt and HAL_SYSTICK_Callback (1 ms) checks, so the sketch
 *     must not define HAL_SYSTICK_Callback itself.
 *   - Zephyr with a USB CDC ACM UART as the link (ports/zephyr): a k_timer
 *     reads the line coding the USB stack keeps.
 * Elsewhere the RESET button stops a call. */
#ifndef CREPE_USB_RESET
#if defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED) && !defined(CREPE_PORT_HOST)
#define CREPE_USB_RESET 1
#elif defined(ARDUINO) && defined(__AVR_ATmega32U4__) && !defined(CREPE_PORT_HOST)
#define CREPE_USB_RESET 1
#elif defined(CREPE_PORT_RENESAS) && !defined(NO_USB) && !defined(CREPE_PORT_HOST)
/* UNO R4 Minima: TinyUSB runs in the USB interrupt, an FspTimer checks the
 * baud (ports/arduino).  The R4 WiFi's USB goes through its ESP32-S3: no. */
#if defined(ARDUINO_MINIMA) || defined(ARDUINO_UNOR4_MINIMA)
#define CREPE_USB_RESET 1
#else
#define CREPE_USB_RESET 0
#endif
#elif defined(CREPE_PORT_NRF52) && defined(USE_TINYUSB) && !defined(CREPE_PORT_HOST)
/* Adafruit nRF52840 boards: TinyUSB runs in its own task, a FreeRTOS timer
 * checks the baud (ports/arduino); the nRF52832 has no USB */
#define CREPE_USB_RESET 1
#elif defined(__ZEPHYR__) && defined(CONFIG_CREPE) && (defined(CONFIG_USBD_CDC_ACM_CLASS) || defined(CONFIG_USB_CDC_ACM)) && \
    (defined(CONFIG_UART_USE_RUNTIME_CONFIGURE) || defined(CONFIG_UART_LINE_CTRL))
/* only where the port can read the line coding (review #12 L1) */
#define CREPE_USB_RESET 1
#else
#define CREPE_USB_RESET 0
#endif
#endif
/* HALv2 series call another SysTick hook: refused rather than a HELLO bit
 * that promises a reset nothing does */
#if CREPE_USB_RESET && defined(ARDUINO_ARCH_STM32) && \
    (!defined(USBCON) || !defined(USBD_USE_CDC) || defined(DISABLE_GENERIC_SERIALUSB) || defined(USE_HALV2_DRIVER))
#error "CREPE_USB_RESET on STM32duino needs USB CDC as Serial (PIO_FRAMEWORK_ARDUINO_ENABLE_CDC) and a HAL with HAL_SYSTICK_Callback"
#endif
#if CREPE_USB_RESET && defined(CREPE_PORT_RENESAS) && !(defined(ARDUINO_MINIMA) || defined(ARDUINO_UNOR4_MINIMA))
#error "CREPE_USB_RESET works on the UNO R4 Minima only (the R4 WiFi's USB goes through its ESP32-S3)"
#endif
/* not 1200: that one enters the bootloader (RP2040's UF2, 32U4's Caterina) */
#define CREPE_RESET_BAUD 1800u

#ifndef CREPE_BUILD_ID
#define CREPE_BUILD_ID 0u
#endif

/* ---- calls on a task of their own (docs/protocol.md 5.20) ---------------
 * A port with tasks runs a CALL on a worker task while crepe_poll() goes on
 * answering: memory and register reads and writes, PING, samples, %repeat
 * runs and traces keep going during a long call.  A second CALL, ALLOC and
 * FREE are refused with E_BUSY until it ends.  Compiled in on ESP-IDF and
 * Zephyr; on only after crepe_start() (its worker sets crepe_call_async):
 * crepe_begin() with the program's own crepe_poll() calls stays as it was.
 * It costs a second frame buffer (CREPE_FRAME_MAX + 4 bytes) and the
 * worker's stack (ESP-IDF: CREPE_CALL_STACK; Zephyr:
 * CONFIG_CREPE_CALL_THREAD_STACK_SIZE).  ESP-IDF: -DCREPE_CALL_TASK=0 leaves
 * it out; Zephyr: CONFIG_CREPE_CALL_THREAD=n.  The host simulator turns it
 * on (-DCREPE_CALL_TASK=1). */
#ifndef CREPE_CALL_TASK
#if defined(CREPE_PORT_ZEPHYR) && defined(CONFIG_CREPE_CALL_THREAD)
#define CREPE_CALL_TASK 1
#elif defined(ESP_PLATFORM) && !defined(ARDUINO) && !defined(__ZEPHYR__) && !defined(CREPE_PORT_HOST)
#define CREPE_CALL_TASK 1
#else
#define CREPE_CALL_TASK 0
#endif
#endif

/* ---- network link (docs/protocol.md 12) ------------------------------------
 * -DCREPE_NET=1: the port has a network link (crepe_start_tcp on ESP-IDF,
 * the simulator's --key): authenticated records, one active link, E_LINK,
 * HELLO take, RESET.  It needs the project's key (crepe_net_psk, written by
 * the build from the key file).  Off unless the build turns it on. */
#ifndef CREPE_NET
#define CREPE_NET 0
#endif

/* -DCREPE_NET_BLE=1: the network link over BLE too (protocol.md 12.6;
 * crepe_start_ble).  On by itself on ESP-IDF when the project turns on
 * NimBLE (CONFIG_BT_NIMBLE_ENABLED) or Bluedroid's GATT server
 * (CONFIG_BT_BLUEDROID_ENABLED, CONFIG_BT_GATTS_ENABLE) and has a key.
 * Arduino-ESP32: -DCREPE_NET_BLE=1 in build_flags, as Bluetooth is always in
 * its sdkconfig (ports/espidf/crepe_ble_nimble.c on C3/S3,
 * crepe_ble_bluedroid.c on the classic ESP32).  Zephyr: on when the
 * application turns on Bluetooth's peripheral role (CONFIG_BT_PERIPHERAL)
 * and has a key (ports/zephyr/crepe_ble_zephyr.c).  Adafruit nRF52 Arduino
 * core: -DCREPE_NET_BLE=1 in build_flags (ports/arduino/crepe_ble_bluefruit.cpp). */
#ifndef CREPE_NET_BLE
#if CREPE_NET && defined(ESP_PLATFORM) && !defined(__ZEPHYR__) && !defined(CREPE_PORT_HOST) && !defined(ARDUINO) && \
    defined(__has_include)
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif
#endif
#if CREPE_NET && (defined(CONFIG_BT_NIMBLE_ENABLED) || (defined(CONFIG_BT_BLUEDROID_ENABLED) && defined(CONFIG_BT_GATTS_ENABLE) && \
                                                defined(CONFIG_BT_BLE_42_FEATURES_SUPPORTED))) && \
    !defined(__ZEPHYR__) && !defined(CREPE_PORT_HOST) && !defined(ARDUINO)
#define CREPE_NET_BLE 1
#elif CREPE_NET && defined(CREPE_PORT_ZEPHYR) && defined(CONFIG_BT_PERIPHERAL)
#define CREPE_NET_BLE 1
#else
#define CREPE_NET_BLE 0
#endif
#endif

/* the nRF52 Arduino port has no network link but BLE: a key without it
 * changes nothing */
#if CREPE_NET && defined(CREPE_PORT_NRF52) && !CREPE_NET_BLE
#undef CREPE_NET
#define CREPE_NET 0
#endif

/* The TCP link of the Zephyr port (ports/zephyr/crepe_net_zephyr.c): on when
 * the application has TCP sockets and a key.  Other ports with a network
 * link always have it. */
#ifndef CREPE_NET_TCP
#if CREPE_NET && (defined(CREPE_PORT_NRF52) || (defined(CREPE_PORT_ZEPHYR) && \
    !(defined(CONFIG_NET_TCP) && defined(CONFIG_NET_SOCKETS) && defined(CONFIG_NET_IPV4))))
#define CREPE_NET_TCP 0
#else
#define CREPE_NET_TCP CREPE_NET
#endif
#endif

/* ---- whole frames out ----------------------------------------------------
 * crepe_log() from another task than the one running crepe_poll() would mix
 * its bytes into a frame being sent (review #6 H1).  A port with tasks
 * defines CREPE_TX_LOCK() / CREPE_TX_UNLOCK() around each frame sent: the
 * ESP-IDF port (ports/espidf) takes a FreeRTOS mutex.  A project's own port
 * may define them too (-D CREPE_TX_LOCK=my_lock -D CREPE_TX_UNLOCK=my_unlock:
 * functions taking no arguments).  Never from an interrupt. */
#if !defined(CREPE_TX_LOCK) && (defined(CREPE_PORT_ZEPHYR) || (defined(ESP_PLATFORM) && !defined(ARDUINO) && !defined(__ZEPHYR__) && !defined(CREPE_PORT_HOST)))
#define CREPE_TX_LOCK crepe_tx_lock
#define CREPE_TX_UNLOCK crepe_tx_unlock
#endif
/* the simulator's call worker is a thread of its own */
#if !defined(CREPE_TX_LOCK) && defined(CREPE_PORT_HOST) && CREPE_CALL_TASK
#define CREPE_TX_LOCK crepe_tx_lock
#define CREPE_TX_UNLOCK crepe_tx_unlock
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

#elif defined(CREPE_PORT_ZEPHYR)
/* the RAM Zephyr's linker script gives the image: on Espressif chips the
 * data segment up to the heap's end (the low part of the SRAM is code, and
 * a data read there faults on the C3), elsewhere from the image's RAM to the
 * end of the kernel's RAM region */
#include <zephyr/irq.h>
#ifdef __cplusplus
extern "C" {
#endif
#if defined(CONFIG_SOC_FAMILY_ESPRESSIF_ESP32)
/* on the ESP32 the no-init RAM (thread stacks, the crash report) comes
 * after the heap's end (__dram_noinit_end, which the C3 does not define) */
extern char _data_start[], _heap_sentry[];
extern char __dram_noinit_end[] __attribute__((weak));
#define CREPE_RAM_START_ ((uint32_t)(uintptr_t)_data_start)
#define CREPE_RAM_END_                                                                                       \
    ((uint32_t)(uintptr_t)__dram_noinit_end > (uint32_t)(uintptr_t)_heap_sentry ? (uint32_t)(uintptr_t)__dram_noinit_end \
                                                                             : (uint32_t)(uintptr_t)_heap_sentry)
#else
/* from the image's first RAM byte (.data): __kernel_ram_start comes after
 * it on Cortex-M, which left the globals out (user test, RP2040) */
extern char _image_ram_start[], __kernel_ram_end[];
#define CREPE_RAM_START_ ((uint32_t)(uintptr_t)_image_ram_start)
#define CREPE_RAM_END_ ((uint32_t)(uintptr_t)__kernel_ram_end)
#endif
#ifdef __cplusplus
}
#endif
#ifndef CREPE_RAM_START
#define CREPE_RAM_START CREPE_RAM_START_
#endif
#ifndef CREPE_RAM_END
#define CREPE_RAM_END CREPE_RAM_END_
#endif
#define CREPE_ADDR_TO_PTR(a) ((uint8_t *)(uintptr_t)(a))
#define CREPE_IRQ_SAVE(s) do { (s) = irq_lock(); } while (0)
#define CREPE_IRQ_RESTORE(s) do { irq_unlock(s); } while (0)
typedef unsigned int crepe_irq_t;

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
/* the crash report from ESP-IDF's core dump in flash (Arduino-ESP32 writes
 * one; ESP-IDF projects: CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH and a coredump
 * partition): ports/espidf/crepe_crash_esp32.c.  -DCREPE_NO_CRASH_DUMP: off */
#include "sdkconfig.h"
#include "esp_idf_version.h"
/* the summary API: IDF 6 with core dump to flash; IDF 5 only with the ELF
 * format (review #22 L2) */
#if defined(CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH) && !defined(CREPE_NO_CRASH_DUMP) && \
    (ESP_IDF_VERSION_MAJOR >= 6 || defined(CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF))
#define CREPE_CRASH_ESP32 1
#ifdef __cplusplus
extern "C" {
#endif
void crepe_esp_crash_load(void);
void crepe_esp_crash_poll(void);
void crepe_esp_crypto(int on);
#ifdef __cplusplus
}
#endif
/* a crash while HMAC runs: the report leaves the registers out (12.1) */
#define CREPE_NET_CRYPTO(on) crepe_esp_crypto(on)
#define CREPE_INIT_HOOK() crepe_esp_crash_load()
#define CREPE_POLL_HOOK() crepe_esp_crash_poll()
#endif

#elif defined(CREPE_CORTEX_M)
#ifndef CREPE_RAM_START
#if defined(CREPE_PORT_NRF52) && CREPE_NET && CREPE_NET_BLE
/* the application's RAM: a write into the SoftDevice's, below it, stops the
 * board while Bluetooth is on (the core's linker scripts) */
#if defined(NRF52832_XXAA)
#define CREPE_RAM_START 0x20003600u
#else
#define CREPE_RAM_START 0x20006000u
#endif
#else
#define CREPE_RAM_START 0x20000000u
#endif
#endif
#ifndef CREPE_RAM_END
#if defined(CREPE_PORT_RP2040)
#define CREPE_RAM_END 0x20042000u /* 264 KB: SRAM0-3 striped + SRAM4/5 */
#elif defined(CREPE_PORT_RENESAS) && (defined(ARDUINO_MINIMA) || defined(ARDUINO_UNOWIFIR4) || defined(ARDUINO_UNOR4_MINIMA) || defined(ARDUINO_UNOR4_WIFI))
#define CREPE_RAM_END 0x20008000u /* RA4M1: 32 KB */
#elif defined(CREPE_PORT_NRF52) && defined(NRF52840_XXAA)
#define CREPE_RAM_END 0x20040000u /* 256 KB (the SoftDevice keeps the start) */
#elif defined(CREPE_PORT_NRF52) && defined(NRF52832_XXAA)
#define CREPE_RAM_END 0x20010000u /* 64 KB */
#elif defined(STM32F401xE)
#define CREPE_RAM_END 0x20018000u /* 96 KB */
#elif defined(STM32F411xE)
#define CREPE_RAM_END 0x20020000u /* 128 KB (F411CC / CE, Black Pill) */
#elif defined(STM32F103xB) || defined(STM32F103x8)
#define CREPE_RAM_END 0x20005000u /* 20 KB (F103C8 / CB) */
#else
#error "define CREPE_RAM_END for this board (-D CREPE_RAM_END=0x...)"
#endif
#endif
#define CREPE_ADDR_TO_PTR(a) ((uint8_t *)(uintptr_t)(a))
#if defined(CREPE_PORT_NRF52)
/* BASEPRI at FreeRTOS's syscall level (from tasks and interrupts alike):
 * the application's interrupts and tasks are held off, the SoftDevice's
 * higher levels are not */
#include <FreeRTOS.h>
#define CREPE_IRQ_SAVE(s) do { (s) = portSET_INTERRUPT_MASK_FROM_ISR(); } while (0)
#define CREPE_IRQ_RESTORE(s) portCLEAR_INTERRUPT_MASK_FROM_ISR(s)
#else
static inline uint32_t crepe_irq_save_(void) { uint32_t s; __asm__ __volatile__("mrs %0, primask\n cpsid i" : "=r"(s) :: "memory"); return s; }
#define CREPE_IRQ_SAVE(s) do { (s) = crepe_irq_save_(); } while (0)
#define CREPE_IRQ_RESTORE(s) do { __asm__ __volatile__("msr primask, %0" :: "r"(s) : "memory"); } while (0)
#endif
typedef uint32_t crepe_irq_t;
/* the crash report from a hard fault (ports/arduino/crepe_crash_cortexm.c):
 * the Arduino-Pico core and the UNO R4 Minima, whose fault handlers are
 * weak; the Mbed core and the UNO R4 WiFi (cm_backtrace) have their own.
 * The Adafruit nRF52 core (nRF52840/52833: the record's RAM, see there)
 * from its bus, usage and memory faults.  -DCREPE_NO_CRASH_DUMP: off */
#if !defined(CREPE_NO_CRASH_DUMP) && ((defined(CREPE_PORT_RP2040) && defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)) || \
                                      (defined(CREPE_PORT_RENESAS) && !defined(BACKTRACE_SUPPORT)) || \
                                      (defined(CREPE_PORT_NRF52) && (defined(NRF52840_XXAA) || defined(NRF52833_XXAA))))
#define CREPE_CRASH_CORTEXM 1
#if defined(CREPE_PORT_RENESAS)
/* the record's copy in VBTBKR goes once the shell has cleared it */
#ifdef __cplusplus
extern "C" {
#endif
void crepe_r4_crash_poll(void);
#ifdef __cplusplus
}
#endif
#define CREPE_POLL_HOOK() crepe_r4_crash_poll()
#endif
#endif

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
/* the arena is the top of the virtual RAM, so MEM_READ reaches it */
#define CREPE_ARENA_MEM (crepe_host_ram + CREPE_HOST_RAM_SIZE - CREPE_ARENA_SIZE)
#define CREPE_PTR_TO_ADDR(p) (CREPE_RAM_START + (uint32_t)((const uint8_t *)(p) - crepe_host_ram))
#if CREPE_CALL_TASK
/* the call worker's thread traces and logs too: a lock (recursive) */
void crepe_host_lock(void);
void crepe_host_unlock(void);
#define CREPE_IRQ_SAVE(s) do { (s) = 0; crepe_host_lock(); } while (0)
#define CREPE_IRQ_RESTORE(s) do { (void)(s); crepe_host_unlock(); } while (0)
#else
#define CREPE_IRQ_SAVE(s) ((s) = 0)
#define CREPE_IRQ_RESTORE(s) ((void)(s))
#endif
typedef uint8_t crepe_irq_t;
#endif

/* ---- register access: REG_READ / REG_WRITE / REG_RANGES ----------------
 * (docs/protocol.md 5.13-5.15).  CREPE_REG_RANGES lists the address ranges
 * the PC may read and write at a set width (8/16/32 bits): the chip's
 * peripherals and, on Cortex-M, the system control space.  X(start, end),
 * end exclusive; -D CREPE_REG_RANGES='X(0x40000000u,0x50000000u)' gives
 * your own (and turns it on for a GENERIC chip).  A bad address inside a
 * range: ARMv7-M / ARMv8-M Mainline (Cortex-M3/M4/M7/M33) report E_BUS
 * (crepe_core.c); elsewhere it faults (Cortex-M0+, ESP32: the board
 * restarts, with a crash report where there is one).  -D CREPE_REG=0: off.
 * AVR: off by default (flash); -D CREPE_REG=1 opens its I/O registers. */
#ifndef CREPE_REG_RANGES
#if defined(CREPE_PORT_HOST)
#ifndef CREPE_HOST_REG_SIZE
#define CREPE_HOST_REG_SIZE 256u
#endif
#define CREPE_REG_RANGES X(0x40000000u, 0x40000000u + CREPE_HOST_REG_SIZE) X(0x50000000u, 0x50000010u)
#elif defined(CREPE_PORT_RP2040) || (defined(CREPE_PORT_ZEPHYR) && defined(CONFIG_SOC_RP2040))
/* APB and AHB peripherals, SIO, the Cortex-M0+ system space */
#define CREPE_REG_RANGES X(0x40000000u, 0x60000000u) X(0xD0000000u, 0xD0000200u) X(0xE0000000u, 0xE0100000u)
#elif defined(CREPE_CORTEX_M) || (defined(CREPE_PORT_ZEPHYR) && defined(CONFIG_CPU_CORTEX_M))
/* the Cortex-M peripheral region and the private peripheral bus */
#define CREPE_REG_RANGES X(0x40000000u, 0x60000000u) X(0xE0000000u, 0xE0100000u)
#elif (defined(CREPE_PORT_ESP32) && defined(CONFIG_IDF_TARGET_ESP32)) || (defined(CREPE_PORT_ZEPHYR) && defined(CONFIG_SOC_SERIES_ESP32))
#define CREPE_REG_RANGES X(0x3FF00000u, 0x3FF80000u)
#elif (defined(CREPE_PORT_ESP32) && defined(CONFIG_IDF_TARGET_ESP32S2)) || (defined(CREPE_PORT_ZEPHYR) && defined(CONFIG_SOC_SERIES_ESP32S2))
#define CREPE_REG_RANGES X(0x3F400000u, 0x3F500000u)
#elif defined(CREPE_PORT_ESP32) || (defined(CREPE_PORT_ZEPHYR) && defined(CONFIG_SOC_FAMILY_ESPRESSIF_ESP32))
/* ESP32-S3, C3, C6, H2: the peripherals from 0x60000000 */
#define CREPE_REG_RANGES X(0x60000000u, 0x60100000u)
#elif defined(CREPE_PORT_AVR)
/* the I/O and extended I/O registers, below the RAM */
#define CREPE_REG_RANGES X(0x20u, (uint32_t)RAMSTART)
#endif
#endif
#ifndef CREPE_REG
#if defined(CREPE_REG_RANGES) && !defined(CREPE_PORT_AVR)
#define CREPE_REG 1
#else
#define CREPE_REG 0
#endif
#endif
#if CREPE_REG && !defined(CREPE_REG_RANGES)
#error "CREPE_REG=1 needs CREPE_REG_RANGES for this chip (-D CREPE_REG_RANGES='X(start,end)')"
#endif
#if defined(CREPE_PORT_HOST) && CREPE_REG
/* host: the ranges are arrays (test_port.c, crepe_port_host.c); the second
 * range answers every access with a bus error, for the tests */
#ifdef __cplusplus
extern "C" {
#endif
extern uint32_t crepe_host_regs[]; /* words: aligned for 16/32-bit access */
extern uint8_t crepe_host_reg_bus_error;
#ifdef __cplusplus
}
#endif
#define CREPE_REG_PTR(a) ((a) >= 0x50000000u ? (crepe_host_reg_bus_error = 1, (uintptr_t)crepe_host_regs) \
                                             : (uintptr_t)((uint8_t *)crepe_host_regs + ((a) - 0x40000000u)))
#define CREPE_REG_BEGIN() (crepe_host_reg_bus_error = 0)
#define CREPE_REG_FAILED() (crepe_host_reg_bus_error != 0)
#endif

/* ---- send queue (crepe_txq.c, docs/protocol.md 5.7) ---------------------
 * crepe_log() from an interrupt, or from a task while another one sends, puts
 * its frame here; crepe_poll() (or the next sender) sends it.  On by default
 * where LOG is; off on AVR (RAM).  -DCREPE_TXQ=0: off, crepe_log() as before
 * (tasks only, never an interrupt).  CREPE_TXQ_SIZE: bytes. */
#ifndef CREPE_TXQ
#if CREPE_LOG && !defined(CREPE_PORT_AVR)
#define CREPE_TXQ 1
#else
#define CREPE_TXQ 0
#endif
#endif
#if CREPE_TXQ && !CREPE_LOG
#error "CREPE_TXQ needs CREPE_LOG"
#endif
#ifndef CREPE_TXQ_SIZE
#if defined(STM32F103xB) || defined(STM32F103x8)
#define CREPE_TXQ_SIZE 256 /* 20 KB of RAM */
#else
#define CREPE_TXQ_SIZE 512
#endif
#endif
#if CREPE_TXQ && (CREPE_TXQ_SIZE < CREPE_FRAME_MAX + 1 || CREPE_TXQ_SIZE > 65535)
#error "CREPE_TXQ_SIZE must hold one frame (CREPE_FRAME_MAX + 1) and stay below 64 KB"
#endif
/* ---- variable sampling (docs/protocol.md 5.17) ---------------------------
 * SAMPLE_START: crepe_poll() reads up to CREPE_SAMPLE_ITEMS places (RAM or
 * registers, CREPE_SAMPLE_MAX bytes together) every period and sends them in
 * batches through the send queue.  On where the queue is. */
#ifndef CREPE_SAMPLE
#define CREPE_SAMPLE (CREPE_TXQ && (CREPE_MEM || CREPE_REG))
#endif
#if CREPE_SAMPLE && (!CREPE_TXQ || !(CREPE_MEM || CREPE_REG))
#error "CREPE_SAMPLE needs CREPE_TXQ and CREPE_MEM or CREPE_REG"
#endif
#ifndef CREPE_SAMPLE_ITEMS
#define CREPE_SAMPLE_ITEMS 8
#endif
#ifndef CREPE_SAMPLE_MAX
#define CREPE_SAMPLE_MAX 32
#endif
#if CREPE_SAMPLE && (CREPE_SAMPLE_ITEMS < 1 || CREPE_SAMPLE_ITEMS > 32 || CREPE_SAMPLE_MAX < 1 || CREPE_SAMPLE_MAX > 64)
#error "CREPE_SAMPLE_ITEMS: 1..32, CREPE_SAMPLE_MAX: 1..64"
#endif

/* CREPE_TRACE(name, value) in the firmware (crepe.h): a TRACE frame with
 * the name, the time and one number, from any task or interrupt, through the
 * send queue; sent only while the PC has turned traces on (TRACE_CTL).
 * CREPE_TRACE_NAME: the characters of a name sent (longer ones are cut). */
#ifndef CREPE_TRACE_ENABLED
#define CREPE_TRACE_ENABLED CREPE_TXQ
#endif
#if CREPE_TRACE_ENABLED && !CREPE_TXQ
#error "CREPE_TRACE_ENABLED needs CREPE_TXQ"
#endif
#ifndef CREPE_TRACE_NAME
#define CREPE_TRACE_NAME 24
#endif
#if CREPE_TRACE_ENABLED && (CREPE_TRACE_NAME < 1 || CREPE_TRACE_NAME > 32 || 16 + CREPE_TRACE_NAME > CREPE_FRAME_MAX)
#error "CREPE_TRACE_NAME: 1..32, and 16 + CREPE_TRACE_NAME bytes must fit CREPE_FRAME_MAX"
#endif

/* An answer waits while another task's crepe_log() sends (CREPE_TX_WAIT,
 * crepe_txq.c): Zephyr and ESP32 sleep a tick; elsewhere it spins, which
 * suits the RP2040's other core.  Under an RTOS on another port (STM32 or
 * generic with FreeRTOS) define CREPE_TX_WAIT() to sleep (vTaskDelay(1)):
 * a higher-priority task spinning on one core never lets the sender finish.
 * The queue's lock: the port's interrupt lock (ESP32: the ISR-safe form of
 * its spinlock); RP2040 on Arduino-Pico: a hardware spinlock too, as PRIMASK
 * does not keep core 1 out (crepe_txq.c) */
#if CREPE_TXQ && !defined(CREPE_TXQ_LOCK)
#if defined(CREPE_PORT_RP2040) && defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)
#define CREPE_TXQ_SPIN 1
#elif defined(CREPE_PORT_ESP32)
#define CREPE_TXQ_LOCK(s) do { (s) = 0; portENTER_CRITICAL_SAFE(&crepe_mux); } while (0)
#define CREPE_TXQ_UNLOCK(s) do { (void)(s); portEXIT_CRITICAL_SAFE(&crepe_mux); } while (0)
#else
#define CREPE_TXQ_LOCK(s) CREPE_IRQ_SAVE(s)
#define CREPE_TXQ_UNLOCK(s) CREPE_IRQ_RESTORE(s)
#endif
#endif
#ifndef CREPE_TXQ_SPIN
#define CREPE_TXQ_SPIN 0
#endif

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "CREPE runtime assumes a little-endian target"
#endif

/* the address the PC uses for a pointer (MEM_READ, ALLOC's answer) */
#ifndef CREPE_PTR_TO_ADDR
#define CREPE_PTR_TO_ADDR(p) ((uint32_t)(uintptr_t)(p))
#endif
#if defined(CREPE_PORT_HOST) && CREPE_ARENA_SIZE >= CREPE_HOST_RAM_SIZE
#error "CREPE_ARENA_SIZE must leave part of CREPE_HOST_RAM_SIZE"
#endif

/* an ALLOC whose answer is lost and cannot be sent again would leave an
 * object no handle on the PC frees (review #49) */
#if CREPE_ARENA_SIZE && !CREPE_RETAIN
#error "CREPE_ARENA_SIZE needs CREPE_RETAIN=1"
#endif

#endif /* CREPE_CONFIG_H */
