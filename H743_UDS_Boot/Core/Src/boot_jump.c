#include "boot_jump.h"
#include "fdcan_channel.h"
#include "watchdog_if.h"
#include "../../../Shared/Inc/boot_contract.h"
#include "stm32h7xx_hal.h"
#include <stdint.h>

typedef void (*application_entry_t)(void); /**< APP Reset_Handler 的无参数、无返回值函数指针类型。 */

/**
 * @brief 清理 Bootloader 运行环境并跳转到 APP Reset_Handler。
 * @Pro Bootloader 和 APP 是两个独立链接的程序，但跳转时 MCU 不会像上电复位那样自动恢复外设、
 * 中断和 Cache 状态。本函数因此负责建立一条受控的“软件交接”路径：读取 APP 向量表中的 MSP 与
 * Reset_Handler，停止 FDCAN 和 SysTick，关闭并清除 NVIC 中断，处理 Cache，切换 VTOR 和主栈，
 * 最后调用 APP 入口。这样可以避免 APP 在继承 Bootloader 残留状态后出现随机中断、错误取指或栈损坏。
 * 1. 从 APP 向量表读取初始 MSP 和 Reset_Handler，并把入口地址转换为函数指针；
 * 2. 最后喂一次外部看门狗并关闭全局中断，阻止清理期间再次进入 Boot 中断；
 * 3. 停止并反初始化 FDCAN，关闭 SysTick，清除挂起的 SysTick 与 PendSV；
 * 4. 遍历 NVIC 的 8 组寄存器，关闭并清除全部外部中断；
 * 5. 按实际启用状态清理并关闭 D-Cache，再关闭 I-Cache；
 * 6. 反初始化 HAL，把 VTOR、屏蔽寄存器、CONTROL 和 MSP 切换到 APP 所需状态；
 * 7. 执行同步屏障、重新允许中断并调用 APP Reset_Handler；
 * 8. 若 APP 入口异常返回，则进入永久循环，避免继续执行已经失效的 Boot 上下文。
 * @return 正常情况下不返回；APP 错误返回时进入永久循环。
 * @pre 调用前必须由 ImageManager_IsApplicationValid() 确认镜像有效。
 */
void BootJump_ToApplication(void)
{
  const uint32_t application_stack =
      *(const volatile uint32_t *)APP_FLASH_BASE_ADDRESS;
  const uint32_t application_reset =
      *(const volatile uint32_t *)(APP_FLASH_BASE_ADDRESS + sizeof(uint32_t));
  const application_entry_t application_entry =
      (application_entry_t)application_reset;
  uint32_t index; /**< 遍历 NVIC 中断使能与挂起寄存器组的下标。 */

  /* 先喂狗并全局关中断，避免清理外设过程中被 Boot IRQ 再次打断。 */
  Watchdog_Feed();
  __disable_irq();

  (void)FdcanChannel_StopAndDeInit();
  HAL_SuspendTick();
  SysTick->CTRL = 0U;
  SysTick->LOAD = 0U;
  SysTick->VAL = 0U;
  SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;

  /* H743 最多 240 个外部中断；8 组 32-bit 寄存器覆盖全部 NVIC 位。 */
  for (index = 0U; index < 8U; ++index)
  {
    NVIC->ICER[index] = 0xFFFFFFFFUL;
    NVIC->ICPR[index] = 0xFFFFFFFFUL;
  }

  if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U)
  {
    SCB_CleanDCache();
    SCB_DisableDCache();
  }
  if ((SCB->CCR & SCB_CCR_IC_Msk) != 0U)
  {
    SCB_DisableICache();
  }

  HAL_DeInit();
  /* VTOR 改到 APP 后，后续中断向量才会从 APP 向量表读取。 */
  SCB->VTOR = APP_FLASH_BASE_ADDRESS;
  __set_BASEPRI(0U);
  __set_FAULTMASK(0U);
  __set_CONTROL(0U);
  __set_MSP(application_stack);
  __DSB();
  __ISB();
  __enable_irq();
  application_entry();

  /* Reset_Handler 按设计永不返回；返回说明 APP 启动合同已经破坏。 */
  for (;;)
  {
  }
}
