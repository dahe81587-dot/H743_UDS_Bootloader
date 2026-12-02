/**
 * @brief APP 最小诊断入口的纯主机桩。
 * @Pro 这里用可控 FDCAN 寄存器和 Tx/Rx FIFO 模拟关键时序，验证响应归属与失败不复位；
 * 真实 CAN ACK、复位电气时序、执行器和 NVM 仍须实板测试。
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "app_diag_entry.h"
#include "app_boot_control.h"
#include "fdcan.h"

static FDCAN_GlobalTypeDef registers;
FDCAN_HandleTypeDef hfdcan1 = {&registers};
volatile app_boot_state_t g_app_boot_state;
volatile bool g_app_demo_upgrade_allowed;
volatile bool g_app_demo_outputs_safe;
volatile bool g_app_demo_nvm_saved;
volatile uint32_t g_app_demo_boot_request_reason;
static uint32_t now_ms, bus_off, last_token, confirmed_token, cancel_count, tx_free, abort_count;
static uint8_t received[8], sent[16][8];
static unsigned rx_count, sent_count;

uint32_t AppBoot_Begin(uint32_t reason, bool diagnostic)
{
  assert(reason == 2U && diagnostic);
  if (!g_app_demo_upgrade_allowed) return 0U;
  g_app_boot_state = APP_BOOT_PREPARING;
  return ++last_token;
}
void AppBoot_ConfirmResponse(uint32_t token) { confirmed_token = token; }
void AppBoot_Cancel(void) { ++cancel_count; g_app_boot_state = APP_BOOT_FAILED; }
void AppBoot_Task(void) {}
void AppBoot_RequestBootloader(uint32_t reason) { (void)reason; }
uint32_t HAL_GetTick(void) { return now_ms; }
HAL_StatusTypeDef HAL_FDCAN_GetProtocolStatus(const FDCAN_HandleTypeDef *h, FDCAN_ProtocolStatusTypeDef *s)
{ (void)h; s->BusOff = bus_off; return HAL_OK; }
uint32_t HAL_FDCAN_GetTxFifoFreeLevel(const FDCAN_HandleTypeDef *h) { (void)h; return tx_free; }
HAL_StatusTypeDef HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef *h, const FDCAN_TxHeaderTypeDef *t, const uint8_t *data)
{
  assert(h == &hfdcan1 && t->Identifier == 0x7E8U && t->DataLength == 8U);
  assert(sent_count < 16U);
  memcpy(sent[sent_count++], data, 8U);
  registers.TXBTO = 0U;
  registers.TXBRP = 1U;
  return HAL_OK;
}
uint32_t HAL_FDCAN_GetLatestTxFifoQRequestBuffer(const FDCAN_HandleTypeDef *h) { (void)h; return 1U; }
HAL_StatusTypeDef HAL_FDCAN_ConfigFilter(FDCAN_HandleTypeDef *h, const FDCAN_FilterTypeDef *f)
{ assert(h == &hfdcan1 && f->FilterID1 == 0x7E0U && f->FilterID2 == 0x7FFU); return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_ConfigGlobalFilter(FDCAN_HandleTypeDef *h, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{ (void)h; (void)a; (void)b; (void)c; (void)d; return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_Start(FDCAN_HandleTypeDef *h) { assert(h == &hfdcan1); return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_AbortTxRequest(FDCAN_HandleTypeDef *h, uint32_t mask)
{ assert(h == &hfdcan1 && mask == 1U); ++abort_count; return HAL_OK; }
uint32_t HAL_FDCAN_GetRxFifoFillLevel(const FDCAN_HandleTypeDef *h, uint32_t fifo)
{ (void)h; (void)fifo; return rx_count; }
HAL_StatusTypeDef HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef *h, uint32_t fifo, FDCAN_RxHeaderTypeDef *header, uint8_t *data)
{
  (void)h; (void)fifo;
  assert(rx_count == 1U);
  *header = (FDCAN_RxHeaderTypeDef){.Identifier=0x7E0U,.IdType=FDCAN_STANDARD_ID,
                                     .RxFrameType=FDCAN_DATA_FRAME,.DataLength=8U};
  memcpy(data, received, 8U);
  rx_count = 0U;
  return HAL_OK;
}
/**
 * @brief 复位一个软件测试用例的硬件与事务桩状态。
 * @Pro 每个场景独立运行，避免旧 Tx 完成位或令牌跨场景污染结论。
 * 1. 清除寄存器、帧和计数；
 * 2. 恢复模拟的升级许可和发送空间；
 * 3. 重建 APP 诊断入口并断言初始化成功。
 * @return 无返回值；初始化失败时断言终止。
 */
static void reset_fixture(void)
{
  memset(&registers, 0, sizeof(registers));
  memset(sent, 0, sizeof(sent));
  memset(received, 0, sizeof(received));
  sent_count = rx_count = now_ms = bus_off = last_token = confirmed_token = cancel_count = 0U;
  abort_count = 0U;
  tx_free = 1U;
  g_app_boot_state = APP_BOOT_IDLE;
  g_app_demo_upgrade_allowed = true;
  assert(AppDiag_Init());
}
/**
 * @brief 注入一帧物理 UDS 请求并推进诊断任务。
 * @Pro 主机桩无需 CAN 控制器，直接放入 FIFO 模拟接收，测试生产入口的路由和响应。
 * 1. 填写 PCI、SID 与子功能；
 * 2. 标记硬件 FIFO 有一帧；
 * 3. 调用真实 AppDiag_Task 消费请求。
 * @param pci ISO-TP 单帧长度字段。
 * @param sid UDS 服务 ID。
 * @param sub UDS 子功能或首个参数。
 * @return 无返回值。
 */
static void request(uint8_t pci, uint8_t sid, uint8_t sub)
{
  received[0] = pci; received[1] = sid; received[2] = sub;
  rx_count = 1U;
  AppDiag_Task();
}
/**
 * @brief 执行 APP 诊断入口的关键正反向时序断言。
 * @Pro 覆盖待处理、最终响应、本次 Tx 完成、bus-off、错误请求、许可拒绝和取消；
 * 以真实源文件编译，避免把测试模型自身行为误当作生产实现。
 * 1. 验证正常事务只在最终 Tx 成功后回传令牌；
 * 2. 验证非法请求和条件不足均不会建立复位事务；
 * 3. 验证 bus-off、准备失败和最终响应取消分支；
 * 4. 全部断言通过后输出 PASS。
 * @return 全部断言通过返回 0。
 */
int main(void)
{
  reset_fixture();
  request(2U, 0x10U, 2U);
  assert(sent_count == 1U && sent[0][0] == 3U && sent[0][1] == 0x7FU && sent[0][3] == 0x78U);
  assert(confirmed_token == 0U);
  now_ms = 1000U;
  AppDiag_Task();
  assert(sent_count == 2U && sent[1][3] == 0x78U);
  g_app_boot_state = APP_BOOT_WAIT_TX;
  registers.TXBTO = 1U; /* 旧 pending 完成位必须在提交最终响应时失效。 */
  AppDiag_Task();
  assert(sent_count == 3U && sent[2][0] == 6U && sent[2][1] == 0x50U && sent[2][2] == 2U);
  assert(confirmed_token == 0U);
  AppDiag_Task();
  assert(confirmed_token == 0U); /* 仅排队或仍挂起不复位。 */
  registers.TXBRP = 0U; registers.TXBTO = 1U;
  AppDiag_Task();
  assert(confirmed_token == last_token && confirmed_token != 0U);

  reset_fixture();
  request(3U, 0x10U, 2U);
  assert(sent_count == 1U && sent[0][3] == 0x13U && last_token == 0U);
  reset_fixture();
  request(3U, 0x22U, 0xF1U);
  assert(sent_count == 1U && sent[0][2] == 0x22U && sent[0][3] == 0x11U);
  reset_fixture();
  request(2U, 0x10U, 3U);
  assert(sent_count == 1U && sent[0][3] == 0x12U && last_token == 0U);
  reset_fixture();
  g_app_demo_upgrade_allowed = false;
  request(2U, 0x10U, 2U);
  assert(sent_count == 1U && sent[0][3] == 0x22U && last_token == 0U);

  reset_fixture();
  tx_free = 0U;
  request(2U, 0x10U, 2U);
  assert(sent_count == 0U && cancel_count == 1U && confirmed_token == 0U);

  reset_fixture();
  request(2U, 0x10U, 2U);
  g_app_boot_state = APP_BOOT_WAIT_TX;
  AppDiag_Task();
  registers.TXBRP = 0U; registers.TXBTO = 1U; bus_off = 1U;
  AppDiag_Task();
  assert(confirmed_token == 0U);

  reset_fixture();
  request(2U, 0x10U, 2U);
  g_app_boot_state = APP_BOOT_FAILED;
  AppDiag_Task();
  assert(sent_count == 2U && sent[1][3] == 0x22U && confirmed_token == 0U);
  reset_fixture();
  request(2U, 0x10U, 2U);
  g_app_boot_state = APP_BOOT_WAIT_TX;
  AppDiag_Task();
  g_app_boot_state = APP_BOOT_FAILED;
  AppDiag_Task();
  assert(abort_count == 1U && sent_count == 2U && confirmed_token == 0U);
  puts("APP diagnostic host cases: PASS");
  return 0;
}
