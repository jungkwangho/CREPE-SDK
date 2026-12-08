#include <Arduino.h>
#include <crepe.h>

void setup()
{
    pinMode(LED_BUILTIN, OUTPUT);
    crepe_begin(115200);
}

void loop()
{
    crepe_poll();
}
