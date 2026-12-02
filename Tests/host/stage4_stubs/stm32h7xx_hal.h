#ifndef STAGE4_HAL_STUB_H
#define STAGE4_HAL_STUB_H
#include <stdint.h>
extern uint32_t test_now, test_resets;
/* 仅用于主机测试：时钟可控，复位记录次数而不终止进程。 */
#define HAL_GetTick() (test_now)
#define HAL_GetUIDw0() (1U)
#define HAL_GetUIDw1() (2U)
#define NVIC_SystemReset() (++test_resets)
#define __disable_irq() ((void)0)
#define __DSB() ((void)0)
#endif
