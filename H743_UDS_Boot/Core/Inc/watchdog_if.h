#ifndef WATCHDOG_IF_H
#define WATCHDOG_IF_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief 外部看门狗运行状态快照。
 * @Pro 阶段5需要通过诊断DID区分“正常周期喂狗”“Flash长操作”和“人为停喂”三类现场状态，因此把
 * 分散的计时值整理为只读快照。结构体不包含GPIO寄存器指针，UDS层可以读取它而不反向依赖HAL。
 */
typedef struct
{
  bool initialized;                 /**< 已完成WDI初始电平和时间基准设置。 */
  bool service_enabled;             /**< true允许翻转WDI；false用于受控故障注入。 */
  bool long_operation_active;       /**< 当前正处在一次可能阻塞的Flash操作中。 */
  uint32_t feed_count;              /**< 本次启动以来实际产生的WDI跳变次数。 */
  uint32_t inhibited_feed_count;    /**< 停喂期间被拒绝的显式喂狗请求次数。 */
  uint32_t last_feed_ms;            /**< 最近一次实际WDI跳变的HAL Tick。 */
  uint32_t max_feed_gap_ms;         /**< 已观察到的最大两次喂狗间隔。 */
  uint32_t late_feed_count;         /**< 间隔达到软件预警阈值的次数。 */
} watchdog_status_t;

/**
 * @brief 调试器可写的受控停喂请求，正常运行必须保持false。
 * @warning 置true后主循环将关闭WDI翻转并等待外部看门狗复位。
 */
extern volatile bool g_watchdog_fault_injection_stop;

/** 初始化 PB5 WDI 输出、周期基准和诊断计数。 */
void Watchdog_Init(void);

/** 翻转一次 PB5 WDI，为外部看门狗提供边沿。 */
void Watchdog_Feed(void);

/** 周期喂狗；@param now_ms 当前 HAL 毫秒时基。 */
void Watchdog_Task(uint32_t now_ms);

/** 标记一次长操作开始，并在进入阻塞调用前立即喂狗。 */
void Watchdog_BeginLongOperation(void);

/** 标记一次长操作结束，并在返回上层前立即喂狗。 */
void Watchdog_EndLongOperation(void);

/**
 * @brief 启用或停用WDI翻转服务。
 * @param enabled true恢复喂狗，false故意停止喂狗。
 * @warning false只允许在受控板级故障注入中使用，真实硬件将被外部看门狗复位。
 */
void Watchdog_SetServiceEnabled(bool enabled);

/**
 * @brief 复制当前看门狗状态。
 * @param status 输出地址；NULL时不写入。
 */
void Watchdog_GetStatus(watchdog_status_t *status);

#endif /* WATCHDOG_IF_H */
