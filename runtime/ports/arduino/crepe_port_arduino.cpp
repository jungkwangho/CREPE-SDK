/* crepe_port_arduino.cpp - Arduino port: AVR boards (Uno / ATmega328P),
 * RP2040 boards on the Arduino-Pico core (earlephilhower), e.g. RP2040-Zero,
 * and ESP32-C3 / ESP32-S3 boards on the Arduino-ESP32 core.
 *
 * No ring buffer of our own: bytes are read straight from the core's Serial
 * receive buffer (design doc 5), and written with Serial.write.
 *   AVR:    Serial = HardwareSerial (UART, 64 B RX buffer), baud matters;
 *           ATmega32U4 (Pro Micro, Leonardo): Serial = USB CDC, which only
 *           sends while the host holds DTR, and opening does not reset.
 *   RP2040: Serial = USB CDC; baud is ignored, opening the port does not reset
 *           the board, so the boot HELLO is usually sent before the PC listens
 *           (the shell then asks with HELLO itself).  The PC resets it by
 *           setting the baud to CREPE_RESET_BAUD (CREPE_USB_RESET, below).
 *   ESP32 classic (WROOM-32 DevKit): Serial = UART0 behind a USB-UART bridge
 *           (CP2102 / CH340) with the esptool auto-reset circuit.
 *   ESP32-C3/S3: Serial = the chip's USB Serial/JTAG port (build with
 *           ARDUINO_USB_MODE=1 ARDUINO_USB_CDC_ON_BOOT=1); like RP2040, opening
 *           it does not reset the board.
 *   STM32:  STM32 Arduino core (STM32duino), e.g. Blue Pill (STM32F103C8):
 *           Serial = USB CDC on PA11/PA12 (build with
 *           PIO_FRAMEWORK_ARDUINO_ENABLE_CDC and USBCON); opening it does not
 *           reset the board.
 *
 * Sketch:
 *     #include <crepe.h>
 *     void setup() { crepe_begin(115200); ... }
 *     void loop()  { crepe_poll(); ... }
 */
#if defined(ARDUINO) && (defined(__AVR__) || defined(ARDUINO_ARCH_RP2040) || defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_STM32)) && !defined(CREPE_PORT_HOST)
#include <Arduino.h>
#include "crepe.h"

#if CREPE_ENABLED
extern "C" {

#if defined(ARDUINO_ARCH_ESP32)
portMUX_TYPE crepe_mux = portMUX_INITIALIZER_UNLOCKED; /* CREPE_IRQ_SAVE */
#endif

int16_t crepe_port_getc(void) { return (int16_t)Serial.read(); }
void crepe_port_putc(uint8_t b) { Serial.write(b); }
#if defined(ARDUINO_ARCH_RP2040) || (defined(ARDUINO_ARCH_ESP32) && ARDUINO_USB_CDC_ON_BOOT) || defined(USBCON)
/* USB CDC (RP2040, ESP32-C3/S3, ATmega32U4, STM32 with USBCON): push the USB packet out now instead of
 * waiting for the next SOF poll.  (On a UART, Serial.flush() would only wait.) */
void crepe_port_flush(void) { Serial.flush(); }
#else
void crepe_port_flush(void) {}
#endif
uint32_t crepe_micros(void) { return micros(); }

#if CREPE_USB_RESET
/* The core runs TinyUSB from a timer interrupt, so the PC's SET_LINE_CODING
 * is taken in even while a called function never returns; this timer, also
 * an interrupt, sees it and reboots into the sketch (not the bootloader). */
#include <hardware/watchdog.h>
#include <pico/time.h>
#include <tusb.h>

static repeating_timer_t crepe_reset_timer;

static bool crepe_reset_check(repeating_timer_t *t)
{
    cdc_line_coding_t lc;
    (void)t;
    tud_cdc_get_line_coding(&lc);
    if (lc.bit_rate == CREPE_RESET_BAUD) {
        watchdog_reboot(0, 0, 1);
        for (;;) {
        }
    }
    return true;
}
#endif

void crepe_begin(uint32_t baud)
{
    Serial.begin(baud);
    crepe_init();
#if CREPE_USB_RESET
    add_repeating_timer_ms(20, crepe_reset_check, NULL, &crepe_reset_timer);
#endif
}

} /* extern "C" */
#endif
#endif
