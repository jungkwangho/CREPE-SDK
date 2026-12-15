/* crepe_port_stm32.c - STM32Cube HAL port, USART2 (Nucleo ST-LINK VCP).
 *
 * RX: RXNE interrupt pushes bytes into a small ring buffer, crepe_poll()
 * drains it in the main context.  TX: polled register writes.
 * crepe_micros(): DWT cycle counter (Cortex-M3/M4/M7), turned into a
 * microsecond count that wraps at 2^32 like every other port's (the raw
 * CYCCNT wraps every 2^32 cycles, 51 s at 84 MHz; divided, that would be a
 * wrap at 51e6 us and break `crepe_micros() - t0`).  Called at least once per
 * 51 s (the main loop does) it stays exact.  Not from an interrupt: the
 * running state (last_cyc, rem_cyc) is not protected.
 */
#include "crepe.h"
#if defined(CREPE_PORT_STM32) && CREPE_ENABLED
#include "stm32f4xx_hal.h"

#ifndef CREPE_RX_RING
#define CREPE_RX_RING 64 /* power of two */
#endif

static volatile uint8_t ring[CREPE_RX_RING];
static volatile uint8_t head, tail;
static uint32_t cycles_per_us;
static uint32_t last_cyc, rem_cyc, now_us;

void crepe_port_init(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    cycles_per_us = SystemCoreClock / 1000000u;
    USART2->CR1 |= USART_CR1_RXNEIE;
    HAL_NVIC_SetPriority(USART2_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(USART2_IRQn);
}

void USART2_IRQHandler(void)
{
    uint32_t sr = USART2->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE)) {
        uint8_t b = (uint8_t)USART2->DR; /* reading DR also clears ORE */
        uint8_t n = (uint8_t)((head + 1) & (CREPE_RX_RING - 1));
        if ((sr & USART_SR_RXNE) && n != tail) { /* ORE alone: DR holds no new byte */
            ring[head] = b;
            head = n;
        }
    }
}

int16_t crepe_port_getc(void)
{
    uint8_t b;
    if (head == tail)
        return -1;
    b = ring[tail];
    tail = (uint8_t)((tail + 1) & (CREPE_RX_RING - 1));
    return b;
}

void crepe_port_putc(uint8_t b)
{
    while (!(USART2->SR & USART_SR_TXE)) {
    }
    USART2->DR = b;
}

void crepe_port_flush(void) {}

uint32_t crepe_micros(void)
{
    /* with interrupts held off: CREPE_TRACE calls it from interrupts too */
    crepe_irq_t s;
    uint32_t c, us;
    CREPE_IRQ_SAVE(s);
    c = DWT->CYCCNT;
    rem_cyc += c - last_cyc;         /* exact across one CYCCNT wrap */
    last_cyc = c;
    now_us += rem_cyc / cycles_per_us;
    rem_cyc %= cycles_per_us;
    us = now_us;
    CREPE_IRQ_RESTORE(s);
    return us;
}

#endif
