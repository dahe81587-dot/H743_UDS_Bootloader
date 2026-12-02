#include "iso14229_stm32_fdcan.h"

#include <string.h>

#include "can_if.h"

#define ISO_TP_PCI_TYPE_MASK   (0xF0U)//取data第一个byte的高四位
#define ISO_TP_PCI_SF          (0x00U)
#define ISO_TP_PCI_FF          (0x10U)
#define ISO_TP_PCI_CF          (0x20U)
#define ISO_TP_PCI_FC          (0x30U)
#define ISO_TP_FC_CTS          (0x00U)//可以继续发送连续帧
#define ISO_TP_FC_WAIT         (0x01U)//等待FC，如果超过最大等待数量，报错
#define ISO_TP_FC_OVERFLOW     (0x02U)//
#define ISO_TP_MAX_WAIT_FRAMES (3U)

/**
 * @brief 使用有符号差值判断 uint32_t 毫秒截止时间是否到达。
 * @Pro ISO-TP的N_Bs、N_Cr和STmin定时器都基于会回绕的32位毫秒计数，直接使用now>=deadline会在
 * 0xFFFFFFFF回到0后判断错误。本函数把无符号差值解释为有符号数，只要单次间隔小于2^31毫秒，正数
 * 就表示已经越过截止点，所有收发超时共用这一回绕安全规则。
 * 1. 用无符号减法计算当前 Tick 与截止 Tick 的差值；
 * 2. 把差值转换为 int32_t，以最高位判断截止点位于过去还是未来；
 * 3. 差值非负时返回 true，函数本身不改变任何 ISO-TP 状态。
 * @param now 当前时间。
 * @param deadline 截止时间。
 * @return 到期返回 true。
 * @note 该写法在时间计数器回绕时仍有效，前提是间隔小于 2^31 ms。
 */
static bool IsoTp_TimeExpired(uint32_t now, uint32_t deadline)
{
  return ((int32_t)(now - deadline) >= 0);
}

/**
 * @brief 把 8 字节 ISO-TP N_PDU 封装为固定 0x7E8 CAN 帧。
 * 1. 接收一个8字节长度的数组变量
 * 2. 打包成为一个满足can_if_frame_t结构体的frame实例，并通过CanIf_Transmit(&frame)函数发送；
 * @Pro 上层ISO-TP状态机只处理协议控制信息和8字节payload，不应接触HAL报文头。本函数创建项目固定
 * 响应ID 0x7E8的CanIf帧并复制全部8字节，再由CanIf完成DLC和控制器发送；发送失败会原样返回给调用者，
 * 使流控帧、单帧和连续帧使用一致的硬件出口。
 * 1. 创建固定响应 ID、固定 8 字节长度的 CanIf 帧；
 * 2. 把完整 ISO-TP N_PDU 复制到帧数据区；
 * 3. 调用 CanIf_Transmit，并把硬件接管结果原样返回状态机。
 * @param data 完整 8 字节数据。
 * @return CanIf 成功接管帧时返回 true。
 */
static bool IsoTp_SendCan(const uint8_t data[CAN_IF_FRAME_DATA_SIZE])
{
  can_if_frame_t frame = {
    .id = CAN_IF_RESPONSE_ID,
    .length = CAN_IF_FRAME_DATA_SIZE
  };//1. 创建固定响应 ID、固定 8 字节长度的 CanIf 帧；
  memcpy(frame.data, data, CAN_IF_FRAME_DATA_SIZE);// 2. 把完整 ISO-TP N_PDU 复制到帧数据区；
  return CanIf_Transmit(&frame);//3. 调用 CanIf_Transmit，并把硬件接管结果原样返回状态机。
}

/**
 * @brief 记录不可恢复的 transport 错误并停止当前收发状态机。
 * @Pro 序号、长度、超时或CAN发送错误出现后，继续沿用原偏移和等待标志会把后续帧拼入损坏报文。本
 * 函数保存最近错误并同时终止接收、发送和等待FC状态，把transport恢复到可接收下一条新请求的边界，
 * 同时让poll通过UDS_TP_ERR向iso14229报告本次失败。
 * 1. 保存最近一次不可恢复的具体错误类型；
 * 2. 清除接收进行标志，终止当前重组上下文；
 * 3. 清除发送进行及等待 FC 标志，终止当前分段发送；
 * 4. 保留错误供下一次 poll 通过 UDS_TP_ERR 报告。
 * @param tp transport 实例。
 * @param error 具体错误类型。
 * @return 无返回值。
 */
static void IsoTp_SetError(iso14229_stm32_fdcan_t *tp, iso_tp_error_t error)
{
  tp->last_error = error;
  tp->rx_in_progress = false;
  tp->tx_in_progress = false;
  tp->tx_wait_fc = false;
}

/**
 * @brief 向 Tester 发送 CTS/WAIT/Overflow FlowControl。
 * @Pro ECU接收FirstFrame或达到BlockSize后必须告诉Tester能否继续以及发送节拍。本函数构造FC帧的FS、
 * BS和STmin字段并通过统一CAN出口发送；如果FC本身无法发送，立即把transport标记为CAN_TX错误，避免
 * 接收状态机继续等待Tester发送本不应到来的CF。
 * 1. 创建全零 8 字节 FC 帧；
 * 2. 填写 FlowStatus、项目 BlockSize 和 STmin；
 * 3. 通过统一 CAN 出口发送；
 * 4. 发送失败时记录 CAN_TX 错误并返回 false，成功时返回 true。
 * @param tp transport 实例。
 * @param flow_status FC 的低 4 位 FS。
 * @return 发送成功返回 true。
 */
static bool IsoTp_SendFlowControl(iso14229_stm32_fdcan_t *tp, uint8_t flow_status)
{
  uint8_t frame[CAN_IF_FRAME_DATA_SIZE] = {0};//1. 创建全零 8 字节 FC 帧；
  frame[0] = (uint8_t)(ISO_TP_PCI_FC | flow_status);//2. 填写 FlowStatus、项目 BlockSize 和 STmin；
  frame[1] = ISO_TP_BLOCK_SIZE;
  frame[2] = ISO_TP_STMIN_MS;
  if (!IsoTp_SendCan(frame))//3. 通过统一 CAN 出口发送；
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_CAN_TX);//4. 发送失败时记录 CAN_TX 错误并返回 false，成功时返回 true。
    return false;
  }
  return true;
}

/**
 * @brief 解析 ISO-TP SingleFrame 并直接形成完整 UDS 报文。
 * 1. 从 can_if_frame_t frame，frame.data[0]中获取length，拆解payload
 * 2. 更新size、offset、progress和complete
 * @Pro 7字节以内的UDS报文不需要多帧上下文。本函数从PCI低四位取得长度，拒绝零长度、超过单帧容量
 * 或上一条报文尚未被上层取走的情况，然后复制payload并一次性置rx_complete；这防止新SF覆盖尚未
 * 消费的数据，也避免非法长度进入iso14229解析器。
 * 1. 从 PCI 低四位解析单帧有效负载长度；
 * 2. 拒绝零长度、超过 7 字节或已有完整报文未消费的情况；
 * 3. 把 data[1] 起的 payload 复制到接收缓冲；
 * 4. 设置总长和偏移，结束分段接收并置位 rx_complete。
 * @param tp transport 实例。
 * @param data 8 字节 CAN payload。
 * @return 无返回值，结果保存在 tp->rx_buffer/rx_complete。
 */
static void IsoTp_HandleSingleFrame(iso14229_stm32_fdcan_t *tp, const uint8_t *data)
{
  size_t length = (size_t)(data[0] & 0x0FU); /**< 从 SF PCI 低四位取得的 payload 长度。 */
  if ((length == 0U) || (length > 7U) || tp->rx_complete)//2. 拒绝零长度、超过 7 字节或已有完整报文未消费的情况；
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_PROTOCOL);
    return;
  }
  memcpy(tp->rx_buffer, &data[1], length);//3. 把 data[1] 起的 payload 复制到接收缓冲；
  tp->rx_size = length;//4. 设置总长和偏移，结束分段接收并置位 rx_complete。
  tp->rx_offset = length;
  tp->rx_in_progress = false;
  tp->rx_complete = true;
}

/**
 * @brief 解析 FirstFrame、保存总长度并回复第一帧 CTS。
 * 1. 获取FF的12位表示报文长度的数值
 * 2. 拆包后，将payload填充至rx_buffer
 * 3. 更新缓冲区总长，偏移，cf的sn，CR时间和rx_in_progress
 * @Pro 大于7字节的UDS请求以FF声明12位总长度并携带前6字节。本函数拒绝本应使用SF的长度、超过静态
 * 256字节缓冲的报文和未消费报文覆盖，合法时初始化偏移、期望SN、块计数及N_Cr截止时间，最后发送
 * CTS明确允许Tester继续；超长请求先回复Overflow再终止接收。
 * 1. 从 FF PCI 和第二字节组合 12 位总长度；
 * 2. 拒绝应使用 SF、超过静态容量或覆盖未消费报文的长度；
 * 3. 非法时先尝试发送 Overflow FC，再记录溢出错误；
 * 4. 合法时复制 FF 自带的前 6 字节，并初始化总长、偏移、SN 和块计数；
 * 5. 启动 N_Cr 接收截止时间并置位 rx_in_progress；
 * 6. 发送 CTS，允许 Tester 开始发送连续帧。
 * @param tp transport 实例。
 * @param data 8 字节 CAN payload。
 * @param now 当前毫秒时基。
 * @return 无返回值。
 */
static void IsoTp_HandleFirstFrame(iso14229_stm32_fdcan_t *tp, const uint8_t *data, uint32_t now)
{
  /* 经典 12-bit FF 长度由 PCI 低 4 位和第二字节拼成大端整数。 */
  size_t total = ((size_t)(data[0] & 0x0FU) << 8U) | (size_t)data[1]; /**< FF 声明的完整 UDS 长度。 */  //1. 从 FF PCI 和第二字节组合 12 位总长度；
  if ((total <= 7U) || (total > ISO_TP_MAX_PAYLOAD) || tp->rx_complete)//2. 拒绝应使用 SF、超过静态容量或覆盖未消费报文的长度；
  {
    (void)IsoTp_SendFlowControl(tp, ISO_TP_FC_OVERFLOW);//3. 非法时先尝试发送 Overflow FC，再记录溢出错误；
    if (tp->last_error == ISO_TP_ERROR_NONE)
    {
      IsoTp_SetError(tp, ISO_TP_ERROR_OVERFLOW);
    }
    return;
  }

  memcpy(tp->rx_buffer, &data[2], 6U); //4. 合法时复制 FF 自带的后 6 字节，并初始化总长、偏移、SN 和块计数；
  tp->rx_size = total;
  tp->rx_offset = 6U;
  tp->rx_next_sn = 1U;
  tp->rx_block_count = 0U;
  tp->rx_deadline_ms = now + ISO_TP_N_CR_MS;// 5. 启动 N_Cr 接收截止时间并置位 rx_in_progress；
  tp->rx_in_progress = true;
  (void)IsoTp_SendFlowControl(tp, ISO_TP_FC_CTS);//发送 CTS，允许 Tester 开始发送连续帧。
}

/**
 * @brief 校验 SN 并把 ConsecutiveFrame 数据追加到接收缓冲。
 * 1. 计算payload长度，检查SN，溢出，越界等
 * 2. 拆解data中payload，并复制到buffer的rx_offset后，填充chunk长度
 * 3. 更新SN、blockcount和deadline
 * 4. 收集全部数据后，结束rx_in_progress，并置位rx_complete
 * 5. payload帧没接受完，达到零block时，重启启动FC，设置tx_wait_fc和tx_deadline_ms
 * @Pro 多帧接收必须保证每个CF按4位Sequence Number顺序到达，否则缺帧或重复帧会悄悄破坏UDS数据。
 * 本函数核对接收状态、SN、偏移和容量，按剩余长度最多复制7字节，更新SN与N_Cr；报文完成时置完整
 * 标志，达到本机BlockSize但未完成时重新发送CTS，任何越界或乱序都停止本次传输。
 * 1. 解析本帧 4 位 SN，并检查接收上下文、期望 SN、偏移和总容量；
 * 2. 计算剩余长度，本帧最多接收 7 字节；
 * 3. 检查零长度和目标缓冲越界，异常时终止传输；
 * 4. 追加 payload，推进偏移、SN、块计数并刷新 N_Cr；
 * 5. 收齐全部数据时结束接收并置 rx_complete；
 * 6. 尚未收齐但达到 BlockSize 时清零块计数并再次发送 CTS。如果判断当前block数量耗尽，调用IsoTp_SendFlowControl
 * @param tp transport 实例。
 * @param data 8 字节 CAN payload。
 * @param now 当前毫秒时基。
 * @return 无返回值。
 */
static void IsoTp_HandleConsecutiveFrame(iso14229_stm32_fdcan_t *tp, const uint8_t *data,
                                         uint32_t now)
{
  size_t remaining;                  /**< 完整报文中尚未收到的字节数。 */
  size_t chunk;                      /**< 当前 CF 实际追加的 1..7 字节长度。 */
  uint8_t sn = data[0] & 0x0FU;     /**< 当前 CF 携带的 4 位序号。 */

  if ((!tp->rx_in_progress) || (sn != tp->rx_next_sn) ||
      (tp->rx_offset > tp->rx_size) || (tp->rx_size > ISO_TP_MAX_PAYLOAD))//1. 解析本帧 4 位 SN，并检查接收上下文、期望 SN、偏移和总容量；
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_SEQUENCE);
    return;
  }

  remaining = tp->rx_size - tp->rx_offset;// 2. 计算剩余长度，本帧最多接收 7 字节；rx_size为FF声明的完整接收长度，rx_offset为buff实际接收长度
  chunk = (remaining < 7U) ? remaining : 7U;//当前连续帧最多接收7 byte
  if ((chunk == 0U) || (tp->rx_offset > (ISO_TP_MAX_PAYLOAD - chunk)))//3. 检查零长度和目标缓冲越界，异常时终止传输；
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_OVERFLOW);
    return;
  }
  memcpy(&tp->rx_buffer[tp->rx_offset], &data[1], chunk);//在buffer的rx_offset序号的内存后继续填充chunk长度数据
  tp->rx_offset += chunk;//推进buffer中实际接收长度
  /* `& 0x0F` 让 4-bit SN 从 0xF 自动回绕到 0x0。 */  //4. 追加 payload，推进偏移、SN、块计数并刷新 N_Cr；
  tp->rx_next_sn = (uint8_t)((tp->rx_next_sn + 1U) & 0x0FU);
  tp->rx_block_count++;
  tp->rx_deadline_ms = now + ISO_TP_N_CR_MS;//等待下一个CF，1000ms

  if (tp->rx_offset == tp->rx_size)//5. 收齐全部数据时结束接收并置 rx_complete；
  {
    tp->rx_in_progress = false;
    tp->rx_complete = true;
  }
  else if (tp->rx_block_count >= ISO_TP_BLOCK_SIZE)// 6. 尚未收齐但达到 BlockSize 时清零块计数并再次发送 CTS。
  {
    tp->rx_block_count = 0U;
    (void)IsoTp_SendFlowControl(tp, ISO_TP_FC_CTS);
  }
}

/**
 * @brief 把 ISO-TP STmin 编码转换为本实现使用的整毫秒数。
 * @Pro Tester在FC中用0x00..0x7F表示毫秒、0xF1..0xF9表示100到900微秒。本项目调度精度为1ms，
 * 因而直接保留毫秒编码，把微秒编码保守提升到1ms，并以0xFF标记保留值；发送状态机由此获得一个
 * 可实际执行且不会快于Tester要求的间隔。
 * 1. 对 0x00..0x7F 直接解释为整数毫秒；
 * 2. 对 0xF1..0xF9 的百微秒编码保守提升为 1 ms；
 * 3. 对保留编码返回 0xFF，交由调用者判定为协议错误。
 * @param encoded FC 第三字节。
 * @return 0..127 ms；微秒编码保守映射为 1 ms；非法值返回 0xFF。
 */
static uint8_t IsoTp_DecodeStmin(uint8_t encoded)
{
  if (encoded <= 0x7FU)
  {
    return encoded;
  }
  if ((encoded >= 0xF1U) && (encoded <= 0xF9U))
  {
    return 1U;
  }
  return 0xFFU;
}

/**
 * @brief 处理发送方向收到的 FC，并更新 BS/STmin/WAIT 状态。
 * 1. 判断当前的tx_in_progress和tx_wait_fc，是否在等待FC
 * 2. 解析FlowStatus状态
 * 3. 当当前流控帧是处于ISO_TP_FC_WAIT状态时，累计wait计数和tx_deadline_ms时间，结束当前循环，等待处于ISO_TP_FC_CTS流控帧
 * 4. 当当前流控帧是处于ISO_TP_FC_CTS状态时，解码流控帧data[2]，更新block，stmin，next_st，失能wait_fc
 * @Pro ECU发送FF后必须等待Tester的FC才能继续。本函数确认当前确实处于等待状态，限制连续WAIT帧数量
 * 并刷新N_Bs；CTS到来时校验STmin、保存Tester给出的BlockSize和节拍并解除等待。Overflow、非法FS、
 * 非法STmin或无上下文FC都会终止发送，防止无控制地占用CAN总线。
 * 1. 检查发送状态机确实在等待 FC，否则记录协议错误；
 * 2. 解析 FlowStatus；WAIT 时累计次数并刷新 N_Bs，超过上限则报错；
 * 3. 非 CTS 的其他状态，包括 Overflow，终止本次发送；
 * 4. CTS 时解码 STmin，保留值触发协议错误；
 * 5. 保存 Tester 的 BlockSize 和节拍，清零块计数并解除等待；
 * 6. 计算第一帧 CF 的最早发送时间。
 * @param tp transport 实例。
 * @param data 8 字节 FC payload。
 * @param now 当前毫秒时基。
 * @return 无返回值。
 */
static void IsoTp_HandleFlowControl(iso14229_stm32_fdcan_t *tp, const uint8_t *data, uint32_t now)
{
  uint8_t status; /**< FC PCI 低四位中的 FlowStatus。 */
  uint8_t stmin;  /**< 转换为本实现整数毫秒后的最小间隔。 */

  if ((!tp->tx_in_progress) || (!tp->tx_wait_fc))//1. 检查发送状态机确实在等待 FC，否则记录协议错误；
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_PROTOCOL);
    return;
  }
  status = data[0] & 0x0FU;//2. 解析 FlowStatus；WAIT 时累计次数并刷新 N_Bs，超过上限则报错；
  if (status == ISO_TP_FC_WAIT)
  {
    tp->tx_wait_count++;
    if (tp->tx_wait_count > ISO_TP_MAX_WAIT_FRAMES)
    {
      IsoTp_SetError(tp, ISO_TP_ERROR_FLOW_STATUS);
    }
    else
    {
      tp->tx_deadline_ms = now + ISO_TP_N_BS_MS;
    }
    return;
  }
  if (status != ISO_TP_FC_CTS)//3. 非 CTS 的其他状态，包括 Overflow，终止本次发送；
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_FLOW_STATUS);
    return;
  }
  stmin = IsoTp_DecodeStmin(data[2]);//4. CTS 时解码 STmin，保留值触发协议错误；
  if (stmin == 0xFFU)
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_PROTOCOL);
    return;
  }
  tp->tx_block_size = data[1];// 5. 保存 Tester 的 BlockSize 和节拍，清零块计数并解除等待；
  tp->tx_block_count = 0U;
  tp->tx_stmin_ms = stmin;
  tp->tx_wait_fc = false;
  tp->tx_next_cf_ms = now + stmin;//6. 计算第一帧 CF 的最早发送时间。
}

/**
 * @brief 取尽 CanIf 队列并按 PCI 高 4 位路由 SF/FF/CF/FC。
 * 1. CanIf_Receive()取出一帧can_if_frame_t的frame实例，每次while取出一帧，直达取尽CanIf队列中的所有帧
 * 2. IsoTp_ProcessIncoming()的while循环，每一次只取一帧，并路由到对应的处理函数
 * 3. CanIf_Receive(&frame)，当frame == NULL时，函数return false
 * @Pro CanIf只提供原始8字节诊断帧，需要在主循环中分派到ISO-TP各子状态机。本函数取尽当前队列并
 * 标记诊断活动，再复核固定请求ID和DLC，根据PCI高四位调用SF、FF、CF或FC处理器；未知PCI不会被
 * 忽略，而是记录协议错误，避免异常输入污染后续状态。
 * 1. 从 CanIf 环形队列持续取帧，直到本轮队列为空；
 * 2. 每取到目标帧先置位 activity，供启动窗口判断诊断活动；
 * 3. 复核请求 ID 和固定 8 字节长度，异常帧记录协议错误后继续取下一帧；
 * 4. 提取 PCI 高四位；
 * 5. 分别路由 SF、FF、CF 和 FC 处理函数，未知类型记录协议错误。
 * @param tp transport 实例。
 * @param now 当前毫秒时基。
 * @return 无返回值。
 */
static void IsoTp_ProcessIncoming(iso14229_stm32_fdcan_t *tp, uint32_t now)
{
  can_if_frame_t frame; /**< 从 ISR 队列取出的单个固定长度诊断 CAN 帧。 */
  while (CanIf_Receive(&frame))//1. 从 CanIf 环形队列持续取帧，直到本轮队列为空；
  {
    uint8_t pci; /**< 当前 N_PDU 的 ISO-TP PCI 类型高四位。 */
    tp->activity = true;//2. 每取到目标帧先置位 activity，供启动窗口判断诊断活动； UdsRuntime_Task() 》IsoTpStm32Fdcan_TakeActivity() 》 BootManager_RequestStay(BOOT_REASON_DIAGNOSTIC)用于入口窗口阻止APP跳转
    if ((frame.id != CAN_IF_REQUEST_ID) || (frame.length != CAN_IF_FRAME_DATA_SIZE))//3. 复核请求 ID 和固定 8 字节长度，异常帧记录协议错误后继续取下一帧；
    {
      IsoTp_SetError(tp, ISO_TP_ERROR_PROTOCOL);
      continue;
    }
    pci = frame.data[0] & ISO_TP_PCI_TYPE_MASK;//4. 提取 PCI 高四位；
    /* 新SF/FF是新的重组边界；保留未消费报文，但允许清除已终止事务的旧错误。 */
    if (((pci == ISO_TP_PCI_SF) || (pci == ISO_TP_PCI_FF)) &&
        (!tp->rx_complete) && (!tp->tx_in_progress))
    {
      tp->last_error = ISO_TP_ERROR_NONE;
    }
    if (pci == ISO_TP_PCI_SF)// 5. 分别路由 SF、FF、CF 和 FC 处理函数，未知类型记录协议错误。
    {
      IsoTp_HandleSingleFrame(tp, frame.data);
    }
    else if (pci == ISO_TP_PCI_FF)
    {
      IsoTp_HandleFirstFrame(tp, frame.data, now);
    }
    else if (pci == ISO_TP_PCI_CF)
    {
      /* 先检查旧接收截止时间，不能让迟到CF刷新N_Cr从而逃过超时。 */
      if (tp->rx_in_progress && IsoTp_TimeExpired(now, tp->rx_deadline_ms))
      {
        IsoTp_SetError(tp, ISO_TP_ERROR_TIMEOUT);
        continue;
      }
      IsoTp_HandleConsecutiveFrame(tp, frame.data, now);
    }
    else if (pci == ISO_TP_PCI_FC)
    {
      /* 等待FC已经超时后，迟到CTS不能重新启动旧的分段响应。 */
      if (tp->tx_in_progress && tp->tx_wait_fc &&
          IsoTp_TimeExpired(now, tp->tx_deadline_ms))
      {
        IsoTp_SetError(tp, ISO_TP_ERROR_TIMEOUT);
        continue;
      }
      IsoTp_HandleFlowControl(tp, frame.data, now);
    }
    else
    {
      IsoTp_SetError(tp, ISO_TP_ERROR_PROTOCOL);
    }
  }
}

/**
 * @brief 在 STmin、BS 和 N_Bs 约束下发送下一帧 CF。
 * 1. 检查：是否允许多帧发送tx_in_progress，当当前响应报文发送完成后，tx_in_progress为false，之后poll调用这个函数后，不再执行内容；处于等待状态时（FF置位或者block耗尽），FC是否超时；距离上一帧CF，是否达到STmin时刻；当前buffer是否溢出；当前CF帧payload不能为0，且发送后buffer不溢出；
 * 2. 组装PCI、SN和payload，通过SendCAN发送
 * 3. 更新offset、next_sn、block_count、下一个cf响应的时间tx_next_cf_ms = now + tp->tx_stmin_ms;
 * 4. 全部的CF发送完成后，失能tx_in_progress；
 * 5. payload帧没接受完， 达到零block时，重启启动FC，设置tx_wait_fc和tx_deadline_ms
 * @Pro FF发送完成后，剩余UDS响应必须按Tester给出的节拍和块大小逐帧发送。本函数先处理等待FC超时和
 * STmin未到期情况，再验证偏移、组装最多7字节CF、更新SN和下一发送时刻；报文结束时关闭发送状态，
 * 达到非零BlockSize时重新进入等待FC并启动N_Bs计时。
 * 1. 检查是否存在活动发送；
 * 2. 等待 FC 时只检查 N_Bs 超时，未超时不发送 CF；
 * 3. 未到 STmin 规定的最早时刻时直接返回；
 * 4. 校验发送偏移和静态缓冲容量，计算本帧最多 7 字节；
 * 5. 组装 CF 的 PCI、SN 和 payload，并通过统一 CAN 出口发送；
 * 6. 成功后推进偏移、SN、块计数及下一帧发送时刻；
 * 7. 全部发送完毕时结束事务，达到非零 BlockSize 时重新等待 FC 并启动 N_Bs。
 * @param tp transport 实例。
 * @param now 当前毫秒时基。
 * @return 无返回值。
 */
static void IsoTp_ProcessTransmit(iso14229_stm32_fdcan_t *tp, uint32_t now)
{
  uint8_t frame[CAN_IF_FRAME_DATA_SIZE] = {0}; /**< 当前待发送的 8 字节 CF。 */
  size_t remaining;                            /**< 尚未发送的 UDS payload 字节数。 */
  size_t chunk;                                /**< 当前 CF 承载的 1..7 字节长度。 */

  if (!tp->tx_in_progress)//1. 检查是否存在活动发送；
  {
    return;
  }
  if (tp->tx_wait_fc)// 2. 等待 FC 时只检查 N_Bs 超时，未超时不发送 CF；
  {
    if (IsoTp_TimeExpired(now, tp->tx_deadline_ms))
    {
      IsoTp_SetError(tp, ISO_TP_ERROR_TIMEOUT);
    }
    return;
  }
  if (!IsoTp_TimeExpired(now, tp->tx_next_cf_ms))// 3. 未到 STmin 规定的最早时刻时直接返回；
  {
    return;
  }
  if ((tp->tx_offset > tp->tx_size) || (tp->tx_size > ISO_TP_MAX_PAYLOAD))// 4. 校验发送偏移和静态缓冲容量，计算本帧最多 7 字节；
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_OVERFLOW);
    return;
  }

  remaining = tp->tx_size - tp->tx_offset;
  chunk = (remaining < 7U) ? remaining : 7U;
  if ((chunk == 0U) || (tp->tx_offset > (ISO_TP_MAX_PAYLOAD - chunk)))//当前CF需要发送的数据长度不为0，且发送后offset不大于maxpayload
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_OVERFLOW);
    return;
  }
  frame[0] = (uint8_t)(ISO_TP_PCI_CF | tp->tx_next_sn);//5. 组装 CF 的 PCI、SN 和 payload，并通过统一 CAN 出口发送；
  memcpy(&frame[1], &tp->tx_buffer[tp->tx_offset], chunk);
  if (!IsoTp_SendCan(frame))
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_CAN_TX);
    return;
  }
  tp->tx_offset += chunk;// 6. 成功后推进偏移、SN、块计数及下一帧发送时刻；
  tp->tx_next_sn = (uint8_t)((tp->tx_next_sn + 1U) & 0x0FU);
  tp->tx_block_count++;
  tp->tx_next_cf_ms = now + tp->tx_stmin_ms;

  if (tp->tx_offset == tp->tx_size) //7. 全部发送完毕时结束事务，达到非零 BlockSize 时重新等待 FC 并启动 N_Bs。
  {
    tp->tx_in_progress = false;
  }
  else if ((tp->tx_block_size != 0U) && (tp->tx_block_count >= tp->tx_block_size))
  {
    tp->tx_wait_fc = true;
    tp->tx_deadline_ms = now + ISO_TP_N_BS_MS;
  }
}

/**
 * @brief 实现 iso14229 UDSTp_t.send：启动 SF 或 FF/CF 多帧发送。
 * 1. 细节：UDSTp_t数据类型转化为iso14229_stm32_fdcan_t；2. param： uint8_t *buffer为指针，在使用memcpy()函数时，自动获取长度范围内的数据
 * 2. 单帧的情况：组装为ISO_TP单帧。并通过IsoTp_SendCan()函数发送
 * 3. 多帧的情况：多帧报文复制到tx_buffer中（后续CF的payload也在这里），设置缓冲区总长，写入偏移，SN，wait，progress，wait_fc标志，N_Bs时长；2。组装前两帧，复制后续的报文，并通过IsoTp_SendCan()函数发送发送
 * @Pro iso14229把完整UDS响应交给统一send接口，本函数负责选择ISO-TP传输形式。1..7字节立即编码SF；
 * 更长报文复制到静态发送缓冲，初始化总长度、偏移、SN和N_Bs等待状态，先发FF再由poll发送CF。无效
 * 参数、超过256字节或已有发送进行中会返回-1，防止并发覆盖单实例缓冲。
 * 1. 由基类句柄恢复完整 transport，并忽略固定寻址项目未使用的 info；
 * 2. 检查句柄、数据、长度、最大容量和单实例发送占用状态；
 * 3. 清除旧错误，1..7 字节报文立即组装 SF 并发送；
 * 4. 多帧报文复制到静态缓冲，初始化总长、首帧后偏移、SN 和 WAIT 次数；
 * 5. 进入发送及等待 FC 状态，并启动 N_Bs 截止时间；
 * 6. 组装并发送携带前 6 字节的 FF，失败时记录 CAN_TX；
 * 7. 成功接管后返回完整 payload 长度，后续 CF 由 poll 推进。
 * @param handle UDSTp_t 基类句柄，实际指向 iso14229_stm32_fdcan_t 首地址。
 * @param buffer 完整 UDS payload。
 * @param length payload 长度，范围 1..256。
 * @param info 地址信息；固定 ID 项目暂不使用。
 * @return 成功接管时返回 length，失败返回 -1。
 */
static ssize_t IsoTp_Send(UDSTp_t *handle, uint8_t *buffer, size_t length, UDSSDU_t *info)
{
  /* base 是结构体第一个成员，因此“基类指针”可安全转回完整 transport。 */
  iso14229_stm32_fdcan_t *tp = (iso14229_stm32_fdcan_t *)handle;//1. 由基类句柄恢复完整 transport，并忽略固定寻址项目未使用的 info；
  uint8_t frame[CAN_IF_FRAME_DATA_SIZE] = {0};
  (void)info;

  if ((tp == NULL) || (buffer == NULL) || (length == 0U) ||
      (length > ISO_TP_MAX_PAYLOAD) || tp->tx_in_progress)//2. 检查句柄、数据、长度、最大容量和单实例发送占用状态；
  {
    return -1;
  }
  tp->last_error = ISO_TP_ERROR_NONE;//3. 清除旧错误，1..7 字节报文立即组装 SF 并发送；
  if (length <= 7U)
  {
    frame[0] = (uint8_t)length;
    memcpy(&frame[1], buffer, length);
    if (!IsoTp_SendCan(frame))
    {
      /* SF与FF/CF使用同一种CAN_TX错误，避免短响应失败只返回-1而无诊断原因。 */
      IsoTp_SetError(tp, ISO_TP_ERROR_CAN_TX);
      return -1;
    }
    return (ssize_t)length;
  }

  memcpy(tp->tx_buffer, buffer, length);//4. 多帧报文复制到静态缓冲，初始化总长、首帧后偏移、SN 和 WAIT 次数；
  tp->tx_size = length;
  tp->tx_offset = 6U;
  tp->tx_next_sn = 1U;
  tp->tx_wait_count = 0U;
  tp->tx_in_progress = true;//发送多帧已开始
  tp->tx_wait_fc = true;//5. 进入发送及等待 FC 状态，并启动 N_Bs 截止时间；
  tp->tx_deadline_ms = UDSMillis() + ISO_TP_N_BS_MS;
  frame[0] = (uint8_t)(ISO_TP_PCI_FF | ((length >> 8U) & 0x0FU));//6. 组装并发送携带前 6 字节的 FF，失败时记录 CAN_TX；
  frame[1] = (uint8_t)length;
  memcpy(&frame[2], buffer, 6U);
  if (!IsoTp_SendCan(frame))
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_CAN_TX);
    return -1;
  }
  return (ssize_t)length;//7. 成功接管后返回完整 payload 长度，后续 CF 由 poll 推进
}

/**
 * @brief 实现 iso14229 UDSTp_t.recv：交付一条已重组的完整 UDS 报文。
 * @Pro ISO-TP只有在SF或完整CF序列重组结束后才能把数据交给iso14229。本函数在rx_complete置位时检查
 * 上层缓冲容量，复制整条UDS payload后清除接收完成状态，并填写固定物理寻址信息；容量不足会丢弃该
 * 报文并记录overflow，避免下次轮询重复返回无法容纳的数据。
 * 1. 由基类句柄取得 transport，检查输出缓冲和 rx_complete；
 * 2. 没有完整报文时返回 0；
 * 3. 比较重组长度与上层容量，超出时丢弃完成标志并记录 Overflow；
 * 4. 容量足够时复制完整 UDS payload，并清除接收长度、偏移和完成状态；
 * 5. info 有效时填写固定物理寻址信息；
 * 6. 返回本次交付的完整报文长度。
 * @param handle transport 基类句柄。
 * @param buffer iso14229 提供的目标缓冲。
 * @param buffer_size 目标缓冲容量。
 * @param info 可选地址信息输出。
 * @return 报文长度、0（暂无报文）或 -1（容量不足）。
 */
static ssize_t IsoTp_Recv(UDSTp_t *handle, uint8_t *buffer, size_t buffer_size, UDSSDU_t *info)
{
  iso14229_stm32_fdcan_t *tp = (iso14229_stm32_fdcan_t *)handle;//1. 由基类句柄取得 transport，检查输出缓冲和 rx_complete；
  size_t length; /**< 本次待交付给 iso14229 的完整 UDS payload 长度。 */

  if ((tp == NULL) || (buffer == NULL) || (!tp->rx_complete))// 2. 没有完整报文时返回 0；
  {
    return 0;
  }
  length = tp->rx_size;
  if (length > buffer_size)// 3. 比较重组长度与上层容量，超出时丢弃完成标志并记录 Overflow；
  {
    tp->rx_complete = false;
    IsoTp_SetError(tp, ISO_TP_ERROR_OVERFLOW);
    return -1;
  }
  memcpy(buffer, tp->rx_buffer, length);//4. 容量足够时复制完整 UDS payload，并清除接收长度、偏移和完成状态；
  tp->rx_complete = false;
  tp->rx_size = 0U;
  tp->rx_offset = 0U;
  if (info != NULL)// 5. info 有效时填写固定物理寻址信息；
  {
    memset(info, 0, sizeof(*info));
    info->A_Mtype = UDS_A_MTYPE_DIAG;
    info->A_TA_Type = UDS_A_TA_TYPE_PHYSICAL;
    info->A_SA = CAN_IF_REQUEST_ID;
    info->A_TA = CAN_IF_RESPONSE_ID;
  }
  return (ssize_t)length;//6. 返回本次交付的完整报文长度。
}

/**
 * @brief 实现 iso14229 UDSTp_t.poll：推进接收、超时和发送状态机。
 * 1. isoTp_Poll函数返回的是UDSTpStatus_t，该结构体有IDLE、PROGRESS、COMPLETE和ERR四种状态；2. 上层UDS只通过UDSTp_t观察当前状态
 * 2. 将 iso14229_stm32_fdcan_t *tp传递给IsoTp_ProcessIncoming()和IsoTp_ProcessTransmit()函数，包括now；
 * @Pro iso14229周期调用poll而不理解CAN细节。本函数在一次轮询中处理所有新CAN帧、检查多帧接收N_Cr
 * 超时并推进发送CF，最后把内部布尔状态组合为SEND_IN_PROGRESS、RECV_COMPLETE和ERR位；这使第三方
 * UDS核心只通过标准UDSTp_t接口观察transport，而无需依赖STM32实现。
 * 1. 恢复完整 transport，建立空闲状态结果并读取当前毫秒值；
 * 2. 取尽 CanIf 队列并推进所有接收子状态机；
 * 3. 检查活动多帧接收的 N_Cr 超时；
 * 4. 按 FC、STmin 和 BlockSize 约束推进一次发送状态机；
 * 5. 根据发送中、接收完成和错误标志组合 UDS_TP 状态位；
 * 6. 返回状态位图供 iso14229 Server 决定后续动作。
 * @param handle transport 基类句柄。
 * @return UDS_TP_* 位组合，描述当前收发/错误状态。
 */
static UDSTpStatus_t IsoTp_Poll(UDSTp_t *handle)
{
  iso14229_stm32_fdcan_t *tp = (iso14229_stm32_fdcan_t *)handle;//传入UDSTp_t结构体，UDSTp_t为iso14229_stm32_fdcan_t首变量，因此，经过强制转换后，tp为指向iso14229_stm32_fdcan_t的指针
  UDSTpStatus_t status = UDS_TP_IDLE; //1. 恢复完整 transport，建立空闲状态结果并读取当前毫秒值；
  uint32_t now = UDSMillis();

  /* NULL不能转成有效派生对象；返回错误状态，不解引用空句柄。 */
  if (tp == NULL)
  {
    return UDS_TP_ERR;
  }

  IsoTp_ProcessIncoming(tp, now);//2. 取尽 CanIf 队列并推进所有接收子状态机；
  if (tp->rx_in_progress && IsoTp_TimeExpired(now, tp->rx_deadline_ms))//3. 检查活动多帧接收的 N_Cr 超时；
  {
    IsoTp_SetError(tp, ISO_TP_ERROR_TIMEOUT);
  }
 // 当当前响应报文发送完成后，IsoTp_ProcessTransmit()函数会tx_in_progress为false，之后poll调用这个函数后，不再执行内容
  IsoTp_ProcessTransmit(tp, now);//4. 按 FC、STmin 和 BlockSize 约束推进一次发送状态机；

  if (tp->tx_in_progress)//5. 根据发送中、接收完成和错误标志组合 UDS_TP 状态位；
  {
    status |= UDS_TP_SEND_IN_PROGRESS;
  }
  if (tp->rx_complete)//IsoTp_HandleConsecutiveFrame()，当offset = size时，如下）comple置位
  {
    status |= UDS_TP_RECV_COMPLETE;
  }
  if (tp->last_error != ISO_TP_ERROR_NONE)
  {
    status |= UDS_TP_ERR;
  }
  return status;
}

/**
 * @brief 清零 transport 并安装 iso14229 所需函数指针。
 * @Pro transport对象包含收发缓冲、序号、超时和错误状态，复用未清零对象会继承上一轮残留。本函数
 * 先清空完整实例，再把base中的send、recv、poll绑定到STM32 FDCAN实现；由于base位于结构首部，绑定后
 * 既能作为UDSTp_t交给iso14229，也能在回调内转回完整对象。
 * 1. 检查 transport 指针，NULL 时不访问内存；
 * 2. 清零完整对象，移除上一次收发、定时和错误状态；
 * 3. 依次安装 send、recv 和 poll 函数指针；
 * 4. 返回后该对象可作为 UDSTp_t 基类交给第三方协议栈。
 * @param transport 待初始化实例；NULL 时直接返回。
 * @return 无返回值。
 */
void IsoTpStm32Fdcan_Init(iso14229_stm32_fdcan_t *transport)
{
  if (transport == NULL)
  {
    return;
  }
  memset(transport, 0, sizeof(*transport));
  transport->base.send = IsoTp_Send;
  transport->base.recv = IsoTp_Recv;
  transport->base.poll = IsoTp_Poll;
}

/**
 * @brief 获取嵌在 transport 首部的 UDSTp_t 句柄。
 * @Pro UdsRuntime需要把平台专用transport交给只认识UDSTp_t的iso14229 Server。本函数返回首成员base
 * 的地址而不复制对象，保持函数表和状态缓冲仍属于同一个实例；NULL输入返回NULL，避免构造悬空句柄。
 * 1. 检查平台 transport 指针是否为 NULL；
 * 2. 有效时返回首成员 base 的地址，无效时返回 NULL；
 * 3. 不复制对象，保证基类函数表与派生状态仍属于同一实例。
 * @param transport 实例。
 * @return 非 NULL 实例返回 &base，否则返回 NULL。
 */
UDSTp_t *IsoTpStm32Fdcan_GetHandle(iso14229_stm32_fdcan_t *transport)
{
  return (transport == NULL) ? NULL : &transport->base;
}

/**
 * @brief 原子语义地读取并清除“收到目标诊断帧”标志。获取transport在处理CAN帧时置位的activity并立即清零
 * @Pro BootManager只需知道入口窗口内是否出现过目标诊断活动，不需要解析具体UDS服务。本函数取得
 * transport在处理CAN帧时置位的activity并立即清零，实现“自上次查询以来是否发生”的边沿语义；这样
 * 一次活动只触发一次留守请求，不会让外部模块直接修改transport内部状态。
 * 1. 检查 transport 指针，NULL 时返回 false；
 * 2. 把当前 activity 标志复制到局部变量；
 * 3. 立即清除对象中的 activity，建立边沿消费语义；
 * 4. 返回本次查询前是否发生过目标诊断活动。
 * @param transport 实例。
 * @return 自上次调用后发生过活动则返回 true。
 */
bool IsoTpStm32Fdcan_TakeActivity(iso14229_stm32_fdcan_t *transport)
{
  bool activity; /**< 清除对象标志前保存的诊断活动快照。 */
  if (transport == NULL)
  {
    return false;
  }
  activity = transport->activity;
  transport->activity = false;
  return activity;
}

/**
 * @brief 查询最近一次 ISO-TP 错误。
 * @Pro 诊断和测试需要区分协议、序号、超时、溢出及CAN发送失败，但不能获得transport内部可写指针。
 * 本函数提供只读错误快照；NULL实例被映射为协议错误，使错误的调用本身不会被误报为无错误状态。
 * 1. 检查 transport 指针是否有效；
 * 2. NULL 输入返回 PROTOCOL 错误，显式暴露非法调用；
 * 3. 有效输入返回 last_error 快照，不清除错误状态。
 * @param transport 只读实例。
 * @return 最近错误；NULL 输入映射为协议错误。
 */
iso_tp_error_t IsoTpStm32Fdcan_GetLastError(const iso14229_stm32_fdcan_t *transport)
{
  return (transport == NULL) ? ISO_TP_ERROR_PROTOCOL : transport->last_error;
}
