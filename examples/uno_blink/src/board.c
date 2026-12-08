/* Functions callable from `crepe shell` (bound automatically). */
#include <stdint.h>
#include <Arduino.h>

/* Built-in LED on (1) or off (0). */
void led_on(uint8_t on) { digitalWrite(LED_BUILTIN, on ? HIGH : LOW); }

/* Raw 10-bit ADC reading of analog channel ch. */
uint16_t adc_read(uint8_t ch) { return (uint16_t)analogRead(ch); }

/* PWM duty 0..255 on a PWM-capable pin. */
void set_pwm(uint8_t pin, uint8_t duty) { analogWrite(pin, duty); }

void delay_ms(uint16_t ms) { delay(ms); }

uint32_t uptime_ms(void) { return millis(); }
