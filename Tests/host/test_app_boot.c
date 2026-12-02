#include <assert.h>
#include <stdio.h>
#include "app_boot_control.h"
#include "boot_request.h"
uint32_t test_now, test_resets;
static uint32_t request;
/** @brief 模拟共享请求发布。
 * @Pro 记录请求原因，使测试可检查安全条件和发送确认前后是否正确发布、取消请求。
 * 1. 接收生产状态机准备发布的原因码；
 * 2. 保存到测试变量，供后续断言检查。
 * @param reason 请求原因。
 * @return 无返回值。
 */
void BootRequest_Set(uint32_t reason) { request = reason; }
/** @brief 模拟请求清除。
 * @Pro 取消流程必须清除保留RAM；本桩让测试可以验证超时后无遗留请求。
 * 1. 接收生产代码的清除调用；
 * 2. 把模拟共享请求恢复为 BOOT_REASON_NONE。
 * @return 无返回值。
 */
void BootRequest_Clear(void) { request = 0U; }
/** @brief 模拟喂狗。
 * @Pro 主机没有WDI引脚，仅保留真实状态机对平台服务的调用接口。
 * 1. 接收生产代码的喂狗调用；
 * 2. 不访问主机硬件并立即返回。
 * @return 无返回值。
 */
void Watchdog_Feed(void) { }
/** @brief 验证APP升级事务的条件、令牌、超时与回绕。
 * @Pro 使用真实app_boot_control实现和最少硬件桩，证明无条件许可不会启动，提前或旧令牌不能复位，
 * 安全/NVM满足且发送成功后才发布请求并复位，等待超时清除请求。最后跨uint32_t回绕验证时间判断。
 * 1. 验证无升级许可时请求被拒绝；
 * 2. 验证安全输出和 NVM 未完成前不发布 BootRequest；
 * 3. 验证错误令牌不能复位，匹配令牌才能放行；
 * 4. 验证等待发送超时会取消请求；
 * 5. 在 Tick 回绕附近重复超时测试，并验证条件撤销路径；
 * 6. 验证诊断层主动取消会清除共享请求和旧确认；
 * 7. 全部断言通过后输出 PASS 并返回 0。
 * @return 全部断言通过返回0。
 */
int main(void)
{
  uint32_t token;
  assert(AppBoot_Begin(1U, true) == 0U);
  g_app_demo_upgrade_allowed = true;
  token = AppBoot_Begin(1U, true);
  assert(token != 0U);
  AppBoot_ConfirmResponse(token); /* 提前回调必须无效。 */
  AppBoot_Task();
  assert(request == 0U && test_resets == 0U);
  g_app_demo_outputs_safe = true;
  g_app_demo_nvm_saved = true;
  AppBoot_Task();
  assert(request == 0U && test_resets == 0U);
  AppBoot_ConfirmResponse(token + 1U);
  AppBoot_Task();
  assert(request == 0U && test_resets == 0U);
  AppBoot_ConfirmResponse(token);
  AppBoot_Task();
  assert(request == 1U && test_resets == 1U);
  g_app_boot_state = APP_BOOT_IDLE; /* 模拟复位后软件重新初始化。 */
  token = AppBoot_Begin(2U, true);
  AppBoot_Task();
  test_now += 1000U;
  AppBoot_Task();
  assert(g_app_boot_state == APP_BOOT_FAILED && request == 0U);
  assert(test_resets == 1U);
  test_now = UINT32_MAX - 20U;
  assert(AppBoot_Begin(3U, true) != 0U);
  AppBoot_Task();
  AppBoot_ConfirmResponse(token); /* 上次事务的完成事件。 */
  test_now += 999U;
  AppBoot_Task();
  assert(test_resets == 1U);
  ++test_now;
  AppBoot_Task();
  assert(g_app_boot_state == APP_BOOT_FAILED && request == 0U);
  assert(AppBoot_Begin(4U, false) != 0U);
  g_app_demo_upgrade_allowed = false;
  AppBoot_Task();
  assert(request == 0U && test_resets == 1U);
  g_app_demo_upgrade_allowed = true;
  token = AppBoot_Begin(2U, true);
  assert(token != 0U);
  AppBoot_Task();
  assert(request == 0U);
  AppBoot_Cancel();
  AppBoot_ConfirmResponse(token);
  AppBoot_Task();
  assert(request == 0U && g_app_boot_state == APP_BOOT_FAILED && test_resets == 1U);
  puts("Stage4 APP coordination tests: PASS");
  return 0;
}
