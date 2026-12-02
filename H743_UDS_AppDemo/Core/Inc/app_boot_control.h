#ifndef APP_BOOT_CONTROL_H
#define APP_BOOT_CONTROL_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
  APP_BOOT_IDLE,       /**< 当前没有待处理的 Bootloader 复位事务。 */
  APP_BOOT_PREPARING,  /**< 正在等待输出安全和 NVM 保存完成；共享请求尚未写入。 */
  APP_BOOT_WAIT_TX,    /**< 安全准备完成，诊断事务等待肯定响应发送确认；尚未写 BootRequest。 */
  APP_BOOT_RESETTING,  /**< 全部条件通过，正在执行不可返回的系统复位。 */
  APP_BOOT_FAILED      /**< 条件撤销或阶段超时，事务已取消。 */
} app_boot_state_t;
/* AppDemo调试条件，默认均false；真实APP应改由电压、输出和NVM驱动更新。 */
extern volatile bool g_app_demo_upgrade_allowed;
extern volatile bool g_app_demo_outputs_safe;
extern volatile bool g_app_demo_nvm_saved;
extern volatile app_boot_state_t g_app_boot_state;
/** 开始请求；diagnostic=true需调用者完成本次响应发送确认；返回非零事务令牌或0。 */
uint32_t AppBoot_Begin(uint32_t reason, bool diagnostic);
/** 仅WAIT_TX阶段的匹配令牌可确认；从主循环转发真实Tx完成事件。 */
void AppBoot_ConfirmResponse(uint32_t token);
/** 诊断传输无法继续时撤销事务并清除共享请求。 */
void AppBoot_Cancel(void);

extern volatile uint32_t g_app_demo_boot_request_reason;

void AppBoot_Task(void);
void AppBoot_RequestBootloader(uint32_t reason);

#endif /* APP_BOOT_CONTROL_H */
