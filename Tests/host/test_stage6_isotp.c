/* 复用阶段2的确定性CAN队列桩，不改动任何既有测试或注释。
 * main重命名允许新入口先执行原测试；发送桩重命名允许在同一出口注入失败。 */
#define main Stage6_BaseIsoTpTests /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#define CanIf_Transmit Stage6_RecordTransmit /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#include "test_isotp_transport.c" /* 仅测试翻译单元复用原夹具或生产实现，原文件和注释不被改写。 */
#undef CanIf_Transmit /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */
#undef main /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */

static bool s_stage6_tx_fail; /**< 当前CAN发送失败注入开关，关闭时仍使用原记录队列。 */

/**
 * @brief 在真实ISO-TP发送出口注入可恢复的CAN提交失败。
 * @Pro 原测试桩只模拟成功，无法证明SF、FF、CF和流控发送失败都能终止事务。
 * 1. 检查本用例的失败开关；置位时拒绝发送且不记录帧；
 * 2. 未置位时转调原记录桩，保持阶段2成功路径不变。
 * @param frame 适配器提交的完整CAN帧。
 * @return 注入失败返回false，否则返回原记录结果。
 */
bool CanIf_Transmit(const can_if_frame_t *frame)
{
  return s_stage6_tx_fail ? false : Stage6_RecordTransmit(frame); /* 统一硬件出口。 */
}

/**
 * @brief 恢复独立ISO-TP用例的时基、队列和传输实例。
 * @Pro 新异常用例不能继承前一次失败开关或完成槽。
 * 1. 关闭CAN失败注入；
 * 2. 清空原测试的全部CAN队列和假时钟；
 * 3. 用生产初始化函数清空transport并绑定函数表。
 * @param tp 被测传输实例。
 * @return 无返回值。
 */
static void Stage6_ResetTp(iso14229_stm32_fdcan_t *tp) /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
{
  s_stage6_tx_fail = false; /* 独立用例默认发送成功。 */
  reset_fake();            /* 保留原测试初态合同。 */
  IsoTpStm32Fdcan_Init(tp); /* 真正初始化生产实现。 */
}

/**
 * @brief 确认协议异常后下一条合法SF可以恢复接收。
 * @Pro 错误快照用于诊断，但不能永久堵住下一条全新请求。
 * 1. 注入合法的一字节请求；
 * 2. 要求轮询清除旧错误并报告完成；
 * 3. 从生产recv取出且核对实际payload。
 * @param tp 已经历一次异常的transport。
 * @return 无返回值；恢复失败即assert终止。
 */
static void Stage6_AssertRecovered(iso14229_stm32_fdcan_t *tp) /* 发送下一条完整SF，检查错误快照不会永久阻塞新请求。 */
{
  uint8_t sf[8] = {1U, 0x3EU}; /**< 用于建立新接收事务的最短SF。 */
  uint8_t out[8] = {0};        /**< 实际接收输出，不直接读取内部缓冲。 */
  inject(sf); /* 向接收队列发布本用例报文，仍由真实传输解析决定是否接纳。 */
  assert((UDSTpPoll(&tp->base) & UDS_TP_ERR) == 0U); /* 旧错误不再污染新事务。 */
  assert(UDSTpRecv(&tp->base, out, sizeof(out), NULL) == 1); /* 从生产接收出口检查返回长度，避免仅观察内部完成标志。 */
  assert(out[0] == 0x3EU); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
}

/**
 * @brief 覆盖短DLC、错误ID、未知PCI和非法SF/FF长度。
 * @Pro 异常数据必须先被传输层拒绝，不能把残缺payload交给UDS。
 * 1. 枚举全部非8字节长度，并分别注入目标ID；
 * 2. 逐个确认错误状态且无完成报文，再测试新SF恢复；
 * 3. 枚举未知PCI和非法SF/FF声明；
 * 4. 验证错误ID同样不能形成UDS请求。
 * @return 无返回值；每种异常都必须符合相同拒绝规则。
 */
static void Stage6_TestMalformed(void) /* 验证DLC、PCI、声明长度及ID在传输边界被拒绝。 */
{
  iso14229_stm32_fdcan_t tp; /**< 每个枚举项独立初始化的生产transport。 */
  const uint8_t lengths[] = {0, 1, 2, 3, 4, 5, 6, 7, 9, 255}; /**< 非法CAN长度集合。 */
  const uint8_t malformed[][8] = { /**< 固定8字节但PCI或声明长度非法的N_PDU集合。 */
    {0x00}, {0x08}, {0x0F}, {0x10, 0}, {0x10, 7}, {0x11, 1},
    {0x1F, 0xFF}, {0x40}, {0x50}, {0xF0}
  };
  size_t i; /**< 枚举下标，不参与协议状态。 */
  for (i = 0U; i < sizeof(lengths); ++i) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  {
    Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
    s_rx[0].id = CAN_IF_REQUEST_ID; /* 手工构造异常DLC，绕过正常注入辅助函数。 */
    s_rx[0].length = lengths[i];
    s_rx_head = 1U; /* 控制独立HAL/FIFO模型输入，用真实CanIf回调核对过滤与错误处理。 */
    assert((UDSTpPoll(&tp.base) & UDS_TP_ERR) != 0U); /* 本轮非法输入必须发布传输错误，不能静默交付UDS。 */
    assert(!tp.rx_complete); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
    Stage6_AssertRecovered(&tp); /* 发送下一条完整SF，检查错误快照不会永久阻塞新请求。 */
  }
  for (i = 0U; i < sizeof(malformed) / sizeof(malformed[0]); ++i) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  {
    Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
    inject(malformed[i]); /* 向接收队列发布本用例报文，仍由真实传输解析决定是否接纳。 */
    assert((UDSTpPoll(&tp.base) & UDS_TP_ERR) != 0U); /* 本轮非法输入必须发布传输错误，不能静默交付UDS。 */
    assert(!tp.rx_complete); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
    Stage6_AssertRecovered(&tp); /* 发送下一条完整SF，检查错误快照不会永久阻塞新请求。 */
  }
  Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  inject(malformed[0]); /* 向接收队列发布本用例报文，仍由真实传输解析决定是否接纳。 */
  s_rx[0].id = 0x123U; /* 即使软件桩漏过硬件过滤，错误ID仍被适配器复核拒绝。 */
  assert((UDSTpPoll(&tp.base) & UDS_TP_ERR) != 0U); /* 本轮非法输入必须发布传输错误，不能静默交付UDS。 */
}

/**
 * @brief 验证孤立、跳号和重复CF不能形成损坏报文。
 * @Pro ISO-TP的CF重复与UDS的完整数据块重传不是同一概念；前者破坏重组顺序。
 * 1. 注入没有FF上下文的CF并检查序号错误；
 * 2. 重新建FF后注入跳号CF，要求终止接收；
 * 3. 再建FF、接收第一个合法CF后重复该帧；
 * 4. 确认重复帧不再推进偏移且没有完整报文，然后检查新SF恢复。
 * @return 无返回值。
 */
static void Stage6_TestSequence(void) /* 检查CF必须依次重组；孤立、跳号及重复帧均不能推进旧事务。 */
{
  iso14229_stm32_fdcan_t tp; /**< 被测多帧接收上下文。 */
  uint8_t ff[8] = {0x10, 20, 1, 2, 3, 4, 5, 6}; /**< 声明20字节的首帧。 */
  uint8_t cf[8] = {0x21, 7, 8, 9, 10, 11, 12, 13}; /**< 第一个合法SN=1连续帧。 */
  Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  inject(cf); /* 按本用例时序向FIFO桩注入CF，是否接纳由真实序号/截止点检查决定。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(tp.last_error == ISO_TP_ERROR_SEQUENCE); /* 重组序号错误必须被记录，不能继续拼成错误的完整PDU。 */
  Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  inject(ff); /* 注入首帧建立多帧上下文，后续必须经过流控与容量检查。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  cf[0] = 0x23U; /* 缺失SN=1、2，不能静默拼接SN=3。 */
  inject(cf); /* 按本用例时序向FIFO桩注入CF，是否接纳由真实序号/截止点检查决定。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(tp.last_error == ISO_TP_ERROR_SEQUENCE && tp.rx_offset == 6U); /* 重组序号错误必须被记录，不能继续拼成错误的完整PDU。 */
  Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  cf[0] = 0x21U; /* 改变连续帧序号以构造对应序列用例，payload布局维持不变。 */
  inject(ff); /* 注入首帧建立多帧上下文，后续必须经过流控与容量检查。 */
  inject(cf); /* 按本用例时序向FIFO桩注入CF，是否接纳由真实序号/截止点检查决定。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(tp.rx_offset == 13U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  inject(cf); /* 重复SN=1不能成为下一段数据。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(tp.last_error == ISO_TP_ERROR_SEQUENCE && tp.rx_offset == 13U); /* 重组序号错误必须被记录，不能继续拼成错误的完整PDU。 */
  assert(!tp.rx_complete && !tp.rx_in_progress); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  Stage6_AssertRecovered(&tp); /* 发送下一条完整SF，检查错误快照不会永久阻塞新请求。 */
}

/**
 * @brief 验证截止点到达和Tick回绕后的迟到CF/FC被拒绝。
 * @Pro 必须在解析迟到帧之前检查旧截止点，不能用新帧刷新超时。
 * 1. 在普通Tick和UINT32回绕附近分别建立接收/发送等待；
 * 2. 把时间推进到N_Cr或N_Bs恰好到期；
 * 3. 注入迟到CF或CTS，要求TIMEOUT且偏移不推进；
 * 4. 检查新请求恢复及NULL poll安全返回。
 * @return 无返回值。
 */
static void Stage6_TestDeadlines(void) /* 在普通时基和回绕时基检查迟到CF/FC不刷新旧截止点。 */
{
  iso14229_stm32_fdcan_t tp; /**< 同时验证两个时间域的生产实例。 */
  uint8_t ff[8] = {0x10, 20}; /**< 接收方向的首帧。 */
  uint8_t cf[8] = {0x21};     /**< 正确序号但超过截止点的CF。 */
  uint8_t fc[8] = {0x30};     /**< 正确格式但迟到的CTS。 */
  uint8_t payload[20] = {0};  /**< 发送方向的合法多帧payload。 */
  unsigned pass;             /**< 普通Tick与回绕Tick两轮枚举。 */
  for (pass = 0U; pass < 2U; ++pass) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  {
    Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
    s_now_ms = (pass == 0U) ? 100U : UINT32_MAX - 50U; /* 自然无符号回绕。 */
    inject(ff); /* 注入首帧建立多帧上下文，后续必须经过流控与容量检查。 */
    (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
    s_now_ms += ISO_TP_N_CR_MS; /* 推进可控主机时基，使真实P2/S3/N_Cr/N_Bs检查面对指定时间边界。 */
    inject(cf); /* 按本用例时序向FIFO桩注入CF，是否接纳由真实序号/截止点检查决定。 */
    (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
    assert(tp.last_error == ISO_TP_ERROR_TIMEOUT && tp.rx_offset == 6U); /* 截止点已到期；错误必须为TIMEOUT，迟到帧不得推进旧偏移。 */
    Stage6_AssertRecovered(&tp); /* 发送下一条完整SF，检查错误快照不会永久阻塞新请求。 */
    Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
    s_now_ms = (pass == 0U) ? 100U : UINT32_MAX - 50U; /* 推进可控主机时基，使真实P2/S3/N_Cr/N_Bs检查面对指定时间边界。 */
    assert(UDSTpSend(&tp.base, payload, sizeof(payload), NULL) == 20); /* 真实发送接口必须接受当前合法PDU，建立后续流控/故障测试初态。 */
    s_now_ms += ISO_TP_N_BS_MS; /* 推进可控主机时基，使真实P2/S3/N_Cr/N_Bs检查面对指定时间边界。 */
    inject(fc); /* 发布指定流控帧，验证发送状态机的等待与放行规则。 */
    (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
    assert(tp.last_error == ISO_TP_ERROR_TIMEOUT && tp.tx_offset == 6U); /* 截止点已到期；错误必须为TIMEOUT，迟到帧不得推进旧偏移。 */
    assert(!tp.tx_in_progress); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  }
  assert((tp.base.poll(NULL) & UDS_TP_ERR) != 0U); /* 直接测适配器空句柄，不经过旧桩的解引用。 */
}

/**
 * @brief 验证WAIT上限、非法FC参数、BS=1和微秒STmin保守映射。
 * @Pro 流控异常不能放行无限发送；合法限流又不能被错误拒绝。
 * 1. 接受前三个WAIT，并拒绝第四个WAIT；
 * 2. 枚举Overflow、非法FS和保留STmin，检查发送终止；
 * 3. 接受BS=1及100微秒STmin，确认未满1毫秒不能发送；
 * 4. 到期只发送一个CF，再进入下一轮FC等待。
 * @return 无返回值。
 */
static void Stage6_TestFlowControl(void) /* 分别验证WAIT上限、拒绝参数及合法BS/STmin限流。 */
{
  iso14229_stm32_fdcan_t tp; /**< 被测发送状态机。 */
  uint8_t payload[30] = {0}; /**< 至少需要多个CF的完整响应。 */
  uint8_t wait[8] = {0x31};  /**< FlowStatus=WAIT的流控帧。 */
  const uint8_t invalid[][8] = {{0x32}, {0x33}, {0x30, 0, 0x80},
      {0x30, 0, 0xF0}, {0x30, 0, 0xFA}, {0x30, 0, 0xFF}}; /**< 拒绝集合。 */
  uint8_t cts[8] = {0x30, 1, 0xF1}; /**< BS=1，STmin=100微秒。 */
  size_t i; /**< 流控枚举下标。 */
  Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  assert(UDSTpSend(&tp.base, payload, sizeof(payload), NULL) == 30); /* 真实发送接口必须接受当前合法PDU，建立后续流控/故障测试初态。 */
  for (i = 0U; i < 3U; ++i) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  {
    inject(wait); /* 发布指定流控帧，验证发送状态机的等待与放行规则。 */
    assert((UDSTpPoll(&tp.base) & UDS_TP_ERR) == 0U); /* 前三帧仍有等待上下文。 */
  }
  inject(wait); /* 发布指定流控帧，验证发送状态机的等待与放行规则。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(tp.last_error == ISO_TP_ERROR_FLOW_STATUS); /* 流控超过允许等待次数后必须停止本次发送。 */
  for (i = 0U; i < sizeof(invalid) / sizeof(invalid[0]); ++i) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  {
    Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
    assert(UDSTpSend(&tp.base, payload, sizeof(payload), NULL) == 30); /* 真实发送接口必须接受当前合法PDU，建立后续流控/故障测试初态。 */
    inject(invalid[i]); /* 向接收队列发布本用例报文，仍由真实传输解析决定是否接纳。 */
    assert((UDSTpPoll(&tp.base) & UDS_TP_ERR) != 0U); /* 本轮非法输入必须发布传输错误，不能静默交付UDS。 */
    assert(!tp.tx_in_progress); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  }
  Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  assert(UDSTpSend(&tp.base, payload, sizeof(payload), NULL) == 30); /* 真实发送接口必须接受当前合法PDU，建立后续流控/故障测试初态。 */
  inject(cts); /* 发布指定流控帧，验证发送状态机的等待与放行规则。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(s_tx_count == 1U && tp.tx_stmin_ms == 1U); /* 不早于Tester要求。 */
  ++s_now_ms; /* 推进可控主机时基，使真实P2/S3/N_Cr/N_Bs检查面对指定时间边界。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(s_tx_count == 2U && tp.tx_wait_fc); /* BS=1只放行一个CF。 */
}

/**
 * @brief 验证SF、FF、接收CTS和CF四个硬件出口的失败记录。
 * @Pro 返回失败之外还必须保存CAN_TX诊断原因，并清除活动状态。
 * 1. 注入SF和FF提交失败，分别检查错误快照；
 * 2. 在接收FF时拒绝ECU的CTS，确认接收停止；
 * 3. 允许发送FF/接收CTS后拒绝第一个CF，确认发送停止；
 * 4. 关闭失败注入并确认后续新SF能够接收。
 * @return 无返回值。
 */
static void Stage6_TestSendFailures(void) /* 对SF、FF、CTS和CF的统一CAN出口注入失败。 */
{
  iso14229_stm32_fdcan_t tp; /**< 被测收发状态机。 */
  uint8_t payload[20] = {0}; /**< SF测试使用首字节，FF测试使用完整数组。 */
  uint8_t ff[8] = {0x10, 20}; /**< 触发ECU发送CTS的接收首帧。 */
  uint8_t cts[8] = {0x30};    /**< 允许发送CF的流控。 */
  Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  s_stage6_tx_fail = true; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
  assert(UDSTpSend(&tp.base, payload, 1U, NULL) == -1); /* 注入失败时发送接口必须返回失败，不得被记录为成功排队。 */
  assert(tp.last_error == ISO_TP_ERROR_CAN_TX); /* 硬件提交失败必须保留CAN_TX原因，并按适用方向终止传输。 */
  assert(UDSTpSend(&tp.base, payload, sizeof(payload), NULL) == -1); /* 注入失败时发送接口必须返回失败，不得被记录为成功排队。 */
  assert(tp.last_error == ISO_TP_ERROR_CAN_TX && !tp.tx_in_progress); /* 硬件提交失败必须保留CAN_TX原因，并按适用方向终止传输。 */
  inject(ff); /* 注入首帧建立多帧上下文，后续必须经过流控与容量检查。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(tp.last_error == ISO_TP_ERROR_CAN_TX && !tp.rx_in_progress); /* 硬件提交失败必须保留CAN_TX原因，并按适用方向终止传输。 */
  Stage6_ResetTp(&tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  assert(UDSTpSend(&tp.base, payload, sizeof(payload), NULL) == 20); /* 真实发送接口必须接受当前合法PDU，建立后续流控/故障测试初态。 */
  s_stage6_tx_fail = true; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
  inject(cts); /* 发布指定流控帧，验证发送状态机的等待与放行规则。 */
  (void)UDSTpPoll(&tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(tp.last_error == ISO_TP_ERROR_CAN_TX && !tp.tx_in_progress); /* 硬件提交失败必须保留CAN_TX原因，并按适用方向终止传输。 */
  s_stage6_tx_fail = false; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
  Stage6_AssertRecovered(&tp); /* 发送下一条完整SF，检查错误快照不会永久阻塞新请求。 */
}

/**
 * @brief 验证未消费报文保护、容量不足和结构边界哨兵。
 * @Pro 大量异常帧除了不能崩溃，还必须守住静态buffer所在对象的边界。
 * 1. 注入两条未及时消费的SF，确认后一条不覆盖前一条；
 * 2. 对容量不足的recv检查Overflow且目标哨兵不被改写；
 * 3. 用固定种子产生10000帧状态相关随机输入，逐轮推进实际poll/recv；
 * 4. 每轮核对transport外哨兵和内部偏移上限，使负向测试可重复。
 * @return 无返回值；不把随机测试等同于协议认证或真实总线验证。
 */
static void Stage6_TestCanariesAndRandom(void) /* 检查静态对象哨兵与1万帧确定性随机输入下的容量不变量。 */
{
  struct {
    uint32_t before;                /**< transport前方写越界检测哨兵。 */
    iso14229_stm32_fdcan_t tp;       /**< 随机序列持续推进的真实状态对象。 */
    uint32_t after;                 /**< transport后方写越界检测哨兵。 */
  } guarded;
  uint8_t output[256] = {0};        /**< 完整接收输出数组。 */
  uint8_t sf[8] = {3, 0x22, 0xF1, 0x90}; /**< 正常三字节DID请求。 */
  uint32_t random = 0x14229006UL;    /**< 固定随机种子，确保复现相同输入序列。 */
  size_t i, j;                      /**< 帧枚举和字节枚举下标。 */
  guarded.before = guarded.after = 0xA55AA55AUL; /* 布置边界哨兵或输出初值，使越界/意外覆盖可被后续断言检测。 */
  Stage6_ResetTp(&guarded.tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  inject(sf); /* 向接收队列发布本用例报文，仍由真实传输解析决定是否接纳。 */
  (void)UDSTpPoll(&guarded.tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  sf[1] = 0x11U; /* 未消费完成槽时，后来的新SF不能覆盖旧0x22。 */
  inject(sf); /* 向接收队列发布本用例报文，仍由真实传输解析决定是否接纳。 */
  (void)UDSTpPoll(&guarded.tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  assert(UDSTpRecv(&guarded.tp.base, output, sizeof(output), NULL) == 3); /* 从生产接收出口检查返回长度，避免仅观察内部完成标志。 */
  assert(output[0] == 0x22U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  Stage6_ResetTp(&guarded.tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  inject(sf); /* 向接收队列发布本用例报文，仍由真实传输解析决定是否接纳。 */
  (void)UDSTpPoll(&guarded.tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
  output[0] = 0xA5U; /* 布置边界哨兵或输出初值，使越界/意外覆盖可被后续断言检测。 */
  assert(UDSTpRecv(&guarded.tp.base, output, 2U, NULL) == -1); /* 从生产接收出口检查返回长度，避免仅观察内部完成标志。 */
  assert(output[0] == 0xA5U && guarded.tp.last_error == ISO_TP_ERROR_OVERFLOW); /* 哨兵与偏移容量必须始终保持不变量，检测模型对象边界破坏。 */
  Stage6_ResetTp(&guarded.tp); /* 清除队列和时基并调用真实传输初始化，使当前用例独立。 */
  for (i = 0U; i < 10000U; ++i) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  {
    can_if_frame_t frame = {0}; /**< 每轮随机化的完整软件帧，不伪造数组外内存。 */
    for (j = 0U; j < sizeof(frame.data); ++j) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
    {
      random = random * 1664525UL + 1013904223UL; /* 无符号LCG允许自然回绕。 */
      frame.data[j] = (uint8_t)(random >> 24U); /* 设置随机帧的模型输入字段，目标解析不能信任其ID和声明长度。 */
    }
    frame.id = ((i % 11U) == 0U) ? 0x123U : CAN_IF_REQUEST_ID; /* 设置随机帧的模型输入字段，目标解析不能信任其ID和声明长度。 */
    frame.length = (uint8_t)(i % 10U); /* 包含0..7短帧和9字节非法声明。 */
    s_rx_head = 1U; s_rx_tail = 0U; s_rx[0] = frame; /* 每轮独立注入槽。 */
    s_tx_count = 0U; s_now_ms += 17U; /* 留足发送记录容量并推进超时。 */
    (void)UDSTpPoll(&guarded.tp.base); /* 推进真实收发状态机；此处结果由下一条状态/偏移断言核对。 */
    if (guarded.tp.rx_complete) (void)UDSTpRecv(&guarded.tp.base, output, sizeof(output), NULL); /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
    assert(guarded.before == 0xA55AA55AUL && guarded.after == 0xA55AA55AUL); /* 哨兵与偏移容量必须始终保持不变量，检测模型对象边界破坏。 */
    assert(guarded.tp.rx_offset <= 256U && guarded.tp.tx_offset <= 256U); /* 哨兵与偏移容量必须始终保持不变量，检测模型对象边界破坏。 */
  }
}

/**
 * @brief 执行旧ISO-TP回归及阶段六新增异常输入测试。
 * @Pro 保留原阶段2验收，同时增加错误恢复、迟到帧和硬件失败门槛。
 * 1. 执行原测试入口并要求返回成功；
 * 2. 依次运行全部新增确定性用例；
 * 3. 输出PASS，供阶段六总测试脚本检查退出码。
 * @return 所有断言通过返回0。
 */
int main(void)
{
  assert(Stage6_BaseIsoTpTests() == 0); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  Stage6_TestMalformed(); /* 验证DLC、PCI、声明长度及ID在传输边界被拒绝。 */
  Stage6_TestSequence(); /* 检查CF必须依次重组；孤立、跳号及重复帧均不能推进旧事务。 */
  Stage6_TestDeadlines(); /* 在普通时基和回绕时基检查迟到CF/FC不刷新旧截止点。 */
  Stage6_TestFlowControl(); /* 分别验证WAIT上限、拒绝参数及合法BS/STmin限流。 */
  Stage6_TestSendFailures(); /* 对SF、FF、CTS和CF的统一CAN出口注入失败。 */
  Stage6_TestCanariesAndRandom(); /* 检查静态对象哨兵与1万帧确定性随机输入下的容量不变量。 */
  puts("Stage6 ISO-TP robustness: PASS (10000 deterministic random frames)"); /* 全部前置断言已通过后才打印PASS，不能以该文本代替进程退出码。 */
  return 0; /* 只有本入口此前全部断言通过才返回成功退出码。 */
}
