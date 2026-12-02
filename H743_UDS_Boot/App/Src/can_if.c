#include "can_if.h"

#include <string.h>

#include "fdcan_channel.h"

#define CAN_IF_RX_QUEUE_DEPTH       (8U)
#define CAN_IF_TX_NOTIFICATION_MASK (0x3FFU)

typedef struct
{
  can_if_frame_t frames[CAN_IF_RX_QUEUE_DEPTH]; /**< 保存尚未被主循环消费的完整 CAN 帧。 */
  volatile uint8_t head;                        /**< ISR 下一次写入位置，仅由接收中断推进。 */
  volatile uint8_t tail;                        /**< 主循环下一次读取位置，仅由消费者推进。 */
} can_if_rx_queue_t;

static can_if_rx_queue_t s_rx_queue;      /**< 隔离 FDCAN ISR 与 ISO-TP 主循环的接收环形队列。 */
static volatile can_if_stats_t s_stats;   /**< CAN 收发、丢帧和硬件错误的累计运行统计。 */
static volatile bool s_operational;       /**< 过滤器、控制器和通知均正常时置位的发送许可。 */
/* 本次复位响应独占的硬件buffer位；零表示尚未提交响应。 */
static uint32_t s_reset_tx_mask;          /**< 本次 0x11 肯定响应占用的硬件 Tx Buffer 位掩码。 */
static bool s_reset_armed;                /**< 允许下一帧 02 51 01 绑定为待确认复位响应。 */
static uint32_t s_erase_pending_tx_mask;  /**< 本次首个 7F 31 78 占用的硬件 Tx Buffer 位掩码。 */
static bool s_erase_pending_armed;        /**< 只把本次擦除的首个 03 7F 31 78 绑定到确认记录。 */

/**
 * @brief 为本次擦除例程的首个 ResponsePending 建立独立硬件发送记录。
 * @Pro 仅有协议栈生成 0x78 不代表 Tester 已收到；清除历史 Tx Buffer 记录后，
 * 只追踪随后提交的首个 03 7F 31 78，防止擦除先于等待响应阻塞主循环。
 * @return 无返回值。
 */
void CanIf_ArmErasePendingResponse(void)
{
  s_erase_pending_tx_mask = 0U;
  s_erase_pending_armed = true;
}

/**
 * @brief 查询本次擦除首个 0x78 是否已由 FDCAN 确认发送成功。
 * @Pro Tx FIFO 入队不等于上总线；与复位响应一样，要求请求结束且 TXBTO 成功，
 * 避免在 bus-off、发送取消或等待仲裁时开始阻塞式扇区擦除。
 * @return 本次首个等待响应已成功发送返回 true，否则返回 false。
 */
bool CanIf_ErasePendingResponseComplete(void)
{
  return s_operational && (s_erase_pending_tx_mask != 0U) &&
         ((FdcanChannel_GetHandle()->Instance->TXBRP & s_erase_pending_tx_mask) == 0U) &&
         ((FdcanChannel_GetHandle()->Instance->TXBTO & s_erase_pending_tx_mask) != 0U);
}

/**
 * @brief 为下一条复位肯定响应建立独立的发送确认记录。
 * @Pro 旧报文的Tx Complete不能证明本次复位响应已经发出。UDS接受0x11后调用本函数清除旧buffer
 * 记录并开启追踪；只有随后提交的ISO-TP单帧02 51 01才能绑定本记录。所有调用位于主循环，
 * 硬件完成状态由TXBTO读取，因此无需与ISR共享可变确认标志。
 * 1. 清除上一次响应留下的 Tx Buffer 位掩码，消除历史完成状态；
 * 2. 置位复位响应追踪开关，使下一帧符合条件的 02 51 01 能够绑定本次事务。
 * @return 无返回值。
 */
void CanIf_ArmResetResponse(void)
{
  s_reset_tx_mask = 0U;
  s_reset_armed = true;
}

/**
 * @brief 查询本次复位响应的硬件发送成功状态。
 * @Pro 入Tx FIFO只代表排队，本函数还要求对应TXBRP请求已结束且TXBTO成功位置位。
 * 该buffer在复位等待期间不会用于其他响应；新提交请求会清除其旧TXBTO，因此历史完成或取消发送
 * 均不能放行。bus-off同样阻止复位。它证明总线发送成功，不证明Tester应用已经处理响应。
 * 1. 检查 FDCAN 是否仍处于可运行状态，并确认本次响应已经取得非零 Buffer 位掩码；
 * 2. 读取 TXBRP，确认该 Buffer 的发送请求已经不再挂起；
 * 3. 读取 TXBTO，只有硬件记录该 Buffer 成功发送时才向 UDS 层返回 true。
 * @return 本次响应成功发送返回true，未排队、等待、取消或控制器不可用返回false。
 */
bool CanIf_ResetResponseComplete(void)
{
  return s_operational && (s_reset_tx_mask != 0U) &&
         ((FdcanChannel_GetHandle()->Instance->TXBRP & s_reset_tx_mask) == 0U) &&
         ((FdcanChannel_GetHandle()->Instance->TXBTO & s_reset_tx_mask) != 0U);
}

/**
 * @brief 在 FDCAN 接收中断中把一帧放入单生产者/单消费者环形队列。
 * @Pro FDCAN中断必须尽快返回，不能在ISR中执行ISO-TP重组或UDS服务。该函数把已经过滤的CAN帧复制
 * 到固定深度环形队列，只由中断推进head、只由主循环推进tail，从而把硬件接收时序与协议处理解耦；
 * 队列满时明确计数并拒绝覆盖未消费帧，便于分析主循环处理能力不足的问题。
 * 1. 根据当前 head 计算循环后的下一个写入位置；
 * 2. 若 next 与 tail 相等，则累计丢帧数并返回 false，保留尚未消费的旧帧；
 * 3. 将新帧复制到当前 head 指向的槽位；
 * 4. 最后发布新的 head 并累计接收帧数，向调用者返回入队成功。
 * @param frame 已完成合法性检查的 8 字节诊断帧。
 * @return true 表示入队成功，false 表示队列已满并已计数丢帧。
 * @note ISR 只修改 head，主循环只修改 tail，因此当前单核场景无需锁。
 */
static bool CanIf_PushFromIsr(const can_if_frame_t *frame)
{
  /*深度让下标在 0..7 循环；next==tail 表示保留的一格已经用尽。 */
  uint8_t next = (uint8_t)((s_rx_queue.head + 1U) % CAN_IF_RX_QUEUE_DEPTH);//当队列满时，head达到7，7+1%8=0，next重新回到0
//next从0到7，更新head
  if (next == s_rx_queue.tail)//当next == tail ，表示再写入就会覆盖主循环尚未处理的旧报文，因此选择丢弃新的报文
  {
    s_stats.rx_dropped++;
    return false;
  }
  s_rx_queue.frames[s_rx_queue.head] = *frame;
  s_rx_queue.head = next;
  s_stats.rx_frames++;
  return true;
}

/**
 * @brief 配置精确接收过滤、全局拒绝规则并启动 FDCAN1。
 * @Pro CubeMX生成的HAL初始化只配置时钟、GPIO和Message RAM，并不代表控制器已经开始收发。
 * 软件队列清空 -> 0x7E0过滤器配置成功 -> 其他帧全局启动成功 -> 中断通知成功 -> s_operational = true
 *
 * 1. 清空软件接收队列和统计信息，并先撤销 operational 发送许可；
 * 2. 构造标准帧掩码过滤器，只把精确匹配 0x7E0 的请求送入 Rx FIFO0；
 * 3. 配置全局拒绝规则，阻止未匹配帧和远程帧进入诊断通道；
 * 4. 启动 FDCAN1，并开启接收、发送完成、bus-off、被动错误和警告通知；
 * 5. 任一步失败均累计 HAL 错误并返回 false，通知失败时还停止已启动的控制器；
 * 6. 全链路成功后置位 s_operational，并返回 true 允许上层开始收发。
 * @return true 表示 Filter -> Start -> Notification 全链成功。
 */
bool CanIf_Init(void)
{
  FDCAN_FilterTypeDef filter = {0};

  memset(&s_rx_queue, 0, sizeof(s_rx_queue));
  memset((void *)&s_stats, 0, sizeof(s_stats));
  s_operational = false;

  /* 重新初始化时撤销旧复位事务，历史TXBTO不能授权新的复位请求。 */
  s_reset_tx_mask = 0U;
  s_reset_armed = false;
  s_erase_pending_tx_mask = 0U;
  s_erase_pending_armed = false;

  filter.IdType = FDCAN_STANDARD_ID;//标准帧
  filter.FilterIndex = 0U;//使用过滤器0
  filter.FilterType = FDCAN_FILTER_MASK;//掩码模式
  filter.FilterConfig = FDCAN_FILTER_TO_RXFIFO0;//开启FIFO 0；
  filter.FilterID1 = CAN_IF_REQUEST_ID;//报文ID
  /* Mask=0x7FF 表示 11 位全部参与比较，因此只接收 0x7E0。 */
  filter.FilterID2 = 0x7FFU;//掩码
  if (HAL_FDCAN_ConfigFilter(FdcanChannel_GetHandle(), &filter) != HAL_OK)//写入FilterConfig配置，并return状态
  {
    s_stats.hal_errors++;
    return false;
  }
  if (HAL_FDCAN_ConfigGlobalFilter(FdcanChannel_GetHandle(), FDCAN_REJECT, FDCAN_REJECT,
                                   FDCAN_REJECT_REMOTE, FDCAN_REJECT_REMOTE) != HAL_OK)//没有通过过滤器的帧全部拒绝
  {
    s_stats.hal_errors++;
    return false;
  }
  if (HAL_FDCAN_Start(FdcanChannel_GetHandle()) != HAL_OK)//启动FDCAN
  {
    s_stats.hal_errors++;
    return false;
  }
  if (HAL_FDCAN_ActivateNotification(FdcanChannel_GetHandle(),
                                     FDCAN_IT_RX_FIFO0_NEW_MESSAGE |
                                     FDCAN_IT_TX_COMPLETE |
                                     FDCAN_IT_BUS_OFF |
                                     FDCAN_IT_ERROR_PASSIVE |
                                     FDCAN_IT_ERROR_WARNING,
                                     CAN_IF_TX_NOTIFICATION_MASK) != HAL_OK)//当中断事件没有正常触发，停止FDCAN
  {
    (void)HAL_FDCAN_Stop(FdcanChannel_GetHandle());
    s_stats.hal_errors++;
    return false;
  }

  s_operational = true;
  return true;
}

/**
 * @brief 从 ISR 环形队列复制一帧给 ISO-TP 主循环。
 * @Pro ISO-TP只能在主循环上下文消费CAN帧，避免与HAL中断共享复杂状态。本函数检查输出指针和队列
 * 空状态，复制tail位置的完整帧后再推进tail；这种先取数后释放槽位的顺序保证ISR不会覆盖调用者尚未
 * 得到的数据。
 * 1. 检查输出指针是否有效，并比较 head/tail 判断队列是否为空；
 * 2. 从 tail 指向的槽位复制一帧到调用者缓冲区；
 * 3. 按环形深度推进 tail，释放该槽位并返回 true。
 * @param frame 输出帧缓冲。
 * @return true 表示取到一帧，false 表示参数为空或队列为空。
 */
bool CanIf_Receive(can_if_frame_t *frame)
{
  if ((frame == NULL) || (s_rx_queue.tail == s_rx_queue.head))
  {
    return false;
  }

  *frame = s_rx_queue.frames[s_rx_queue.tail];
  s_rx_queue.tail = (uint8_t)((s_rx_queue.tail + 1U) % CAN_IF_RX_QUEUE_DEPTH);
  return true;
}

/**
 * @brief 发送一帧固定为 0x7E8 的 8 字节 Classical CAN 数据帧。
 * @Pro ISO-TP适配层只关心8字节N_PDU，不应重复构造HAL专用TxHeader。
 * 1. 本函数集中执行运行状态、响应ID、长度和Tx FIFO空间检查，
 * 2. 把短帧剩余字节清零后固定使用Classical CAN、DLC=8和0x7E8发送；
 * 3. HAL拒绝或FIFO繁忙会返回false并计数，使上层可以转换为传输错误而不是静默丢失响应。
 * 调用 HAL 将报文放入 Tx FIFO/Queue
 * 4. 若该帧正是 UDS 0x11 01 的肯定响应 02 51 01，记录对应发送缓冲区位掩码，供后续确认物理发送完成后再复位；
 * @param frame 待发送帧；length 可小于 8，剩余字节自动补零。
 * @return true 表示已进入 HAL Tx FIFO，false 表示忙、参数或 HAL 错误。
 */
bool CanIf_Transmit(const can_if_frame_t *frame)
{
  FDCAN_TxHeaderTypeDef header = {0};//header清零
  uint8_t payload[CAN_IF_FRAME_DATA_SIZE] = {0};//payload预先清零

  if ((!s_operational) || (frame == NULL) ||
      (frame->id != CAN_IF_RESPONSE_ID) ||
      (frame->length > CAN_IF_FRAME_DATA_SIZE))
  {
    return false;
  }
  if (HAL_FDCAN_GetTxFifoFreeLevel(FdcanChannel_GetHandle()) == 0U)//FIFO是否有空位
  {
    s_stats.tx_busy++;
    return false;
  }

  /* payload 预先清零，因此短 ISO-TP 帧会按规范填充到固定 CAN DLC=8。 */
  memcpy(payload, frame->data, frame->length);//复制粘贴frame的data到payload
  header.Identifier = CAN_IF_RESPONSE_ID;
  header.IdType = FDCAN_STANDARD_ID;
  header.TxFrameType = FDCAN_DATA_FRAME;
  header.DataLength = FDCAN_DLC_BYTES_8;
  header.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
  header.BitRateSwitch = FDCAN_BRS_OFF;
  header.FDFormat = FDCAN_CLASSIC_CAN;
  header.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
  header.MessageMarker = 0U;

  if (HAL_FDCAN_AddMessageToTxFifoQ(FdcanChannel_GetHandle(), &header, payload) != HAL_OK)//将header、frame.data的数据组合成一帧can添加到FIFO
  {
    s_stats.hal_errors++;
    return false;
  }
  s_stats.tx_frames++;
  if (s_reset_armed && (payload[0] == 2U) &&
      (payload[1] == 0x51U) && (payload[2] == 1U))//如果当前是02 51 01的数据段can报文，执行，获取第几个发送缓冲区的位掩码
  {
    /* HAL返回的是位掩码，不是需要再次左移的序号。主循环内提交后立即记录。 */
    s_reset_tx_mask = HAL_FDCAN_GetLatestTxFifoQRequestBuffer(FdcanChannel_GetHandle());
    s_reset_armed = false;
  }
  if (s_erase_pending_armed && (payload[0] == 3U) &&
      (payload[1] == 0x7FU) && (payload[2] == 0x31U) && (payload[3] == 0x78U))
  {
    /* 绑定当前硬件发送请求；后续 0x78 不会替换首次确认记录。 */
    s_erase_pending_tx_mask = HAL_FDCAN_GetLatestTxFifoQRequestBuffer(FdcanChannel_GetHandle());
    s_erase_pending_armed = false;
  }
  return true;
}

/**
 * @brief 复制 CAN stats 运行统计快照。
 * @Pro 调试和诊断需要知道收发帧数、丢帧、忙状态和HAL错误，但外部模块不能获得内部统计对象的可写
 * 指针。本函数把当前volatile统计结构复制给调用者，NULL输入安全忽略，从接口上保持统计数据只由
 * CanIf及其中断回调更新。
 * 1. 检查调用者提供的输出地址是否为 NULL；
 * 2. 地址有效时复制完整统计快照，地址无效时保持静默且不改变内部计数。
 * @param stats 输出结构；NULL 输入被安全忽略。
 * @return 无返回值。
 */
void CanIf_GetStats(can_if_stats_t *stats)
{
  if (stats != NULL)
  {
    *stats = s_stats;
  }
}

/**
 * @brief 查询当前 FDCAN 是否可用于诊断发送。CanIf_Init(void)
 * @Pro UDS运行层需要一个比“HAL初始化过”更可靠的可用性判断。本函数返回内部operational标志，该标志
 * 只有过滤、启动和中断通知全部成功后才置位，并在bus-off时清零，因此能阻止故障总线上的继续发送。
 * 1. 读取由初始化链路和错误回调共同维护的 s_operational 标志；
 * 2. 原样返回当前发送许可，不在查询过程中改变控制器或统计状态。
 * @return 初始化完成且未检测到 bus-off 时返回 true。
 */
bool CanIf_IsOperational(void)
{
  return s_operational;
}

/**
 * @brief HAL RX FIFO0 中断回调：取尽 FIFO 并把合法目标帧入队。
 * @Pro 新消息中断到来后若只读取一帧，突发CAN流量可能让硬件FIFO持续堆积。本回调确认句柄和中断源，
 * 循环取空FIFO，并再次检查ID、帧类型和DLC后才交给软件队列；硬件过滤之外保留软件复核，可防止配置
 * 变化或异常帧进入ISO-TP状态机。回调只搬运和计数，不在中断中解析协议。
 * 1. 核对回调句柄属于 FDCAN1，且中断原因包含 FIFO0 新消息；
 * 2. 循环查询 FIFO0 填充量，直到硬件接收队列被取空；
 * 3. 每次读取帧头和 8 字节数据，HAL 读取失败时计数并退出循环；
 * 4. 复核标准 ID、数据帧类型、DLC 和请求 ID 0x7E0；
 * 5. 合法帧补齐软件帧信息并尝试入队，非法帧累计 rx_dropped。
 * @param hfdcan 触发回调的 HAL 句柄。
 * @param rx_fifo0_its FIFO0 中断原因位。
 * @return 无返回值。
 */
void HAL_FDCAN_RxFifo0Callback(FDCAN_HandleTypeDef *hfdcan, uint32_t rx_fifo0_its)
{
  FDCAN_RxHeaderTypeDef header;
  can_if_frame_t frame;

  if ((!FdcanChannel_IsSelectedHandle(hfdcan)) || ((rx_fifo0_its & FDCAN_IT_RX_FIFO0_NEW_MESSAGE) == 0U))//确认句柄和中断源
  {
    return;
  }

  while (HAL_FDCAN_GetRxFifoFillLevel(hfdcan, FDCAN_RX_FIFO0) > 0U)//循环取空FIFO
  {
    if (HAL_FDCAN_GetRxMessage(hfdcan, FDCAN_RX_FIFO0, &header, frame.data) != HAL_OK)//接收fdcan1，FIFO0的数据，帧头放在header，数据放在frame.data
    {//
      s_stats.hal_errors++;
      break;
    }
    if ((header.Identifier == CAN_IF_REQUEST_ID) &&
        (header.IdType == FDCAN_STANDARD_ID) &&
        (header.RxFrameType == FDCAN_DATA_FRAME) &&
        (header.DataLength == FDCAN_DLC_BYTES_8))
    {
      frame.id = header.Identifier;
      frame.length = CAN_IF_FRAME_DATA_SIZE;
      (void)CanIf_PushFromIsr(&frame);//将接收的数据放在环形队列内部
    }
    else
    {
      s_stats.rx_dropped++;
    }
  }
}

/**
 * @brief HAL 发送完成回调预留点。
 * @Pro ECUReset等服务必须确保肯定响应已经真正发出后才能复位，仅仅把帧放入Tx FIFO并不充分。当前
 * 阶段保留该HAL入口并验证句柄，阶段4将在这里置发送完成标志；现在显式忽略buffer位图，避免形成一个
 * 看似已经实现Tx确认、实际没有使用的隐式行为。
 * 1. 显式标记当前阶段未直接使用 buffer_indexes，避免编译器告警；
 * 2. 校验回调句柄是否属于 FDCAN1，其他控制器的完成事件立即忽略；
 * 3. FDCAN1 的真正复位确认由主循环读取 TXBRP/TXBTO 完成，本回调不修改事务状态。
 * @param hfdcan 触发回调的 FDCAN 句柄。
 * @param buffer_indexes 已完成的 Tx Buffer 位图。
 * @return 无返回值。
 * @note 阶段4将在此建立“肯定响应完成后复位”的确认标志。
 */
void HAL_FDCAN_TxBufferCompleteCallback(FDCAN_HandleTypeDef *hfdcan, uint32_t buffer_indexes)
{
  (void)buffer_indexes;
  if (!FdcanChannel_IsSelectedHandle(hfdcan))
  {
    return;
  }
}

/**
 * @brief HAL 通用 FDCAN 错误回调。
 * @Pro HAL可能报告不属于协议状态位图的控制器或驱动错误。该回调只接受项目使用的FDCAN1句柄并增加
 * 错误计数，把中断上下文工作保持在最小范围；恢复策略以后可依据统计和具体HAL错误码扩展。
 * 1. 判断错误事件是否来自项目使用的 FDCAN1；
 * 2. 对有效事件累计 hal_errors，其他句柄不改变本模块状态。
 * @param hfdcan 触发错误的句柄。
 * @return 无返回值；当前只累计错误次数。
 */
void HAL_FDCAN_ErrorCallback(FDCAN_HandleTypeDef *hfdcan)
{
  if (FdcanChannel_IsSelectedHandle(hfdcan))
  {
    s_stats.hal_errors++;
  }
}

/**
 * @brief HAL FDCAN 协议状态错误回调。
 * @Pro warning、error-passive和bus-off反映总线健康状态，尤其bus-off后继续提交诊断响应没有意义。本
 * 回调累积全部状态位用于追踪，并在检测到bus-off时撤销operational许可，使发送接口立即拒绝新帧；
 * 当前基础版不自动恢复，避免未经验证的反复重启控制器掩盖物理层故障。
 * 1. 校验状态事件来自 FDCAN1，防止混入其他控制器的错误；
 * 2. 把新错误位合并到累计 error_status 快照；
 * 3. 若事件包含 bus-off，则清除 operational，使后续发送立即被拒绝。
 * @param hfdcan 触发状态变化的句柄。
 * @param error_status_its error warning/passive/bus-off 位图。
 * @return 无返回值；bus-off 时清除 operational，禁止继续发送。
 */
void HAL_FDCAN_ErrorStatusCallback(FDCAN_HandleTypeDef *hfdcan, uint32_t error_status_its)
{
  if (FdcanChannel_IsSelectedHandle(hfdcan))
  {
    s_stats.error_status |= error_status_its;
    if ((error_status_its & FDCAN_IT_BUS_OFF) != 0U)
    {
      s_operational = false;
    }
  }
}
