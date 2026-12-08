#include <Arduino.h>
#include <crepe.h>
#include "board.h"

void setup()
{
    pinMode(BOARD_LED_PIN, OUTPUT);
    led(0);
    crepe_begin(115200); /* Nano: UART baud; Pro Micro: USB CDC, ignored */
}

void loop()
{
    crepe_poll();
}
