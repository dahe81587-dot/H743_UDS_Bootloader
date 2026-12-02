#include "app_diag_entry.h"

#include <stdint.h>
#include <string.h>

#include "app_boot_control.h"
#include "boot_contract.h"
#include "fdcan.h"
#include "stm32h7xx_hal.h"

#define APP_DIAG_REQUEST_ID  (0x7E0U) /**< 与 Boot 和 PC 工具一致的物理请求 ID。 */
#define APP_DIAG_RESPONSE_ID (0x7E8U) /**< 与 Boot 和 PC 工具一致的物理响应 ID。 */
#define APP_DIAG_RX_BUDGET  (10U)    /**< 每轮至多处理硬件 FIFO 的十帧，避免饥饿其他任务。 */

static bool s_ready;             /**< FDCAN 过滤、启动均成功后才允许诊断收发。 */
static bool s_active;            /**< 本次 0x10 02 已被 APP 接受并等待最终响应。 */
static bool s_final_queued;      /**< 本次 0x50 02 已进入硬件 FIFO，禁止再次发送。 */
static bool s_final_confirmed;   /**< 已向 AppBoot 报告本次最终响应成功，防止重复确认。 */
static uint32_t s_token;         /**< AppBoot_Begin 返回的非零事务令牌。 */
static uint32_t s_final_tx_mask; /**< 本次 0x50 02 对应的硬件 Tx Buffer 位掩码。 */
static uint32_t s_last_pending_ms; /**< 上次 0x78 入队时刻，供 P2* 期间续报。 */

/**
 * @brief 判断 APP 诊断 CAN 控制器是否仍可发送。
 * @Pro HAL 初始化成功不代表总线正常，尤其 bus-off 后不能用旧 TXBTO 放行复位。
 * 1. 检查模块就绪标志；
 * 2. 读取 FDCAN 协议状态；
 * 3. 只在读取成功且未 bus-off 时返回 true。
 * @return 控制器可用且未 bus-off 时返回 true。
 */
static bool AppDiag_CanOperate(void)
{
  FDCAN_ProtocolStatusTypeDef status = {0};
  return s_ready && (HAL_FDCAN_GetProtocolStatus(&hfdcan1, &status) == HAL_OK) &&
         (status.BusOff == 0U);
}

/**
 * @brief 发送一个最多七字节的 ISO-TP 单帧响应。
 * @Pro APP 只提供编程入口，所有响应都能放在 Classical CAN 的单帧中。统一构造帧头和零填充，
 * 并保留 HAL 分配的 Tx Buffer 掩码，使最终响应可由硬件寄存器单独确认。
 * 1. 检查协议状态、长度和 FIFO 空间；
 * 2. 构造 0x7E8 的八字节 Classical CAN ISO-TP 单帧；
 * 3. 将帧排入 Tx FIFO，失败时返回 false；
 * 4. 若调用者需要，返回 HAL 给出的本次 Tx Buffer 位掩码。
 * @param pdu UDS 响应数据，不能为 NULL。
 * @param length UDS 数据长度，取值 1..7。
 * @param tx_mask 可选的输出位掩码，NULL 表示不追踪发送完成。
 * @return 成功进入硬件 FIFO 返回 true；它本身不证明已发上总线。
 */
static bool AppDiag_Send(const uint8_t *pdu, uint8_t length, uint32_t *tx_mask)
{
  FDCAN_TxHeaderTypeDef header = {0};
  uint8_t frame[8] = {0};
  if ((pdu == NULL) || (length == 0U) || (length > 7U) ||
      !AppDiag_CanOperate() || (HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) == 0U))
    return false;

  frame[0] = length;
  memcpy(&frame[1], pdu, length);
  header.Identifier = APP_DIAG_RESPONSE_ID;
  header.IdType = FDCAN_STANDARD_ID;
  header.TxFrameType = FDCAN_DATA_FRAME;
  header.DataLength = FDCAN_DLC_BYTES_8;
  header.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
  header.BitRateSwitch = FDCAN_BRS_OFF;
  header.FDFormat = FDCAN_CLASSIC_CAN;
  header.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
  if (HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, &header, frame) != HAL_OK)
    return false;
  if (tx_mask != NULL)
    *tx_mask = HAL_FDCAN_GetLatestTxFifoQRequestBuffer(&hfdcan1);
  return true;
}

/**
 * @brief 对一个 UDS 请求返回三字节否定响应。
 * @Pro 无效长度、未支持的服务和不满足升级条件应给 Tester 明确结果，不能静默复位。
 * 1. 构造 0x7F、原请求 SID 和 NRC；
 * 2. 经单帧发送入口排队；发送失败时保持 APP 运行。
 * @param sid 原请求的服务 ID。
 * @param nrc 本次拒绝原因码。
 * @return 无返回值。
 */
static void AppDiag_Reject(uint8_t sid, uint8_t nrc)
{
  const uint8_t pdu[3] = {0x7FU, sid, nrc};
  (void)AppDiag_Send(pdu, sizeof(pdu), NULL);
}

/**
 * @brief 校验目标 CAN 帧并接收一次编程会话请求。
 * @Pro 第二步只开放物理寻址 0x10 02；多帧请求、抑制肯定响应和其他 UDS 服务不属于此入口。
 * 接受后立即发送 0x78，为输出安全和 NVM 保存提供 P2* 时间，最终响应由 Task 在准备完成后发送。
 * 1. 拒绝非标准数据帧、错误 ID/DLC 和空帧；
 * 2. 校验 ISO-TP 单帧长度，错误格式返回 0x13；
 * 3. 拒绝非 0x10 服务，再检查本服务长度、子功能和重复请求；
 * 4. 调用 AppBoot_Begin 建立诊断事务，条件不满足时返回 0x22；
 * 5. 立即发送 0x7F 10 78，排队失败则取消事务，绝不复位。
 * @param header HAL 接收帧头。
 * @param frame 八字节 CAN 数据。
 * @return 无返回值。
 */
static void AppDiag_HandleFrame(const FDCAN_RxHeaderTypeDef *header, const uint8_t frame[8])
{
  uint8_t length;
  uint8_t sid;
  const uint8_t pending[3] = {0x7FU, 0x10U, 0x78U};
  if ((header->IdType != FDCAN_STANDARD_ID) ||
      (header->RxFrameType != FDCAN_DATA_FRAME) ||
      (header->Identifier != APP_DIAG_REQUEST_ID) ||
      (header->DataLength != FDCAN_DLC_BYTES_8))
    return;
  if ((frame[0] & 0xF0U) != 0U)
    return; /* 当前入口只定义单帧；FF/CF 不进入 APP 服务状态机。 */
  length = frame[0] & 0x0FU;
  if ((length == 0U) || (length > 7U))
    return;
  sid = frame[1];
  if (sid != 0x10U)
  {
    AppDiag_Reject(sid, 0x11U);
    return;
  }
  if (length != 2U)
  {
    AppDiag_Reject(sid, 0x13U);
    return;
  }
  if (frame[2] != 0x02U)
  {
    AppDiag_Reject(sid, 0x12U);
    return;
  }
  if (s_active)
  {
    if (!s_final_queued) AppDiag_Reject(sid, 0x21U);
    return;
  }
  s_token = AppBoot_Begin(BOOT_REASON_DIAGNOSTIC, true);
  if (s_token == 0U)
  {
    AppDiag_Reject(sid, 0x22U);
    return;
  }
  s_active = true;
  s_final_queued = false;
  s_final_confirmed = false;
  s_final_tx_mask = 0U;
  if (!AppDiag_Send(pending, sizeof(pending), NULL))
  {
    AppBoot_Cancel();
    s_active = false;
  }
  else
  {
    s_last_pending_ms = HAL_GetTick();
  }
}

/**
 * @brief 启动 APP 侧最小诊断 CAN 入口。
 * @Pro CubeMX 只初始化外设寄存器和管脚；此处再配置精确过滤和全局拒绝，成功启动后才接收请求。
 * 1. 清除旧事务和就绪标志；
 * 2. 配置只接收标准 ID 0x7E0 的掩码过滤器；
 * 3. 拒绝其他及远程帧；
 * 4. 启动 FDCAN，成功后允许主循环轮询。
 * @return 全部配置与启动成功时返回 true；失败时 APP 继续运行但不开放诊断入口。
 */
bool AppDiag_Init(void)
{
  FDCAN_FilterTypeDef filter = {0};
  s_ready = false;
  s_active = false;
  s_final_queued = false;
  s_final_confirmed = false;
  s_final_tx_mask = 0U;
  s_token = 0U;
  s_last_pending_ms = 0U;
  filter.IdType = FDCAN_STANDARD_ID;
  filter.FilterIndex = 0U;
  filter.FilterType = FDCAN_FILTER_MASK;
  filter.FilterConfig = FDCAN_FILTER_TO_RXFIFO0;
  filter.FilterID1 = APP_DIAG_REQUEST_ID;
  filter.FilterID2 = 0x7FFU;
  if (HAL_FDCAN_ConfigFilter(&hfdcan1, &filter) != HAL_OK) return false;
  if (HAL_FDCAN_ConfigGlobalFilter(&hfdcan1, FDCAN_REJECT, FDCAN_REJECT,
                                   FDCAN_REJECT_REMOTE, FDCAN_REJECT_REMOTE) != HAL_OK)
    return false;
  if (HAL_FDCAN_Start(&hfdcan1) != HAL_OK) return false;
  s_ready = true;
  return true;
}

/**
 * @brief 推进 APP 编程入口并确认本次最终响应真正发出。
 * @Pro 接收、状态机和复位确认都在主循环执行；Tx FIFO 入队不是发送完成。本函数只用本次
 * 0x50 02 的 Buffer 位掩码检查 TXBRP/TXBTO，且完成后不再发送新帧，避免复用旧完成位。
 * 1. 未就绪时返回；否则按预算读尽当前合法 CAN 请求；
 * 2. 事务失败时若最终响应已排队则请求取消，否则尝试发 0x22，再清除本地关联；
 * 3. 准备仍在进行时按一秒间隔续发 0x78；
 * 4. APP 安全准备完成时发送 0x50 02 与 P2/P2*；
 * 5. 检查本次 Buffer 已不挂起、成功发送且无 bus-off；
 * 6. 仅在全部成立时把原令牌交回 AppBoot，由下一轮 AppBoot_Task 执行复位。
 * @return 无返回值。
 */
void AppDiag_Task(void)
{
  uint32_t budget = APP_DIAG_RX_BUDGET;
  if (!s_ready) return;
  while ((budget-- != 0U) && (HAL_FDCAN_GetRxFifoFillLevel(&hfdcan1, FDCAN_RX_FIFO0) != 0U))
  {
    FDCAN_RxHeaderTypeDef header = {0};
    /* HAL 按接收 DLC 复制，先提供 64 字节缓冲，再由 HandleFrame 拒绝非 8 字节帧。 */
    uint8_t frame[64] = {0};
    if (HAL_FDCAN_GetRxMessage(&hfdcan1, FDCAN_RX_FIFO0, &header, frame) != HAL_OK)
      break;
    if (!s_final_queued) AppDiag_HandleFrame(&header, frame);
  }
  if (!s_active) return;
  if (g_app_boot_state == APP_BOOT_FAILED)
  {
    if (s_final_queued)
    {
      /* 最终肯定响应可能仍在重发；先请求取消，不能在它后面排一个相反的 NRC。 */
      (void)HAL_FDCAN_AbortTxRequest(&hfdcan1, s_final_tx_mask);
    }
    else
    {
      AppDiag_Reject(0x10U, 0x22U);
    }
    s_active = false;
    s_final_queued = false;
    s_final_confirmed = false;
    s_token = 0U;
    return;
  }
  if ((g_app_boot_state == APP_BOOT_PREPARING) &&
      ((uint32_t)(HAL_GetTick() - s_last_pending_ms) >= 1000U))
  {
    const uint8_t pending[3] = {0x7FU, 0x10U, 0x78U};
    if (AppDiag_Send(pending, sizeof(pending), NULL))
      s_last_pending_ms = HAL_GetTick();
  }
  if ((g_app_boot_state == APP_BOOT_WAIT_TX) && !s_final_queued)
  {
    const uint8_t positive[6] = {0x50U, 0x02U, 0x00U, 0x32U, 0x01U, 0xF4U};
    if (AppDiag_Send(positive, sizeof(positive), &s_final_tx_mask))
    {
      if (s_final_tx_mask == 0U)
      {
        AppBoot_Cancel();
        s_active = false;
        return;
      }
      s_final_queued = true;
    }
  }
  if (s_final_queued && !s_final_confirmed && AppDiag_CanOperate() &&
      ((hfdcan1.Instance->TXBRP & s_final_tx_mask) == 0U) &&
      ((hfdcan1.Instance->TXBTO & s_final_tx_mask) != 0U))
  {
    s_final_confirmed = true;
    AppBoot_ConfirmResponse(s_token);
  }
}
