#include <Arduino.h>
#include <crepe.h>
#include "board.h"

void setup()
{
    pinMode(LED_BUILTIN, OUTPUT); /* PC13 */
    pinMode(PA0, INPUT_PULLUP);   /* KEY */
    led(0);
    analogReadResolution(12);
    crepe_begin(115200); /* USB CDC: baud is ignored */
}

void loop()
{
    crepe_poll();
}
