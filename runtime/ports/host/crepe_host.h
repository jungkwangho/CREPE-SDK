#ifndef CREPE_HOST_H
#define CREPE_HOST_H
/* host-only helpers available to logic code built into crepe-sim */
#include <stdint.h>
void crepe_host_print(const char *s);
/* µs since the simulator started (crepe_micros() is its low 32 bits) */
uint64_t crepe_host_micros64(void);
#endif
