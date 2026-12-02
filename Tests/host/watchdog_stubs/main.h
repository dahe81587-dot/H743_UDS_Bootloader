#ifndef WATCHDOG_TEST_MAIN_H
#define WATCHDOG_TEST_MAIN_H

#include <stdint.h>

/** 主机测试只需要区分复位和置位，本用例仅使用GPIO_PIN_RESET。 */
typedef enum
{
  GPIO_PIN_RESET = 0,
  GPIO_PIN_SET
} GPIO_PinState;

/** 使用非NULL哨兵代表真实工程中的PB5 GPIO端口。 */
#define WDI_GPIO_Port ((void *)1)
#define WDI_Pin       (0x0020U)

uint32_t HAL_GetTick(void);
void HAL_GPIO_WritePin(void *port, uint16_t pin, GPIO_PinState state);
void HAL_GPIO_TogglePin(void *port, uint16_t pin);

#endif /* WATCHDOG_TEST_MAIN_H */
