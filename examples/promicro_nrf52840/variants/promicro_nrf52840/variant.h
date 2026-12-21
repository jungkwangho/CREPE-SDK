/* Pro Micro nRF52840 (nice!nano clones) for the Adafruit nRF52 Arduino core:
 * Arduino pin numbers are the chip's (P0.xx = xx, P1.xx = 32 + xx). */
#ifndef VARIANT_PROMICRO_NRF52840_H
#define VARIANT_PROMICRO_NRF52840_H

#define VARIANT_MCK (64000000ul)
/* the low-frequency clock from the internal RC: not every clone fits the
 * 32 kHz crystal */
#define USE_LFRC

#include "WVariant.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PINS_COUNT (48)
#define NUM_DIGITAL_PINS (48)
#define NUM_ANALOG_INPUTS (8)
#define NUM_ANALOG_OUTPUTS (0)

/* P0.15: the red LED (user test, V1940 clone); the blue one is the
 * battery charger's status (blinks with no battery), not a GPIO */
#define PIN_LED1 (15)
#define LED_BUILTIN PIN_LED1
#define LED_RED PIN_LED1
#define LED_BLUE PIN_LED1 /* the core's Bluefruit uses a second LED: the same one */
#define LED_CONN PIN_LED1
#define LED_STATE_ON 1

/* P0.13 switches the VCC pin's power (low: on) on the nice!nano; left alone */

/* the SAADC inputs AIN0..AIN7 */
#define PIN_A0 (2)
#define PIN_A1 (3)
#define PIN_A2 (4)
#define PIN_A3 (5)
#define PIN_A4 (28)
#define PIN_A5 (29)
#define PIN_A6 (30)
#define PIN_A7 (31)
static const uint8_t A0 = PIN_A0;
static const uint8_t A1 = PIN_A1;
static const uint8_t A2 = PIN_A2;
static const uint8_t A3 = PIN_A3;
static const uint8_t A4 = PIN_A4;
static const uint8_t A5 = PIN_A5;
static const uint8_t A6 = PIN_A6;
static const uint8_t A7 = PIN_A7;
#define ADC_RESOLUTION 14
#define PIN_AREF PIN_A0
static const uint8_t AREF = PIN_AREF;
/* P0.09 / P0.10 are the NFC antenna pins until UICR says otherwise: the
 * board JSON's -DCONFIG_NFCT_PINS_AS_GPIOS makes the startup code set that
 * (one extra reset the first time) so they work as GPIO (MOSI is P0.10) */
#define PIN_NFC1 (9)
#define PIN_NFC2 (10)

/* Serial1 on the pins a Pro Micro has its UART: TX 006, RX 008 */
#define PIN_SERIAL1_TX (6)
#define PIN_SERIAL1_RX (8)

#define SPI_INTERFACES_COUNT 1
#define PIN_SPI_SCK (32 + 13)
#define PIN_SPI_MOSI (10)
#define PIN_SPI_MISO (32 + 11)
static const uint8_t SS = (32 + 15);
static const uint8_t MOSI = PIN_SPI_MOSI;
static const uint8_t MISO = PIN_SPI_MISO;
static const uint8_t SCK = PIN_SPI_SCK;

#define WIRE_INTERFACES_COUNT 1
#define PIN_WIRE_SDA (17)
#define PIN_WIRE_SCL (20)

#ifdef __cplusplus
}
#endif

#endif
