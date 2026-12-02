#include "watchdog_if.h"
#include "main.h"

#define WATCHDOG_FEED_PERIOD_MS (100U)
#define WATCHDOG_LATE_FEED_THRESHOLD_MS (500U)

static watchdog_status_t s_watchdog;           /**< APP 外部看门狗的软件状态与运行统计。 */
volatile bool g_watchdog_fault_injection_stop; /**< 调试器置位后请求周期任务停止翻转 WDI。 */

/**
 * @brief 初始化AppDemo外部看门狗输出及周期基准。
 * @Pro APP接管MCU后需要重新建立自己的喂狗节拍，不能假设Bootloader留下的GPIO电平和计时状态有效。
 * 本函数将WDI置为确定低电平并记录当前Tick，让后续周期任务从已知状态开始运行。
 * 1. 读取当前 Tick 作为首次喂狗间隔基准；
 * 2. 把 WDI 输出设置为确定低电平；
 * 3. 初始化服务、长操作及全部运行计数；
 * 4. 保存基准时间并清除故障注入开关。
 * @return 无返回值。
 */
void Watchdog_Init(void)
{
  const uint32_t now_ms = HAL_GetTick();

  HAL_GPIO_WritePin(WDI_GPIO_Port, WDI_Pin, GPIO_PIN_RESET);
  s_watchdog.initialized = true;
  s_watchdog.service_enabled = true;
  s_watchdog.long_operation_active = false;
  s_watchdog.feed_count = 0U;
  s_watchdog.inhibited_feed_count = 0U;
  s_watchdog.last_feed_ms = now_ms;
  s_watchdog.max_feed_gap_ms = 0U;
  s_watchdog.late_feed_count = 0U;
  g_watchdog_fault_injection_stop = false;
}

/**
 * @brief 立即翻转一次外部看门狗WDI引脚。
 * @Pro 外部看门狗通过检测输入边沿确认软件仍有执行能力。本函数先核对初始化与故障注入开关，再记录
 * 实际间隔、最大间隔和迟到次数，最后才翻转PB5；因此后续APP诊断读到的是硬件边沿历史。停喂时只记录
 * 被拒绝请求，不产生虚假的GPIO变化，使故障注入能够验证独立外部复位链路。
 * 1. 检查模块是否已初始化；
 * 2. 服务关闭时只累计被抑制次数，不翻转 WDI；
 * 3. 读取当前 Tick 并计算距上次真实边沿的间隔；
 * 4. 更新最大间隔和迟到次数；
 * 5. 翻转 WDI，保存时间并累计实际喂狗次数。
 * @return 无返回值。
 */
void Watchdog_Feed(void)
{
  uint32_t now_ms;
  uint32_t gap_ms;

  if (!s_watchdog.initialized)
  {
    return;
  }
  if (!s_watchdog.service_enabled)
  {
    ++s_watchdog.inhibited_feed_count;
    return;
  }

  now_ms = HAL_GetTick();
  gap_ms = (uint32_t)(now_ms - s_watchdog.last_feed_ms);
  if (gap_ms > s_watchdog.max_feed_gap_ms)
  {
    s_watchdog.max_feed_gap_ms = gap_ms;
  }
  if (gap_ms >= WATCHDOG_LATE_FEED_THRESHOLD_MS)
  {
    ++s_watchdog.late_feed_count;
  }

  HAL_GPIO_TogglePin(WDI_GPIO_Port, WDI_Pin);
  s_watchdog.last_feed_ms = now_ms;
  ++s_watchdog.feed_count;
}

/**
 * @brief 根据真实毫秒间隔周期性刷新AppDemo外部看门狗。
 * @Pro 主循环执行频率并不固定，因此本函数不按循环次数喂狗，而是比较当前Tick与上次喂狗时刻；达到
 * 100ms后才翻转WDI。无符号减法还能自然处理Tick回绕，避免长时间运行后节拍失效。
 * 1. 检查故障注入开关，置位时关闭看门狗服务；
 * 2. 联合检查初始化、服务许可和经过时间；
 * 3. 达到 100 ms 时调用 Feed，其他情况保持 WDI 不变。
 * @param now_ms 当前HAL毫秒计数。
 * @return 无返回值。
 */
void Watchdog_Task(uint32_t now_ms)
{
  if (g_watchdog_fault_injection_stop)
  {
    Watchdog_SetServiceEnabled(false);
  }

  if (s_watchdog.initialized && s_watchdog.service_enabled &&
      ((uint32_t)(now_ms - s_watchdog.last_feed_ms) >= WATCHDOG_FEED_PERIOD_MS))
  {
    Watchdog_Feed();
  }
}

/**
 * @brief 标记APP长操作开始并在进入阻塞调用前刷新外部看门狗。
 * @Pro APP后续加入NVM保存或耗时诊断例程时，主循环可能暂时不能执行周期任务。本函数与Boot侧保持相同
 * 接口：先置长操作标志再Feed；若被调用的底层函数永久不返回，WDI会自然停止并由STM706复位，而不会
 * 被隐藏在长操作接口内的无限循环持续喂狗。
 * 1. 已初始化时置位 long_operation_active；
 * 2. 调用统一 Feed，在阻塞操作开始前产生一次边沿；
 * 3. 返回调用者执行实际长操作。
 * @return 无返回值。
 */
void Watchdog_BeginLongOperation(void)
{
  if (s_watchdog.initialized)
  {
    s_watchdog.long_operation_active = true;
  }
  Watchdog_Feed();
}

/**
 * @brief 标记APP长操作结束并记录本次阻塞间隔。
 * @Pro 底层操作正常返回后先Feed，让max_feed_gap_ms和late_feed_count得到完整阻塞时长，再清除活动
 * 标志。这样现场诊断能看到接近超时的操作，同时正常返回路径仍及时恢复WDI节拍。
 * 1. 先调用 Feed，记录本次阻塞形成的完整时间间隔；
 * 2. 清除 long_operation_active，恢复普通运行状态。
 * @return 无返回值。
 */
void Watchdog_EndLongOperation(void)
{
  Watchdog_Feed();
  s_watchdog.long_operation_active = false;
}

/**
 * @brief 控制APP是否允许翻转WDI。
 * @Pro 该接口为台架故障注入和调试器调用保留。false使周期与显式喂狗都保持WDI静止，用于证明外部
 * 看门狗能在APP失控时复位MCU；true恢复时立即制造边沿。状态只在RAM中保存，上电初始化总是启用。
 * 1. 检查初始化状态并过滤重复的开关请求；
 * 2. 保存新的服务许可；
 * 3. 恢复服务时立即 Feed，关闭服务时保持 WDI 静止。
 * @param enabled true正常服务，false受控停喂。
 * @return 无返回值。
 * @warning 停用会在真实硬件上触发复位，不应绑定到普通APP诊断命令。
 */
void Watchdog_SetServiceEnabled(bool enabled)
{
  if (!s_watchdog.initialized || (s_watchdog.service_enabled == enabled))
  {
    return;
  }

  s_watchdog.service_enabled = enabled;
  if (enabled)
  {
    Watchdog_Feed();
  }
}

/**
 * @brief 复制APP当前外部看门狗状态。
 * @Pro APP未来实现完整DCM时可通过此接口读取看门狗健康度，而无需访问静态变量或HAL GPIO。结构体值
 * 复制保证调用者只能观察不能篡改内部计数；NULL安全返回便于诊断层处理异常输出地址。
 * 1. 检查输出指针是否有效；
 * 2. 有效时复制完整状态快照，NULL 时不写内存也不改变统计。
 * @param status 输出地址；NULL时不写入。
 * @return 无返回值。
 */
void Watchdog_GetStatus(watchdog_status_t *status)
{
  if (status != NULL)
  {
    *status = s_watchdog;
  }
}
