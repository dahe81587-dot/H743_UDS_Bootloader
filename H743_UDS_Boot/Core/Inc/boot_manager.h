#ifndef BOOT_MANAGER_H
#define BOOT_MANAGER_H

#include <stdint.h>

typedef enum
{
  BOOT_STATE_STAY_REQUESTED = 0,
  BOOT_STATE_STAY_INVALID_APP,
  BOOT_STATE_WAIT_ENTRY_WINDOW,
  BOOT_STATE_JUMPING
} boot_state_t;

extern volatile boot_state_t g_boot_state;
extern volatile uint32_t g_boot_request_reason;

/** 根据 BootRequest 和镜像有效性建立启动状态。 */
void BootManager_Init(void);

/** 推进入口窗口；超时后调用 BootJump_ToApplication()。 */
void BootManager_Task(void);

/** 在入口窗口内请求留在 Boot；@param reason 请求来源。 */
void BootManager_RequestStay(uint32_t reason);

/** 返回当前启动状态。 */
boot_state_t BootManager_GetState(void);

/** 返回最近一次留在 Boot 的原因。 */
uint32_t BootManager_GetRequestReason(void);

/** 返回Boot初始化时、清除硬件标志前保存的RCC->RSR快照。 */
uint32_t BootManager_GetResetStatus(void);

#endif /* BOOT_MANAGER_H */
