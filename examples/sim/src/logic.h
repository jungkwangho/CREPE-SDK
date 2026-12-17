#ifndef LOGIC_H
#define LOGIC_H
#include <stdint.h>

typedef uint8_t pin_t;

/* structs the shell can build, pass and read back */
typedef struct {
    int16_t x;
    int16_t y;
} point_t;

struct sensor {
    uint8_t id;
    float temp;
    char name[8];
    uint16_t hist[3];
    point_t pos;
};

/* pointer fields: a string in, a buffer the function writes (protocol.md 7.6) */
typedef struct {
    const char *name;
    uint8_t level;
    char *out;
} msg_t;

void trace_steps(uint8_t n);

#endif
