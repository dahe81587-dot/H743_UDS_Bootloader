#include <assert.h>
#include <stdio.h>

#include "main.h"
#include "watchdog_if.h"

static uint32_t s_now_ms;
static uint32_t s_write_count;
static uint32_t s_toggle_count;

/**
 * @brief 返回由测试用例控制的毫秒时基。
 * @Pro 生产实现依赖HAL Tick判断周期和回绕，主机测试必须能精确推进时间而不能等待真实时钟。本桩返回
 * s_now_ms，使每个边界值都可重复验证，并让Watchdog_Feed记录的时间与Watchdog_Task输入保持一致。
 * 1. 读取测试用例维护的模拟毫秒变量；
 * 2. 原样返回给生产看门狗代码。
 * @return 当前测试设定的毫秒值。
 */
uint32_t HAL_GetTick(void)
{
  return s_now_ms;
}

/**
 * @brief 记录初始化时对WDI确定电平的写操作。
 * @Pro 主机没有STM32 GPIO，本桩核对生产代码仍使用预期端口、PB5掩码和RESET电平，然后累计调用次数；
 * 参数错误立即触发断言，避免测试在错误引脚上仍给出通过结果。
 * 1. 断言端口、引脚和初始电平均符合 WDI 硬件合同；
 * 2. 累计 GPIO 写入次数，供初始化用例检查。
 * @param port 预期为WDI_GPIO_Port哨兵。
 * @param pin 预期为WDI_Pin。
 * @param state 预期为GPIO_PIN_RESET。
 * @return 无返回值。
 */
void HAL_GPIO_WritePin(void *port, uint16_t pin, GPIO_PinState state)
{
  assert(port == WDI_GPIO_Port);
  assert(pin == WDI_Pin);
  assert(state == GPIO_PIN_RESET);
  ++s_write_count;
}

/**
 * @brief 记录一次本应送往STM706的WDI翻转。
 * @Pro 该桩把不可在主机执行的GPIO动作转换为计数器，同时严格检查端口和引脚。周期喂狗、长操作以及
 * 恢复服务都必须使计数增加，而未初始化和停喂状态不得增加，以此证明软件策略真正控制硬件边沿。
 * 1. 断言生产代码使用预期 WDI 端口和引脚；
 * 2. 累计模拟翻转次数，作为真实 GPIO 边沿的替代证据。
 * @param port 预期为WDI_GPIO_Port哨兵。
 * @param pin 预期为WDI_Pin。
 * @return 无返回值。
 */
void HAL_GPIO_TogglePin(void *port, uint16_t pin)
{
  assert(port == WDI_GPIO_Port);
  assert(pin == WDI_Pin);
  ++s_toggle_count;
}

/**
 * @brief 验证阶段5外部看门狗周期、诊断计数、长操作和故障注入策略。
 * @Pro 用例先证明初始化前不会盲目翻转，再检查99/100ms边界；随后制造599ms长操作间隔，确认最大间隔
 * 和迟到计数被记录。最后关闭服务并验证周期及显式Feed都不能碰GPIO，再恢复服务确认立即产生边沿。
 * 该测试只验证软件决策，不能替代PB5波形和STM706真实复位时间测量。
 * 1. 验证初始化前 Feed 不产生边沿；
 * 2. 初始化后检查确定电平、许可和时间基准；
 * 3. 检查 99/100 ms 周期边界；
 * 4. 制造长操作并验证最大间隔与迟到计数；
 * 5. 关闭服务，验证周期和显式 Feed 均被抑制；
 * 6. 恢复服务并确认立即产生边沿，最后输出 PASS。
 * @return 所有断言通过返回0，任一策略偏差由assert终止。
 */
int main(void)
{
  watchdog_status_t status;

  s_now_ms = 10U;
  Watchdog_Feed();
  assert(s_toggle_count == 0U);

  Watchdog_Init();
  Watchdog_GetStatus(&status);
  assert(s_write_count == 1U);
  assert(status.initialized && status.service_enabled);
  assert(status.last_feed_ms == 10U && status.feed_count == 0U);

  s_now_ms = 109U;
  Watchdog_Task(s_now_ms);
  assert(s_toggle_count == 0U);
  s_now_ms = 110U;
  Watchdog_Task(s_now_ms);
  assert(s_toggle_count == 1U);

  s_now_ms = 709U;
  Watchdog_BeginLongOperation();
  Watchdog_GetStatus(&status);
  assert(status.long_operation_active);
  assert(status.max_feed_gap_ms == 599U && status.late_feed_count == 1U);

  s_now_ms = 710U;
  Watchdog_EndLongOperation();
  Watchdog_GetStatus(&status);
  assert(!status.long_operation_active && status.feed_count == 3U);

  g_watchdog_fault_injection_stop = true;
  s_now_ms = 810U;
  Watchdog_Task(s_now_ms);
  Watchdog_Feed();
  Watchdog_GetStatus(&status);
  assert(s_toggle_count == 3U && status.inhibited_feed_count == 1U);
  assert(!status.service_enabled);

  g_watchdog_fault_injection_stop = false;
  Watchdog_SetServiceEnabled(true);
  Watchdog_GetStatus(&status);
  assert(s_toggle_count == 4U && status.service_enabled);
  assert(status.feed_count == 4U && status.last_feed_ms == 810U);

  puts("Stage5 watchdog policy tests: PASS");
  return 0;
}
