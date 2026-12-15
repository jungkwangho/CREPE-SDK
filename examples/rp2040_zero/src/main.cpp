#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include <crepe.h>
#include "board.h"

/* RP2040-Zero: one WS2812 on GPIO16, usual GRB byte order.  Checked on a real
 * board: with NEO_RGB, rgb(255,0,0) lit green.  Some batches are reported to
 * take RGB; if red and green come out swapped, use NEO_RGB. */
static Adafruit_NeoPixel pixel(1, 16, NEO_GRB + NEO_KHZ800);

// @norpc  (called by rgb() in board.c; bind that one)
extern "C" void board_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    pixel.setPixelColor(0, pixel.Color(r, g, b));
    pixel.show();
    CREPE_TRACE("rgb.brightness", (r + g + b) / 3.0f); /* a [trace] line in the shell */
}

void setup()
{
    pixel.begin();
    pixel.setBrightness(40);
    board_rgb(0, 0, 0);
    crepe_begin(115200); /* USB CDC: the baud rate is ignored */
}

void loop()
{
    crepe_poll();
}
