#include <Arduino.h>
#include <crepe.h>
#include "board.h"
#include "motor.h"

Motor motor;

namespace util {
/* Twice v (const reference: a value or a variable). */
int32_t twice(const int32_t &v) { return v * 2; }
/* v + 1 into v (reference: give a shell variable, util::bump(n)). */
void bump(int32_t &v) { v++; }
}

/* Print n lines: text outside CREPE frames shows as [log] in the shell. */
void log_burst(uint8_t n)
{
    for (uint8_t i = 0; i < n; i++) {
        Serial.print("line ");
        Serial.println(i);
    }
}

void setup()
{
    pinMode(LED_BUILTIN, OUTPUT);
    crepe_begin(115200); /* USB CDC: the baud rate is ignored */
}

void loop()
{
    crepe_poll();
}
