#ifndef WATCHDOG_IF_H
#define WATCHDOG_IF_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief APP侧外部看门狗运行状态快照。
 * @Pro Boot与APP必须采用一致的WDI管理语义，才能在跳转后继续诊断喂狗健康度，并在受控试验中验证
 * 停喂复位。该结构仅保存软件状态，不暴露HAL对象，便于后续APP诊断模块直接复用。
 */
typedef struct
{
  bool initialized;                 /**< 已完成WDI初始化。 */
  bool service_enabled;             /**< 是否允许实际翻转WDI。 */
  bool long_operation_active;       /**< 是否处于显式长操作。 */
  uint32_t feed_count;              /**< 实际WDI跳变次数。 */
  uint32_t inhibited_feed_count;    /**< 停喂时被拒绝的显式请求次数。 */
  uint32_t last_feed_ms;            /**< 最近实际喂狗时刻。 */
  uint32_t max_feed_gap_ms;         /**< 最大喂狗间隔。 */
  uint32_t late_feed_count;         /**< 达到软件预警阈值的次数。 */
} watchdog_status_t;

/** 调试器置true可请求APP停止翻转WDI；正常运行必须保持false。 */
extern volatile bool g_watchdog_fault_injection_stop;

void Watchdog_Init(void);
void Watchdog_Feed(void);
void Watchdog_Task(uint32_t now_ms);
void Watchdog_BeginLongOperation(void);
void Watchdog_EndLongOperation(void);
void Watchdog_SetServiceEnabled(bool enabled);
void Watchdog_GetStatus(watchdog_status_t *status);

#endif /* WATCHDOG_IF_H */
