#include "app_boot_control.h"
#include "boot_request.h"
#include "watchdog_if.h"
#include "stm32h7xx_hal.h"

volatile uint32_t g_app_demo_boot_request_reason; /**< 业务层排入的非诊断 Boot 请求原因，Task 读取后清零。 */
volatile bool g_app_demo_upgrade_allowed;         /**< 电压与运行条件满足升级要求时由 APP 置位。 */
volatile bool g_app_demo_outputs_safe;            /**< 执行器已经进入安全状态时由 APP 置位。 */
volatile bool g_app_demo_nvm_saved;               /**< 关键运行数据完成持久化时由 APP 置位。 */
volatile app_boot_state_t g_app_boot_state;       /**< APP 安全复位事务的当前可观察状态。 */
static uint32_t s_reason, s_token, s_deadline;    /**< 当前原因、事务令牌和阶段绝对截止 Tick。 */
static bool s_diagnostic, s_confirmed;            /**< 是否需等待诊断响应，以及响应是否真实发送完成。 */

/**
 * @brief 建立APP进入Boot的受控事务，返回关联响应的令牌。
 * 1. 检查是否能进入boot，保存原因和令牌（只有开启诊断才使用），状态转化为挂起
 * @Pro APP需要先验证电压和运行条件，再等待执行器安全及NVM保存，不能在收到诊断请求时直接复位。
 * 本函数在空闲或失败状态接收新请求，清除旧BootRequest和旧确认，产生非零令牌并启动5秒准备期限。
 * diagnostic为true时调用者须等WAIT_TX后发送肯定响应，并在其真实Tx完成后回传令牌；旧事务的
 * 延迟回调因此不会触发新事务复位。该接口由主循环调用，实际执行器和NVM驱动留给具体APP集成。
 * 1. 检查非零原因、升级许可及当前事务必须处于 IDLE 或 FAILED；
 * 2. 清除共享 RAM 中可能残留的旧 BootRequest；
 * 3. 递增事务令牌，回绕为零时再次递增以保留零作为失败值；
 * 4. 保存原因和是否为诊断请求，并清除旧发送确认；
 * 5. 建立 5 秒准备截止时间并切换为 PREPARING；
 * 6. 返回本次非零令牌，供肯定响应 Tx Complete 与事务绑定。
 * @param reason 非零BOOT_REASON原因码。
 * @param diagnostic 是否需要诊断响应发送确认。
 * @return 接受时返回非零令牌，条件不满足或已有事务时返回0。
 */
uint32_t AppBoot_Begin(uint32_t reason, bool diagnostic)
{
	//拒绝建立新事务：1. 没有有效进入 Boot 的理由；2. 当前不允许升级；3. 说明已有一次升级/复位事务正在进行，不能被新请求覆盖。
  if ((reason == BOOT_REASON_NONE) || !g_app_demo_upgrade_allowed ||
      ((g_app_boot_state != APP_BOOT_IDLE) && (g_app_boot_state != APP_BOOT_FAILED)))
    return 0U;

  //清除共享 RAM 中可能遗留的旧 Boot 请求。
  BootRequest_Clear();

  //生成新的事务令牌，之后 CAN 发送完成回调必须带回同一个 token，才能证明“本次事务对应的肯定响应”已真实发出，防止旧回调误确认新事务。
  if (++s_token == 0U) ++s_token; /* 0保留为失败返回值，计数回绕时跳过。 */

  s_reason = reason;

  //保存事务来源：true：诊断触发，必须等UDS响应发送确认；false：普通业务触发，无需等诊断响应。
  s_diagnostic = diagnostic;

 //清除上一次事务遗留的“诊断响应已发送”确认
  s_confirmed = false;

  //准备阶段最多等待 5 秒完成输出安全和 NVM；进入 WAIT_TX 后另计 1 秒响应发送期限。
  s_deadline = HAL_GetTick() + 5000U;

  //状态切换为“正在准备进入 Bootloader”。
  g_app_boot_state = APP_BOOT_PREPARING;
  return s_token;
}

/**
 * @brief 把本次诊断响应发送成功事件关联到升级事务。
 * @Pro 仅“有CAN帧发送过”不足以允许复位；调用者必须保存Begin返回的令牌并将它绑定到本次肯定响应。
 * 本函数只在WAIT_TX且令牌相等时置确认位，提前、重复或旧事务回调不改变流程。调用者须在主循环
 * 转发硬件完成事件，不能在ISR直接操作这组非并发状态。
 * 1. 检查当前事务是否已经进入 WAIT_TX；
 * 2. 检查回传令牌非零且与本次 s_token 完全一致；
 * 3. 条件全部满足时置位 confirmed，其他事件保持事务不变。
 * @param token 本次AppBoot_Begin返回的非零事务令牌。
 * @return 无返回值。
 */
void AppBoot_ConfirmResponse(uint32_t token)
{
  if ((g_app_boot_state == APP_BOOT_WAIT_TX) && (token == s_token) && (token != 0U))
    s_confirmed = true;
}

/**
 * @brief 撤销无法完成响应的 APP 诊断切换事务。
 * @Pro 0x78 无法入队或诊断链故障时，不能让已建立的安全复位事务继续运行。清除跨复位请求
 * 和旧 Tx 确认后转入 FAILED，使迟到的发送完成事件无法再触发复位。
 * 1. 清除共享 BootRequest；
 * 2. 清除本次诊断响应确认；
 * 3. 若事务仍处于准备或等待发送状态，则转为 FAILED。
 * @return 无返回值。
 */
void AppBoot_Cancel(void)
{
  BootRequest_Clear();
  s_confirmed = false;
  if ((g_app_boot_state == APP_BOOT_PREPARING) || (g_app_boot_state == APP_BOOT_WAIT_TX))
    g_app_boot_state = APP_BOOT_FAILED;
}

/**
 * @brief 轮询 APP 中由诊断层或业务层设置的 Bootloader 请求原因。
 * @Pro 量产APP通常先完成诊断肯定响应、NVM保存和执行器安全处理，再请求复位，不能让任意中断直接在
 * 原地跳转Bootloader。本函数作为主循环中的统一执行点，读取一次请求原因，先清除待处理标志，再调用
 * 安全复位入口；当前AppDemo只演示最小链路，后续APP DCM可在满足升级条件后设置该全局原因码。
 * 1. 取得业务层排入的请求原因，非零时先清零全局标志再建立非诊断事务；
 * 2. 仅在 PREPARING 或 WAIT_TX 状态继续执行安全复位状态机；
 * 3. 升级许可撤销或阶段超时时清除共享请求并进入 FAILED；
 * 4. PREPARING 阶段等待输出安全和 NVM 保存完成，再进入 WAIT_TX；
 * 5. WAIT_TX 期间再次核对安全条件，条件丢失则取消事务；
 * 6. 诊断事务继续等待匹配令牌的真实响应确认，非诊断事务无需此条件；
 * 7. 所有门槛通过后喂狗、关中断，紧接复位前写 BootRequest 并执行系统复位。
 * @return 无返回值；没有请求时立即返回。
 */
void AppBoot_Task(void)
{
	//从全局变量读取“业务层要求进入 Bootloader 的原因”
  const uint32_t reason = g_app_demo_boot_request_reason;
  if (reason != BOOT_REASON_NONE)
  {
    g_app_demo_boot_request_reason = BOOT_REASON_NONE;
    AppBoot_RequestBootloader(reason);
  }
  /* 阶段4行为追加：已有@Pro保持原文，实际复位由下面的非阻塞状态机完成。 */
  if ((g_app_boot_state != APP_BOOT_PREPARING) && (g_app_boot_state != APP_BOOT_WAIT_TX))
    return;
  if (!g_app_demo_upgrade_allowed || ((int32_t)(HAL_GetTick() - s_deadline) >= 0))
  {
    BootRequest_Clear(); /* 取消时不得留下下次复位会消费的请求。 */
    g_app_boot_state = APP_BOOT_FAILED;
    return;
  }
  if (g_app_boot_state == APP_BOOT_PREPARING)
  {
    if (!g_app_demo_outputs_safe || !g_app_demo_nvm_saved) return;
    g_app_boot_state = APP_BOOT_WAIT_TX;
    s_deadline = HAL_GetTick() + 1000U;
  }
  if (!g_app_demo_outputs_safe || !g_app_demo_nvm_saved)
  {
    BootRequest_Clear();
    g_app_boot_state = APP_BOOT_FAILED;
    return;
  }
  if (s_diagnostic && !s_confirmed) return;
  g_app_boot_state = APP_BOOT_RESETTING;
  Watchdog_Feed();
  __disable_irq();
  /* 最终响应未确认前不发布跨复位请求；关中断后写入以缩短误复位窗口。 */
  BootRequest_Set(s_reason);
  __DSB();
  NVIC_SystemReset();
}

/**
 * @brief 写入跨复位请求并触发系统复位，使Bootloader接管启动流程。
 * @Pro APP不能直接跳到Bootloader函数地址，因为外设、中断、栈和Cache仍处于APP运行状态。本函数先用
 * BootRequest_Set生成可校验请求，再喂一次外部看门狗、关闭中断并执行数据同步屏障，最后调用系统复位；
 * 复位后BootManager消费reason并留在Bootloader，从而得到接近真实上电的干净硬件环境。
 * 1. 把 reason 作为非诊断请求交给 AppBoot_Begin；
 * 2. Begin 只负责排入受控事务，本函数立即返回；
 * 3. 后续安全条件、BootRequest 写入和系统复位统一由 AppBoot_Task 推进。
 * @param reason BOOT_REASON_* 原因码，用于Bootloader记录进入原因。
 * @return 正常情况下不返回；若复位调用异常返回，则停在永久循环中。
 * @note 上述旧返回描述是历史约定；当前实现只排入事务并立即返回，复位由后续 AppBoot_Task 执行。
 */
void AppBoot_RequestBootloader(uint32_t reason)
{
  /* 阶段4兼容入口：旧@Pro为历史描述；现在仅排入非诊断请求，返回后由Task检查条件并复位。 */
  (void)AppBoot_Begin(reason, false);
}
