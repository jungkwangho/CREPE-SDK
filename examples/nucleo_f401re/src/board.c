/* Functions callable from `crepe shell` (bound automatically). */
#include <stdint.h>
#include "stm32f4xx_hal.h"

void user_setup(void)
{
    GPIO_InitTypeDef g = {0};
    __HAL_RCC_GPIOA_CLK_ENABLE();
    g.Pin = GPIO_PIN_5; /* LD2 */
    g.Mode = GPIO_MODE_OUTPUT_PP;
    HAL_GPIO_Init(GPIOA, &g);
}

/* LD2 on (1) or off (0). */
void led_on(uint8_t on) { HAL_GPIO_WritePin(GPIOA, GPIO_PIN_5, on ? GPIO_PIN_SET : GPIO_PIN_RESET); }

void delay_ms(uint32_t ms) { HAL_Delay(ms); }

uint32_t uptime_ms(void) { return HAL_GetTick(); }

float scale(float x, float k) { return x * k; }

int64_t mul64(int32_t a, int32_t b) { return (int64_t)a * b; }
