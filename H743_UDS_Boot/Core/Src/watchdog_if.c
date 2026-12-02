#include "watchdog_if.h"
#include "main.h"

/** 正常主循环每100ms制造一次WDI边沿，远小于STM706约1.6s标称超时。 */
#define WATCHDOG_FEED_PERIOD_MS (100U)

/** 达到该间隔只记录软件预警，不阻止本次喂狗，也不代表STM706已经复位。 */
#define WATCHDOG_LATE_FEED_THRESHOLD_MS (500U)

/** 单实例运行状态；Boot启动后由Watchdog_Init统一清零并建立时间基准。 */
static watchdog_status_t s_watchdog;

/** 调试器故障注入入口；由周期任务读取，确保链接器保留停喂控制路径。 */
volatile bool g_watchdog_fault_injection_stop;

/**
 * @brief 初始化外部看门狗 WDI 输出和周期基准。
 * @Pro 外部看门狗依赖 WDI 引脚的周期边沿，启动时若电平和时间基准不确定，第一次喂狗间隔可能过短或
 * 过长。本函数把 PB5 置为确定低电平并记录当前毫秒值，为后续周期任务建立统一起点；它不使用阻塞
 * 延时，因此不会妨碍 Bootloader 尽早启动 CAN 诊断。
 * 1. 读取当前 HAL Tick，作为首次喂狗间隔的时间基准；
 * 2. 把 WDI 输出设置为确定的低电平；
 * 3. 初始化服务许可、长操作标志和全部计数器；
 * 4. 保存基准时间并清除调试故障注入开关。
 * @return 无返回值。
 */
void Watchdog_Init(void)
{
  const uint32_t now_ms = HAL_GetTick();

  /* 先固定输出电平，再公布initialized，避免其他路径看到半初始化状态。 */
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
 * @brief 翻转一次 PB5 WDI，为外部看门狗制造有效边沿。
 * @Pro 具体板卡的外部看门狗通过检测 WDI 翻转判断软件仍在运行。本函数只执行一次原子化GPIO翻转，
 * 既可被周期任务调用，也可在耗时Flash操作前后主动调用。阶段5在真正翻转前检查初始化和故障注入
 * 开关，再记录本次间隔、最大间隔和迟到次数；因此DID看到的是实际硬件边沿而不是函数调用次数。
 * 停喂状态下不碰GPIO，只累计被抑制的显式请求，使故意卡死/停喂试验能够真实触发外部复位。
 * 1. 检查模块是否初始化，未初始化时不操作 GPIO；
 * 2. 检查服务许可，停喂时只累计 inhibited_feed_count 并返回；
 * 3. 读取当前 Tick，计算与上次真实 WDI 边沿之间的间隔；
 * 4. 更新历史最大间隔，并在达到迟到阈值时累计 late_feed_count；
 * 5. 翻转 WDI，保存本次时间并累计实际 feed_count。
 * @return 无返回值。
 */
void Watchdog_Feed(void)
{
  uint32_t now_ms;
  uint32_t gap_ms;

  if (!s_watchdog.initialized)
  {
    /* 未初始化时保持WDI静止，防止启动顺序错误产生不可预测边沿。 */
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
 * @brief 按 100 ms 周期自动喂外部看门狗。
 * @Pro 主循环运行速度会随 CAN 流量和刷写状态变化，不能按循环次数决定喂狗。本函数使用调用者提供的
 * 毫秒值计算真实经过时间，到达100ms才翻转WDI并更新基准；无符号差值允许系统Tick回绕，保证长期
 * 运行时周期判断仍然有效。
 * 1. 检查调试故障注入标志，置位时通过统一接口关闭 WDI 服务；
 * 2. 联合检查初始化状态、服务许可和自上次喂狗后的经过时间；
 * 3. 达到 100 ms 周期时调用 Watchdog_Feed 产生一次真实硬件边沿；
 * 4. 周期未到或服务关闭时不改变 WDI。
 * @param now_ms 当前 HAL 毫秒值。
 * @return 无返回值。
 */
void Watchdog_Task(uint32_t now_ms)
{
  if (g_watchdog_fault_injection_stop)
  {
    /* 调试器只需把全局量置true；下一轮主循环即固定WDI并等待外部复位。 */
    Watchdog_SetServiceEnabled(false);
  }

  /* 无符号减法天然支持 now_ms 从 0xFFFFFFFF 回绕到 0。 */
  if (s_watchdog.initialized && s_watchdog.service_enabled &&
      ((uint32_t)(now_ms - s_watchdog.last_feed_ms) >= WATCHDOG_FEED_PERIOD_MS))
  {
    Watchdog_Feed();
  }
}

/**
 * @brief 在进入可能阻塞的底层操作前建立长操作诊断状态并立即喂狗。
 * @Pro STM32 HAL扇区擦除和Flash Word编程在函数内部同步等待，主循环此时无法执行周期喂狗。本函数先
 * 把long_operation_active置位，再调用统一Feed刷新STM706计时器；若底层永久卡死，结束函数不会执行，
 * WDI也会停止变化，由独立外部看门狗把MCU复位。该接口只标记和刷新，不掩盖真实超时故障。
 * 1. 模块已初始化时置位 long_operation_active，向诊断层表明主循环将进入阻塞段；
 * 2. 调用统一 Feed，在底层长操作开始前刷新一次 WDI；
 * 3. 立即返回，由调用者执行 Flash 等可能阻塞的操作。
 * @return 无返回值；未初始化或停喂时Feed按既定安全规则保持WDI不动。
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
 * @brief 在底层长操作返回后立即喂狗并清除长操作标志。
 * @Pro 正常Flash操作完成时需要立刻留下一个WDI边沿，并让诊断状态恢复为普通主循环阶段。本函数先调用
 * Feed记录完整阻塞间隔，再清除long_operation_active；如果间隔超过500ms会形成迟到证据，但仍继续
 * 喂狗。即使受控停喂已开启，标志也会被清除，避免一次已返回的操作永久显示为进行中。
 * 1. 先调用 Watchdog_Feed，记录从长操作开始到返回的完整间隔；
 * 2. 清除 long_operation_active，恢复普通主循环诊断状态。
 * @return 无返回值。
 */
void Watchdog_EndLongOperation(void)
{
  Watchdog_Feed();
  s_watchdog.long_operation_active = false;
}

/**
 * @brief 切换外部看门狗WDI服务开关。
 * @Pro 量产故障验证必须证明“软件不再运行时外部器件真的能复位MCU”，而不能只观察普通波形。本函数
 * 提供受控注入点：false后周期任务和所有显式Feed都不再翻转PB5；true恢复时立即Feed并重建有效边沿。
 * 开关只存在于RAM且上电默认启用，不通过普通UDS服务远程开放，避免误操作造成拒绝服务。
 * 1. 检查模块是否已经初始化，并忽略与当前状态相同的重复请求；
 * 2. 保存新的 service_enabled 状态；
 * 3. 恢复服务时立即调用 Feed 产生新边沿，关闭服务时保持 WDI 静止。
 * @param enabled true恢复正常喂狗，false保持WDI静止以等待外部复位。
 * @return 无返回值。
 * @warning 关闭后STM706约在其硬件超时时间到达时复位系统，只能在台架受控条件下调用。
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
 * @brief 向调用者复制一份一致的外部看门狗软件状态。
 * @Pro UDS层需要报告WDI是否初始化、是否停喂、是否处于长操作以及历史间隔，但不应直接访问本模块的
 * 静态变量。本函数用结构体值复制形成只读快照；NULL被安全忽略，使诊断异常参数不会破坏看门狗。
 * 1. 检查调用者提供的输出地址是否有效；
 * 2. 地址有效时复制完整状态结构，NULL 时不写内存也不改变内部统计。
 * @param status 输出结构体地址，必须指向可写内存；NULL时函数直接返回。
 * @return 无返回值，成功时status获得调用瞬间的软件快照。
 */
void Watchdog_GetStatus(watchdog_status_t *status)
{
  if (status != NULL)
  {
    *status = s_watchdog;
  }
}
