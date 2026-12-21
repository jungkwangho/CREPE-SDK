#include <Arduino.h>
/* Serial is TinyUSB's CDC: named here so PlatformIO builds the library */
#include <Adafruit_TinyUSB.h>
#include <crepe.h>
#include "board.h"

void setup()
{
    pinMode(LED_BUILTIN, OUTPUT); /* P0.15 */
    led(0);
    analogReadResolution(12);
    crepe_begin(115200); /* USB CDC: baud is ignored */
}

void loop()
{
    crepe_poll();
}
