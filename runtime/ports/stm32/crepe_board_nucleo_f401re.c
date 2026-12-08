/* crepe_board_nucleo_f401re.c - board bring-up and the runtime-owned main()
 * for Nucleo-F401RE (design doc 5, "crepe-runtime provides main").
 *
 * Clock: HSI 16 MHz -> PLL 84 MHz.  USART2 PA2/PA3 @ 115200 (ST-LINK VCP).
 * The user writes user_setup() / user_loop() (both optional).
 * Built with CREPE_ENABLED=0 this is the "no crepe" baseline used by
 * tools/measure_sizes.py, so the size difference is the runtime alone.
 */
#include "crepe.h"
#if defined(CREPE_PORT_STM32) && defined(STM32F401xE) && !defined(CREPE_NO_MAIN)
#include "stm32f4xx_hal.h"

UART_HandleTypeDef crepe_huart2;

__attribute__((weak)) void user_setup(void) {}
__attribute__((weak)) void user_loop(void) {}
#if CREPE_ENABLED
void crepe_port_init(void);
#endif

void SysTick_Handler(void) { HAL_IncTick(); }

static void clock_84mhz(void)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};
    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE2);
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    osc.PLL.PLLM = 16;
    osc.PLL.PLLN = 336;
    osc.PLL.PLLP = RCC_PLLP_DIV4;
    osc.PLL.PLLQ = 7;
    HAL_RCC_OscConfig(&osc);
    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV2;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2);
}

static void uart2_init(void)
{
    GPIO_InitTypeDef g = {0};
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART2_CLK_ENABLE();
    g.Pin = GPIO_PIN_2 | GPIO_PIN_3;
    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF7_USART2;
    HAL_GPIO_Init(GPIOA, &g);
    crepe_huart2.Instance = USART2;
    crepe_huart2.Init.BaudRate = 115200;
    crepe_huart2.Init.WordLength = UART_WORDLENGTH_8B;
    crepe_huart2.Init.StopBits = UART_STOPBITS_1;
    crepe_huart2.Init.Parity = UART_PARITY_NONE;
    crepe_huart2.Init.Mode = UART_MODE_TX_RX;
    crepe_huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    crepe_huart2.Init.OverSampling = UART_OVERSAMPLING_16;
    HAL_UART_Init(&crepe_huart2);
}

int main(void)
{
    HAL_Init();
    clock_84mhz();
    uart2_init();
#if CREPE_ENABLED
    crepe_port_init();
#endif
    user_setup();
    crepe_init(); /* HELLO: manifest hash + features */
    for (;;) {
#if CREPE_ENABLED
        (void)crepe_micros(); /* keep the microsecond count exact (CYCCNT wraps every 51 s) */
#endif
        crepe_poll();
        user_loop();
    }
}

#endif
