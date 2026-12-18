/* The Arduino API with no board: crepe-sim's mock HAL (Arduino.h from
 * runtime/ports/host/mock).  Outputs show as "[sim] pin 13 = HIGH"; inputs
 * come from the shell: %sim digital 2 0 presses the button, %sim analog A0
 * 512 turns the knob halfway. */
#include <Arduino.h>

/* Blink the LED n times, ms on and ms off. */
void blink(uint8_t n, uint16_t ms)
{
    pinMode(LED_BUILTIN, OUTPUT);
    for (uint8_t i = 0; i < n; i++) {
        digitalWrite(LED_BUILTIN, HIGH);
        delay(ms);
        digitalWrite(LED_BUILTIN, LOW);
        delay(ms);
    }
}

/* The button on pin 2 (to GND, pull-up on): 1 while pressed. */
uint8_t button(void)
{
    pinMode(2, INPUT_PULLUP);
    return digitalRead(2) == LOW;
}

/* The knob on A0, 0..100 %. */
uint8_t knob_percent(void) { return (uint8_t)map(analogRead(A0), 0, 1023, 0, 100); }

/* PWM on pin 9, 0..255. */
void dim(uint8_t level) { analogWrite(9, level); }

/* Counts *n up `times` times, `ms` apart: a long call whose progress the
 * shell's %watch sees while it runs (the simulator runs calls on a thread
 * of its own, as ESP-IDF and Zephyr boards do). */
void count_slowly(int32_t *n, uint8_t times, uint16_t ms)
{
    for (uint8_t i = 0; i < times; i++) {
        delay(ms);
        (*n)++;
    }
}
