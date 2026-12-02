#include <assert.h> /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include <stdio.h> /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include <string.h> /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include "can_if.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include "fdcan_channel.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include "fdcan.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */

static FDCAN_GlobalTypeDef s_regs_a, s_regs_b; /**< 两个控制器的独立发送状态寄存器。 */
FDCAN_HandleTypeDef hfdcan1 = {&s_regs_a}, hfdcan2 = {&s_regs_b}; /**< 生产适配层可链接的两个句柄。 */
static unsigned s_init_a, s_init_b, s_stop_calls, s_deinit_calls; /**< 初始化/清理调用记录。 */
static int s_fail_stage = -1; /**< 精确HAL失败阶段，-1代表不注入。 */
static uint32_t s_free_tx = 1U, s_rx_pending; /**< 模拟发送空位与接收FIFO剩余帧数。 */
static FDCAN_RxHeaderTypeDef s_rx_header; /**< 模拟硬件待取出的报文头。 */
static uint8_t s_last_payload[8]; /**< 最近一次成功提交的实际8字节发送内容。 */

/**
 * @brief 核对每个HAL操作都使用编译选择的句柄。
 * @Pro 接收过滤、发送和错误状态必须指向同一控制器。
 * 1. 取得生产适配层当前选择；
 * 2. 断言实际参数是同一个地址。
 * @param handle HAL操作句柄。
 * @return 无。
 */
static void Stage6_CheckHandle(FDCAN_HandleTypeDef *handle) { assert(handle == FdcanChannel_GetHandle()); } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 记录CAN A初始化。
 * @Pro 验证端口入口只调用编译选中的MX函数。
 * 1. 记录A次数；
 * 2. 不操作GPIO或真实寄存器。
 * @return 无。
 */
void MX_FDCAN1_Init(void) { ++s_init_a; } /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
/**
 * @brief 记录CAN B初始化。
 * @Pro 与CAN A计数分离，检测双初始化错误。
 * 1. 记录B次数；
 * 2. 不操作硬件。
 * @return 无。
 */
void MX_FDCAN2_Init(void) { ++s_init_b; } /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
/**
 * @brief 模拟精确0x7E0过滤器配置。
 * @Pro 被测CanIf必须构造正确ID和11位掩码。
 * 1. 检查选中句柄、ID和掩码；
 * 2. 按故障阶段0返回失败，否则成功。
 * @param h 所选句柄。
 * @param f 实际过滤器。
 * @return HAL结果。
 */
HAL_StatusTypeDef HAL_FDCAN_ConfigFilter(FDCAN_HandleTypeDef *h, FDCAN_FilterTypeDef *f)
{ Stage6_CheckHandle(h); assert(f->FilterID1 == 0x7E0U && f->FilterID2 == 0x7FFU); return (s_fail_stage == 0) ? HAL_ERROR : HAL_OK; } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 模拟全局过滤拒绝规则。
 * @Pro 未匹配及远程帧不能进入诊断链。
 * 1. 检查四项拒绝参数和选中句柄；
 * 2. 在阶段1注入错误。
 * @param h 句柄。
 * @param a 标准拒绝规则。
 * @param b 扩展拒绝规则。
 * @param c 标准远程拒绝规则。
 * @param d 扩展远程拒绝规则。
 * @return HAL结果。
 */
HAL_StatusTypeDef HAL_FDCAN_ConfigGlobalFilter(FDCAN_HandleTypeDef *h, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{ Stage6_CheckHandle(h); assert(a == FDCAN_REJECT && b == FDCAN_REJECT && c == FDCAN_REJECT_REMOTE && d == FDCAN_REJECT_REMOTE); return (s_fail_stage == 1) ? HAL_ERROR : HAL_OK; } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 模拟启动所选控制器。
 * @Pro 未选通道不能意外Start。
 * 1. 检查句柄；
 * 2. 在阶段2注入启动失败。
 * @param h 句柄。
 * @return HAL结果。
 */
HAL_StatusTypeDef HAL_FDCAN_Start(FDCAN_HandleTypeDef *h)
{ Stage6_CheckHandle(h); return (s_fail_stage == 2) ? HAL_ERROR : HAL_OK; } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 模拟停止控制器。
 * @Pro 检查通知失败清理和APP跳转清理都会使用当前通道。
 * 1. 检查句柄并记录调用；
 * 2. 在阶段5返回失败。
 * @param h 句柄。
 * @return HAL结果。
 */
HAL_StatusTypeDef HAL_FDCAN_Stop(FDCAN_HandleTypeDef *h)
{ Stage6_CheckHandle(h); ++s_stop_calls; return (s_fail_stage == 5) ? HAL_ERROR : HAL_OK; } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 模拟底层反初始化。
 * @Pro Stop失败后仍应尝试DeInit，避免跳过资源清理。
 * 1. 检查句柄并记录调用；
 * 2. 在阶段6返回失败。
 * @param h 句柄。
 * @return HAL结果。
 */
HAL_StatusTypeDef HAL_FDCAN_DeInit(FDCAN_HandleTypeDef *h)
{ Stage6_CheckHandle(h); ++s_deinit_calls; return (s_fail_stage == 6) ? HAL_ERROR : HAL_OK; } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 模拟通知启用。
 * @Pro 必须包括接收及bus-off事件，否则operational没有完整基础。
 * 1. 检查句柄、事件掩码和Tx通知范围；
 * 2. 在阶段3注入失败。
 * @param h 句柄。
 * @param mask 通知位。
 * @param tx 发送buffer通知位。
 * @return HAL结果。
 */
HAL_StatusTypeDef HAL_FDCAN_ActivateNotification(FDCAN_HandleTypeDef *h, uint32_t mask, uint32_t tx)
{ Stage6_CheckHandle(h); assert((mask & FDCAN_IT_BUS_OFF) != 0U && tx == 0x3FFU); return (s_fail_stage == 3) ? HAL_ERROR : HAL_OK; } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 返回可控Tx FIFO空位。
 * @Pro 用例可区分FIFO忙和HAL提交失败。
 * 1. 检查当前句柄；
 * 2. 返回模拟空位数。
 * @param h 句柄。
 * @return 空位数。
 */
uint32_t HAL_FDCAN_GetTxFifoFreeLevel(FDCAN_HandleTypeDef *h) { Stage6_CheckHandle(h); return s_free_tx; } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 模拟提交CAN帧并置发送挂起位。
 * @Pro 成功排队不等于物理发送成功。
 * 1. 验证固定响应格式；
 * 2. 阶段4拒绝，否则保存payload并设置TXBRP；
 * 3. 清旧TXBTO，模拟新请求不能继承旧成功记录。
 * @param h 句柄。
 * @param header 实际HAL头。
 * @param data 实际发送数据。
 * @return HAL结果。
 */
HAL_StatusTypeDef HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef *h, FDCAN_TxHeaderTypeDef *header, uint8_t *data)
{
  Stage6_CheckHandle(h); assert(header->Identifier == 0x7E8U && header->DataLength == 8U); /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
  if (s_fail_stage == 4) return HAL_ERROR; /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
  memcpy(s_last_payload, data, 8U); h->Instance->TXBRP = 1U; h->Instance->TXBTO = 0U; /* 按有效长度复制模型数据，不使用可能未对齐的整数指针强转。 */
  return HAL_OK; /* 模拟本次HAL操作成功；真实硬件行为不由该返回值证明。 */
}
/**
 * @brief 返回最新发送buffer位掩码。
 * @Pro 生产代码使用位掩码，不是buffer编号。
 * 1. 检查当前句柄；
 * 2. 返回buffer0对应的bit0。
 * @param h 句柄。
 * @return 1。
 */
uint32_t HAL_FDCAN_GetLatestTxFifoQRequestBuffer(FDCAN_HandleTypeDef *h) { Stage6_CheckHandle(h); return 1U; } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 返回模拟Rx FIFO0填充量。
 * @Pro 回调应持续取空FIFO，不只读取一帧。
 * 1. 检查选中句柄和FIFO号；
 * 2. 返回剩余量。
 * @param h 句柄。
 * @param fifo FIFO号。
 * @return 填充量。
 */
uint32_t HAL_FDCAN_GetRxFifoFillLevel(FDCAN_HandleTypeDef *h, uint32_t fifo)
{ Stage6_CheckHandle(h); assert(fifo == FDCAN_RX_FIFO0); return s_rx_pending; } /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
/**
 * @brief 模拟读取一帧FIFO消息。
 * @Pro 用相同帧突发输入验证软件队列满时丢新不覆旧。
 * 1. 检查句柄、FIFO和剩余量；
 * 2. 阶段7返回读取失败；
 * 3. 正常则复制帧头、清零数据并递减填充量。
 * @param h 句柄。
 * @param fifo FIFO号。
 * @param header 输出头。
 * @param data 输出数据。
 * @return HAL结果。
 */
HAL_StatusTypeDef HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef *h, uint32_t fifo, FDCAN_RxHeaderTypeDef *header, uint8_t *data)
{
  Stage6_CheckHandle(h); assert(fifo == FDCAN_RX_FIFO0 && s_rx_pending > 0U); /* 先断言HAL参数与编译选择一致，阻止跨控制器操作。 */
  if (s_fail_stage == 7) return HAL_ERROR; /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
  *header = s_rx_header; memset(data, 0, 8U); --s_rx_pending; return HAL_OK; /* 设置本用例明确的初始字节状态；不会替代真实ECU擦除/Cache验证。 */
}

/**
 * @brief 验证端口选择、NULL/异通道拒绝和清理结果。
 * @Pro 两种宏分别编译同一份测试，所有HAL桩都核对句柄一致性。
 * 1. 调用选中初始化，确认只调用一个MX入口；
 * 2. 验证当前、另一通道和NULL句柄；
 * 3. 注入Stop及DeInit错误，确认两个清理函数均被调用且结果准确。
 * @return 无。
 */
static void Stage6_TestPort(void) /* 验证编译通道选择与清理调用，不模拟真实GPIO初始化。 */
{
  FDCAN_HandleTypeDef *selected = FdcanChannel_GetHandle(); /**< 当前编译选中通道。 */
  FDCAN_HandleTypeDef *other = (selected == &hfdcan1) ? &hfdcan2 : &hfdcan1; /**< 未选通道。 */
  FdcanChannel_InitializeSelected(); /* 只调用编译选中的MX入口；另一通道计数应保持为零。 */
  assert(s_init_a + s_init_b == 1U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert((FdcanChannel_GetSelectedChannel() == FDCAN_CHANNEL_A) ? s_init_a == 1U : s_init_b == 1U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(FdcanChannel_IsSelectedHandle(selected) && !FdcanChannel_IsSelectedHandle(other)); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(!FdcanChannel_IsSelectedHandle(NULL)); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  s_fail_stage = 5; assert(!FdcanChannel_StopAndDeInit()); /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  s_fail_stage = 6; assert(!FdcanChannel_StopAndDeInit()); /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  s_fail_stage = -1; assert(FdcanChannel_StopAndDeInit()); /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  assert(s_stop_calls == 3U && s_deinit_calls == 3U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
}

/**
 * @brief 验证初始化各步骤失败都禁止收发。
 * @Pro 每个operational=true必须有完整Filter->Start->Notification成功链。
 * 1. 逐项注入四个初始化阶段失败；
 * 2. 检查不可运行且HAL错误计数；
 * 3. 解除故障并确认正常初始化。
 * @return 无。
 */
static void Stage6_TestInitFailures(void) /* 逐项验证初始化失败不能发布可运行状态。 */
{
  can_if_stats_t stats; /**< 当前失败计数快照。 */
  int stage; /**< HAL初始化失败点。 */
  for (stage = 0; stage < 4; ++stage) /* 遍历限定故障阶段，避免遗漏擦除或初始化中的中间步骤。 */
  {
    s_fail_stage = stage; assert(!CanIf_Init() && !CanIf_IsOperational()); /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
    CanIf_GetStats(&stats); assert(stats.hal_errors == 1U); /* 读取真实CanIf累计计数，而不是测试桩预设成功结果。 */
  }
  s_fail_stage = -1; assert(CanIf_Init() && CanIf_IsOperational()); /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
}

/**
 * @brief 验证非选中回调、突发队列满和非法硬件帧拒绝。
 * @Pro 两路共享HAL回调，只有当前选中控制器的数据可进入软件队列。
 * 1. 用另一通道触发RX回调，确认硬件消息未被消费；
 * 2. 用当前通道连续注入8帧，确认7槽入队和1帧丢弃；
 * 3. 取空队列并核对无额外旧帧；
 * 4. 分别注入错误ID和HAL读取失败，检查对应统计。
 * @return 无。
 */
static void Stage6_TestReceive(void) /* 检查异通道回调隔离和FIFO突发输入的软件队列边界。 */
{
  FDCAN_HandleTypeDef *h = FdcanChannel_GetHandle(); /**< 所选通道。 */
  FDCAN_HandleTypeDef *other = (h == &hfdcan1) ? &hfdcan2 : &hfdcan1; /**< 未选通道。 */
  can_if_frame_t frame; can_if_stats_t stats; /**< 消费输出与统计快照。 */
  unsigned count = 0U; /**< 实际取出的帧数。 */
  assert(CanIf_Init()); /* 核对可运行许可必须与初始化成功或当前控制器故障状态一致。 */
  s_rx_header.Identifier = 0x7E0U; s_rx_header.IdType = FDCAN_STANDARD_ID; /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  s_rx_header.RxFrameType = FDCAN_DATA_FRAME; s_rx_header.DataLength = 8U; /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  s_rx_pending = 8U; HAL_FDCAN_RxFifo0Callback(other, FDCAN_IT_RX_FIFO0_NEW_MESSAGE); /* 调用真实接收回调，验证是否消费当前控制器的FIFO。 */
  assert(s_rx_pending == 8U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  HAL_FDCAN_RxFifo0Callback(h, FDCAN_IT_RX_FIFO0_NEW_MESSAGE); /* 调用真实接收回调，验证是否消费当前控制器的FIFO。 */
  while (CanIf_Receive(&frame)) { assert(frame.id == 0x7E0U); ++count; } /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  CanIf_GetStats(&stats); assert(count == 7U && stats.rx_frames == 7U && stats.rx_dropped == 1U); /* 读取真实CanIf累计计数，而不是测试桩预设成功结果。 */
  s_rx_header.Identifier = 0x123U; s_rx_pending = 1U; /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  HAL_FDCAN_RxFifo0Callback(h, FDCAN_IT_RX_FIFO0_NEW_MESSAGE); /* 调用真实接收回调，验证是否消费当前控制器的FIFO。 */
  CanIf_GetStats(&stats); assert(stats.rx_dropped == 2U && !CanIf_Receive(&frame)); /* 读取真实CanIf累计计数，而不是测试桩预设成功结果。 */
  s_fail_stage = 7; s_rx_pending = 1U; /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  HAL_FDCAN_RxFifo0Callback(h, FDCAN_IT_RX_FIFO0_NEW_MESSAGE); /* 调用真实接收回调，验证是否消费当前控制器的FIFO。 */
  CanIf_GetStats(&stats); assert(stats.hal_errors == 1U); /* 读取真实CanIf累计计数，而不是测试桩预设成功结果。 */
  s_fail_stage = -1; s_rx_pending = 0U; /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
}

/**
 * @brief 验证Tx忙/失败、补零、硬件确认、重初始化与bus-off。
 * @Pro 复位只能由本次响应物理成功放行，不允许排队状态或历史完成记录代替。
 * 1. 注入FIFO无空位及HAL提交失败，检查返回值和统计；
 * 2. 提交短复位响应，检查补零且挂起时不确认；
 * 3. 模拟成功发送后确认，再重新初始化，旧成功位必须失效；
 * 4. 注入异通道bus-off应被忽略，当前通道bus-off应撤销运行与复位许可。
 * @return 无。
 */
static void Stage6_TestTransmit(void) /* 验证发送忙、提交失败与本次复位响应的硬件成功条件。 */
{
  FDCAN_HandleTypeDef *h = FdcanChannel_GetHandle(); /**< 所选控制器。 */
  FDCAN_HandleTypeDef *other = (h == &hfdcan1) ? &hfdcan2 : &hfdcan1; /**< 异通道。 */
  can_if_frame_t frame = {.id = 0x7E8U, .data = {2, 0x51, 1}, .length = 3}; /**< 复位响应。 */
  can_if_stats_t stats; size_t i; /**< 统计快照与补零检查下标。 */
  assert(CanIf_Init()); /* 核对可运行许可必须与初始化成功或当前控制器故障状态一致。 */
  s_free_tx = 0U; assert(!CanIf_Transmit(&frame)); /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  s_free_tx = 1U; s_fail_stage = 4; assert(!CanIf_Transmit(&frame)); /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  s_fail_stage = -1; CanIf_ArmResetResponse(); assert(CanIf_Transmit(&frame)); /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
  for (i = 3U; i < 8U; ++i) assert(s_last_payload[i] == 0U); /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  assert(!CanIf_ResetResponseComplete()); /* 复位许可只能来自本次响应成功发送；挂起、失败或历史完成均不算成功。 */
  h->Instance->TXBRP = 0U; assert(!CanIf_ResetResponseComplete()); /* 取消/失败不等于成功。 */
  h->Instance->TXBTO = 1U; assert(CanIf_ResetResponseComplete()); /* 模拟当前控制器挂起/成功位变化，用于区分排队、取消和物理成功。 */
  frame.data[0] = 3U; frame.data[1] = 0x7FU; frame.data[2] = 0x31U; frame.data[3] = 0x78U;
  frame.length = 4U; CanIf_ArmErasePendingResponse();
  assert(!CanIf_ErasePendingResponseComplete()); /* 上一帧的成功位不能授权擦除。 */
  assert(CanIf_Transmit(&frame) && !CanIf_ErasePendingResponseComplete()); /* 入FIFO后仍须等Tx Complete。 */
  h->Instance->TXBRP = 0U; assert(!CanIf_ErasePendingResponseComplete()); /* 请求结束但未成功不能擦除。 */
  h->Instance->TXBTO = 1U; assert(CanIf_ErasePendingResponseComplete()); /* 本次0x78发送成功才放行。 */
  assert(CanIf_Init()); assert(!CanIf_ResetResponseComplete()); /* 撤销历史事务。 */
  assert(!CanIf_ErasePendingResponseComplete()); /* 初始化清除旧擦除响应确认。 */
  frame.data[0] = 2U; frame.data[1] = 0x51U; frame.data[2] = 1U; frame.length = 3U;
  HAL_FDCAN_ErrorStatusCallback(other, FDCAN_IT_BUS_OFF); assert(CanIf_IsOperational()); /* 向真实错误回调发布控制器状态，检查异通道事件隔离。 */
  CanIf_ArmResetResponse(); assert(CanIf_Transmit(&frame));
  h->Instance->TXBRP = 0U; h->Instance->TXBTO = 1U; /* 模拟当前控制器挂起/成功位变化，用于区分排队、取消和物理成功。 */
  HAL_FDCAN_ErrorStatusCallback(h, FDCAN_IT_BUS_OFF); /* 向真实错误回调发布控制器状态，检查异通道事件隔离。 */
  assert(!CanIf_IsOperational() && !CanIf_ResetResponseComplete() && !CanIf_Transmit(&frame)); /* 核对可运行许可必须与初始化成功或当前控制器故障状态一致。 */
  CanIf_GetStats(&stats); assert((stats.error_status & FDCAN_IT_BUS_OFF) != 0U); /* 读取真实CanIf累计计数，而不是测试桩预设成功结果。 */
}

/**
 * @brief 执行真实CanIf和通道端口的阶段六模型测试。
 * @Pro 宏切换不复制测试逻辑，分别验证CAN A和CAN B。
 * 1. 验证端口选择和清理；
 * 2. 验证初始化、接收及发送故障路径；
 * 3. 输出当前通道PASS。
 * @return 全部断言通过返回0。
 */
int main(void)
{
  Stage6_TestPort(); Stage6_TestInitFailures(); Stage6_TestReceive(); Stage6_TestTransmit(); /* 验证编译通道选择与清理调用，不模拟真实GPIO初始化。 */
  printf("Stage6 real CanIf/channel %lu: PASS\n", (unsigned long)FdcanChannel_GetSelectedChannel()); /* 全部前置断言已通过后才打印PASS，不能以该文本代替进程退出码。 */
  return 0; /* 只有本入口此前全部断言通过才返回成功退出码。 */
}
