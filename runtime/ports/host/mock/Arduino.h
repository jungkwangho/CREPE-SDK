/* Arduino.h for crepe-sim: the mock HAL (design doc 10).  The Arduino API a
 * project's C files call, simulated on the PC, so they run with no board:
 *   - outputs show in the shell: digitalWrite(13, HIGH) as "[sim] pin 13 =
 *     HIGH" (when the level changes), analogWrite as "... = 128 (PWM)";
 *   - inputs come from the shell: %sim digital 2 0, %sim analog A0 512.  A
 *     pin the shell has not set reads as its mode says (INPUT_PULLUP: HIGH,
 *     OUTPUT: what was written, INPUT: LOW); analog inputs read 0;
 *   - millis(), micros(), delay() on the PC's clock (delay() holds the
 *     simulator as it holds a board: the shell waits).
 * C only: no Serial and no other C++ class (use crepe_log() / crepe_logf()),
 * and no registers (PORTB |= 1 << 5 cannot be simulated). */
#ifndef CREPE_MOCK_ARDUINO_H
#define CREPE_MOCK_ARDUINO_H
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HIGH 1
#define LOW 0
#define INPUT 0x0
#define OUTPUT 0x1
#define INPUT_PULLUP 0x2
#define LED_BUILTIN 13
/* analog inputs as on an Uno: A0 = 14 .. A7 = 21; analogRead(0) is A0 too */
#define A0 14
#define A1 15
#define A2 16
#define A3 17
#define A4 18
#define A5 19
#define A6 20
#define A7 21
/* analogRead(n): n 0..13 is a channel, 14.. a pin (A0 = 14 .. A15 = 29) */

typedef uint8_t byte;
typedef bool boolean;

void pinMode(uint8_t pin, uint8_t mode);
void digitalWrite(uint8_t pin, uint8_t val);
int digitalRead(uint8_t pin);
int analogRead(uint8_t pin);
void analogWrite(uint8_t pin, int val);
unsigned long millis(void);
unsigned long micros(void);
void delay(unsigned long ms);
void delayMicroseconds(unsigned int us);
long map(long x, long in_min, long in_max, long out_min, long out_max);

#define constrain(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif

#ifdef __cplusplus
}
#endif
#endif
