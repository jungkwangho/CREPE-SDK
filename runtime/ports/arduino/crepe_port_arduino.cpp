/* crepe_port_arduino.cpp - Arduino port: AVR boards (Uno / ATmega328P),
 * RP2040 boards on the Arduino-Pico core (earlephilhower), e.g. RP2040-Zero,
 * and ESP32-C3 / ESP32-S3 boards on the Arduino-ESP32 core.
 *
 * No ring buffer of our own: bytes are read straight from the core's Serial
 * receive buffer (design doc 5), and written with Serial.write.
 *   AVR:    Serial = HardwareSerial (UART, 64 B RX buffer), baud matters;
 *           ATmega32U4 (Pro Micro, Leonardo): Serial = USB CDC, which only
 *           sends while the host holds DTR, and opening does not reset.
 *           The PC resets it like an RP2040 (CREPE_USB_RESET, below).
 *   RP2040: Serial = USB CDC; baud is ignored, opening the port does not reset
 *           the board, so the boot HELLO is usually sent before the PC listens
 *           (the shell then asks with HELLO itself).  The PC resets it by
 *           setting the baud to CREPE_RESET_BAUD (CREPE_USB_RESET, below).
 *   ESP32 classic (WROOM-32 DevKit): Serial = UART0 behind a USB-UART bridge
 *           (CP2102 / CH340) with the esptool auto-reset circuit.
 *   ESP32-C3/S3: Serial = the chip's USB Serial/JTAG port (build with
 *           ARDUINO_USB_MODE=1 ARDUINO_USB_CDC_ON_BOOT=1); like RP2040, opening
 *           it does not reset the board.
 *   UNO R4: Arduino Renesas core.  Minima: Serial = the RA4M1's own USB CDC
 *           (TinyUSB in the USB interrupt); opening it does not reset the
 *           board; the PC resets it with CREPE_RESET_BAUD (an FspTimer
 *           checks).  WiFi: Serial goes through the on-board ESP32-S3.
 *   STM32:  STM32 Arduino core (STM32duino), e.g. Black Pill (STM32F411CE),
 *           Blue Pill (STM32F103C8): Serial = USB CDC on PA11/PA12 (build
 *           with PIO_FRAMEWORK_ARDUINO_ENABLE_CDC); opening it does not reset
 *           the board; the PC resets it with CREPE_RESET_BAUD (SysTick
 *           checks, CREPE_USB_RESET below).
 *   nRF52:  Adafruit nRF52 core (FreeRTOS), e.g. Pro Micro nRF52840 /
 *           nice!nano: Serial = TinyUSB CDC on the chip's USB; opening it
 *           does not reset the board; the PC resets it with CREPE_RESET_BAUD
 *           (a FreeRTOS timer checks).  The core itself takes the 1200-baud
 *           touch into the bootloader's serial DFU (uploads).
 *
 * Sketch:
 *     #include <crepe.h>
 *     void setup() { crepe_begin(115200); ... }
 *     void loop()  { crepe_poll(); ... }
 */
#if defined(ARDUINO) && (defined(__AVR__) || defined(ARDUINO_ARCH_RP2040) || defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_STM32) || \
                         defined(ARDUINO_ARCH_RENESAS) || defined(ARDUINO_NRF52_ADAFRUIT)) && !defined(CREPE_PORT_HOST)
#include <Arduino.h>
#include "crepe.h"
#if CREPE_ENABLED && CREPE_USB_RESET && defined(ARDUINO_ARCH_RENESAS)
#include <FspTimer.h>
#endif
#if CREPE_ENABLED && CREPE_USB_RESET && defined(ARDUINO_NRF52_ADAFRUIT)
#include <FreeRTOS.h>
#include <timers.h>
#endif

#if CREPE_ENABLED
extern "C" {

int16_t crepe_port_getc(void) { return (int16_t)Serial.read(); }
void crepe_port_putc(uint8_t b) { Serial.write(b); }
#if defined(ARDUINO_ARCH_RP2040) || (defined(ARDUINO_ARCH_ESP32) && ARDUINO_USB_CDC_ON_BOOT) || defined(USBCON) || \
    (defined(ARDUINO_ARCH_RENESAS) && CREPE_USB_RESET) || (defined(ARDUINO_NRF52_ADAFRUIT) && defined(USE_TINYUSB))
/* USB CDC (RP2040, ESP32-C3/S3, ATmega32U4, STM32 with USBCON): push the USB packet out now instead of
 * waiting for the next SOF poll.  (On a UART, Serial.flush() would only wait.) */
void crepe_port_flush(void) { Serial.flush(); }
#else
void crepe_port_flush(void) {}
#endif
uint32_t crepe_micros(void) { return micros(); }

#if CREPE_USB_RESET && defined(__AVR__)
/* ATmega32U4: the core answers the PC's SET_LINE_CODING in its USB
 * interrupt, so Serial.baud() changes even while a called function never
 * returns.  Timer0 (which also runs millis()) matches compare B once per
 * overflow, about every 1 ms; this interrupt sees the reset baud and reboots
 * through the watchdog.  The bootloader (Caterina) starts the sketch again
 * at once after a watchdog reset: it stays only for the 1200 baud touch,
 * whose key the core leaves in RAM.
 * The baud must hold for CREPE_RESET_TICKS samples: a single stale line
 * coding (a host that replays the last settings when the port is opened
 * again) does not reboot the board in a loop (review #10 M1).  The PC keeps
 * 1800 set until the board leaves the bus, and the board keeps it until it
 * reboots. */
#include <avr/interrupt.h>
#include <avr/wdt.h>

#define CREPE_RESET_TICKS 64 /* about 65 ms */

ISR(TIMER0_COMPB_vect)
{
    static uint8_t held;
    if (Serial.baud() != (int32_t)CREPE_RESET_BAUD) {
        held = 0;
    } else if (++held >= CREPE_RESET_TICKS) {
        wdt_enable(WDTO_15MS);
        for (;;) {
        }
    }
}

/* After a watchdog reset WDRF keeps the watchdog on (15 ms) until it is
 * cleared.  Caterina clears it; a board without a bootloader (written with
 * a programmer) would reset over and over, so the sketch clears it too,
 * before main() (review #10 L1). */
static void crepe_wdt_off(void) __attribute__((naked, used, section(".init3")));
static void crepe_wdt_off(void)
{
    MCUSR &= (uint8_t)~_BV(WDRF);
    wdt_disable();
}

static void crepe_usb_reset_start(void)
{
    TIMSK0 |= _BV(OCIE0B);
    crepe_usb_reset_on = 1;
}
#elif CREPE_USB_RESET && defined(ARDUINO_ARCH_RENESAS)
/* UNO R4 Minima: the core takes the PC's SET_LINE_CODING in its USB
 * interrupt (Serial.baud() changes even while a called function never
 * returns); a 50 Hz FspTimer, also an interrupt, sees the reset baud held for
 * three checks and resets the chip into the sketch (the bootloader stays
 * only after a double tap or the 1200 baud touch).  A sketch that needs
 * every timer builds with -DCREPE_USB_RESET=0.  (FspTimer.h is included
 * above, outside extern "C".) */
static FspTimer crepe_reset_timer;

static void crepe_reset_check(timer_callback_args_t *a)
{
    static uint8_t held;
    (void)a;
    if (Serial.baud() != CREPE_RESET_BAUD) {
        held = 0;
    } else if (++held >= 3) {
        NVIC_SystemReset();
    }
}

static void crepe_usb_reset_start(void)
{
    uint8_t type = 0;
    int8_t ch = FspTimer::get_available_timer(type);
    if (ch < 0) {
        return; /* no timer left: the RESET button stops a call */
    }
    if (crepe_reset_timer.begin(TIMER_MODE_PERIODIC, type, ch, 50.0f, 0.0f, crepe_reset_check) && crepe_reset_timer.setup_overflow_irq() &&
        crepe_reset_timer.open() && crepe_reset_timer.start()) {
        crepe_usb_reset_on = 1;
    }
}
#elif CREPE_USB_RESET && defined(ARDUINO_NRF52_ADAFRUIT)
/* Adafruit nRF52: TinyUSB takes the PC's SET_LINE_CODING in its own task
 * (Serial.baud() changes even while a called function never returns in the
 * loop task); a FreeRTOS software timer (the timer task runs above the loop
 * task) sees the reset baud held for three checks and resets the chip into
 * the sketch (GPREGRET stays 0: not the bootloader).  Every 100 ms, not 20:
 * the board often runs on a battery and the timer wakes the chip from
 * tickless idle (nRF review L4); a reset takes 0.3 s.  The core itself
 * takes 1200 baud (DTR off) into the bootloader's serial-only DFU, which
 * has no drive: `crepe bootsel --enter` sets GPREGRET to the UF2 mode
 * through the protocol first, then this reset (user test). */
static void crepe_reset_check(TimerHandle_t t)
{
    static uint8_t held;
    (void)t;
    if (Serial.baud() != CREPE_RESET_BAUD) {
        held = 0;
    } else if (++held >= 3) {
        NVIC_SystemReset();
    }
}

static void crepe_usb_reset_start(void)
{
    TimerHandle_t t = xTimerCreate("crepe", pdMS_TO_TICKS(100), pdTRUE, NULL, crepe_reset_check);
    if (t && xTimerStart(t, 0) == pdPASS)
        crepe_usb_reset_on = 1;
}
#elif CREPE_USB_RESET && defined(ARDUINO_ARCH_STM32)
/* STM32duino: the core stores the PC's SET_LINE_CODING in its USB interrupt
 * (Serial.baud() changes even while a called function never returns).  The
 * HAL calls HAL_SYSTICK_Callback from SysTick once per millisecond; it sees
 * the reset baud held for 64 ticks (as on the ATmega32U4, review #10 M1) and
 * resets the chip.  BOOT0 is low, so the sketch starts again (the ROM DFU
 * bootloader only with BOOT0 held).  The reset drops the USB pull-up (F4's
 * OTG; on the F103 the core pulls D+ low at start), so the PC sees the port
 * go.  A sketch with its own HAL_SYSTICK_Callback: -DCREPE_USB_RESET=0. */
void HAL_SYSTICK_Callback(void)
{
    static uint8_t held;
    if (!crepe_usb_reset_on || Serial.baud() != CREPE_RESET_BAUD) {
        held = 0;
    } else if (++held >= 64) {
        NVIC_SystemReset();
    }
}

static void crepe_usb_reset_start(void) { crepe_usb_reset_on = 1; }
#elif CREPE_USB_RESET
/* The core runs TinyUSB from a timer interrupt, so the PC's SET_LINE_CODING
 * is taken in even while a called function never returns; this timer, also
 * an interrupt, sees it and reboots into the sketch (not the bootloader). */
#include <hardware/watchdog.h>
#include <pico/time.h>
#include <tusb.h>

static repeating_timer_t crepe_reset_timer;

/* held for three checks (40-60 ms), as on the ATmega32U4 above (review #10 M1) */
static bool crepe_reset_check(repeating_timer_t *t)
{
    static uint8_t held;
    cdc_line_coding_t lc;
    (void)t;
    tud_cdc_get_line_coding(&lc);
    if (lc.bit_rate != CREPE_RESET_BAUD) {
        held = 0;
    } else if (++held >= 3) {
        watchdog_reboot(0, 0, 1);
        for (;;) {
        }
    }
    return true;
}

static void crepe_usb_reset_start(void)
{
    add_repeating_timer_ms(20, crepe_reset_check, NULL, &crepe_reset_timer);
    crepe_usb_reset_on = 1;
}
#endif

#if defined(ARDUINO_ARCH_ESP32) && CREPE_NET
/* RESET over the network (ports/espidf/crepe_net_lwip.c, which gives
 * crepe_start_tcp): Serial's output out first */
void crepe_port_net_drain(void) { Serial.flush(); }
#endif

void crepe_begin(uint32_t baud)
{
    Serial.begin(baud);
#if CREPE_USB_RESET
    crepe_usb_reset_start(); /* before the boot HELLO, which says so */
#endif
    crepe_init();
}

} /* extern "C" */

#if CREPE_LOG
/* CrepeLog (crepe.h): a line at a time into a LOG frame */
CrepeLogClass CrepeLog;

size_t CrepeLogClass::write(uint8_t c)
{
    if (c == '\r')
        return 1;
    uint16_t i = n_; /* read once: never past the buffer (review L9) */
    if (c != '\n' && i < sizeof line_ - 1)
        line_[i++] = (char)c;
    n_ = i;
    if (c == '\n' || n_ >= sizeof line_ - 1) {
        if (n_)
            crepe_log(line_, n_);
        n_ = 0;
    }
    return 1;
}

size_t CrepeLogClass::write(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        write(p[i]);
    return n;
}
#endif
#endif
#endif
