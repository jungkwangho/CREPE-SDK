/* The mock HAL behind mock/Arduino.h (crepe-sim only, CREPE_SIM): pins and
 * analog inputs in memory, outputs said in LOG frames, inputs set by the
 * shell's %sim (SIM_SET, docs/protocol.md 5.19). */
#ifdef _WIN32
#define NOMINMAX /* Arduino.h has its own min / max */
#define WIN32_LEAN_AND_MEAN /* no rpcndr.h: its boolean is not Arduino's */
#include <windows.h>
#else
#define _POSIX_C_SOURCE 200809L /* clock_gettime, nanosleep under -std=c11 */
#include <time.h>
#endif
#include "crepe.h"
#include "crepe_host.h"
#include "Arduino.h"

#if CREPE_ENABLED && CREPE_SIM

static uint8_t mode_[CREPE_SIM_PINS], out_[CREPE_SIM_PINS], shown_[CREPE_SIM_PINS];
static uint8_t in_[CREPE_SIM_PINS], in_set_[CREPE_SIM_PINS];
static uint16_t adc_[CREPE_SIM_ANALOG];
static int pwm_[CREPE_SIM_PINS];

void pinMode(uint8_t pin, uint8_t mode)
{
    if (pin < CREPE_SIM_PINS)
        mode_[pin] = mode;
}

void digitalWrite(uint8_t pin, uint8_t val)
{
    if (pin >= CREPE_SIM_PINS)
        return;
    val = val != 0;
    if (shown_[pin] != 1 || out_[pin] != val)
        crepe_logf("[sim] pin %u = %s", pin, val ? "HIGH" : "LOW");
    shown_[pin] = 1;
    out_[pin] = val;
}

int digitalRead(uint8_t pin)
{
    if (pin >= CREPE_SIM_PINS)
        return LOW;
    if (in_set_[pin])
        return in_[pin];
    if (mode_[pin] == OUTPUT)
        return out_[pin];
    return mode_[pin] == INPUT_PULLUP ? HIGH : LOW;
}

int analogRead(uint8_t pin)
{
    uint8_t ch = pin >= A0 ? (uint8_t)(pin - A0) : pin;
    return ch < CREPE_SIM_ANALOG ? adc_[ch] : 0;
}

void analogWrite(uint8_t pin, int val)
{
    if (pin >= CREPE_SIM_PINS)
        return;
    if (shown_[pin] != 2 || pwm_[pin] != val)
        crepe_logf("[sim] pin %u = %d (PWM)", pin, val);
    shown_[pin] = 2;
    pwm_[pin] = val;
}

/* one clock, from the simulator's start (review L13): millis() * 1000 is
 * micros() as on a board, until micros() wraps (71 minutes, as there) */
unsigned long micros(void) { return (unsigned long)(uint32_t)crepe_host_micros64(); }

unsigned long millis(void) { return (unsigned long)(crepe_host_micros64() / 1000u); }

void delay(unsigned long ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec t;
    t.tv_sec = (time_t)(ms / 1000u);
    t.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&t, NULL);
#endif
}

void delayMicroseconds(unsigned int us)
{
    uint64_t t0 = crepe_host_micros64();
    while (crepe_host_micros64() - t0 < us) {
    }
}

long map(long x, long in_min, long in_max, long out_min, long out_max)
{
    if (in_max == in_min)
        return out_min;
    return (x - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
}

/* SIM_SET: kind 0 = a digital input's level, 1 = an analog input's value;
 * 0xFF = every input back as nothing set (a new session) */
void crepe_sim_set(uint8_t kind, uint8_t pin, uint16_t value)
{
    if (kind == 0xFF) {
        memset(in_set_, 0, sizeof in_set_);
        memset(adc_, 0, sizeof adc_);
    } else if (kind == 0 && pin < CREPE_SIM_PINS) {
        in_set_[pin] = 1;
        in_[pin] = value != 0;
    } else if (kind == 1 && pin < CREPE_SIM_ANALOG) {
        adc_[pin] = value;
    }
}
#endif
