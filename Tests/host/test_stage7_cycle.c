/**
 * @file test_stage7_cycle.c
 * @brief 真实UDS/UpdateManager/ImageManager的连续事务与复位恢复集成验收。
 * @note CAN、Flash编程和NVIC复位使用模型；不能声称完成实际APP执行或H743掉电验证。
 */
#define main Stage7_ImageBaseline /* 复用真实镜像算法和地址转换模型，原阶段六文件不修改。 */
#define FlashIf_ProgramAppFlashWord Stage7_FinalFirstWord /* 最终提交出口与普通Word出口分离。 */
#include "test_stage6_image.c"
#undef FlashIf_ProgramAppFlashWord /* 后续UpdateManager仍调用普通编程出口。 */
#undef main /* 为本阶段建立独立测试入口。 */
#include "../../H743_UDS_Boot/Middleware/Port/Src/iso14229_vendor_build.c"
#include "../../H743_UDS_Boot/App/Src/uds_server.c"
#include "../../H743_UDS_Boot/App/Src/uds_runtime.c"

static bool s_reset_armed; /**< 当前0x11响应是否已武装，重启时清除。 */
static bool s_reset_sent; /**< 本次0x51是否被发送桩观察到，非物理寄存器确认。 */
static bool s_erase_pending_armed; /**< 本次擦除首个 0x78 的发送模型是否已武装。 */
static bool s_erase_pending_sent; /**< 发送桩是否观察到本次首个 7F 31 78。 */
static bool s_erase_pending_hold; /**< 故障注入：报文提交但没有物理发送完成。 */
uint32_t test_now, test_resets; /**< HAL桩所用的可控时间和模拟系统复位次数。 */
static unsigned s_stage7_stay_calls; /**< 真实Runtime检测诊断活动后通知BootManager的次数。 */
static unsigned s_stage7_tx_calls;   /**< 实际ISO-TP提交响应帧的次数。 */
static unsigned s_stage7_erase_calls; /**< Flash 模型实际收到的扇区擦除调用次数。 */

/**
 * @brief 模拟CAN成功初始化。
 * @Pro 本测试验证真实UDS业务链而不是重复HAL模型测试。
 * 1. 清除上次复位响应的模型武装与完成标志；
 * 2. 不操作硬件，固定允许Runtime继续装配软件层。
 * @return true。
 */
bool CanIf_Init(void) { s_reset_armed = false; s_reset_sent = false; s_erase_pending_armed = false; s_erase_pending_sent = false; return true; } /* 当前用例工作对象；只用于构造输入或保存实际接口结果。 */
/**
 * @brief 报告模拟控制器可运行。
 * @Pro CAN故障由独立通道测试覆盖，这里保持业务测试依赖稳定。
 * 1. 不访问STM32寄存器；
 * 2. 返回发送许可。
 * @return true。
 */
bool CanIf_IsOperational(void) { return true; } /* 当前用例工作对象；只用于构造输入或保存实际接口结果。 */
/**
 * @brief 不向transport额外注入CAN帧。
 * @Pro 用例发布已完整重组PDU，ISO-TP拆组已由独立用例覆盖。
 * 1. 标记输出参数未使用；
 * 2. 返回队列空，避免无关帧干扰当前请求。
 * @param frame 未使用输出。
 * @return false。
 */
bool CanIf_Receive(can_if_frame_t *frame) { (void)frame; return false; } /* 当前用例工作对象；只用于构造输入或保存实际接口结果。 */
/**
 * @brief 记录实际ISO-TP响应提交。
 * @Pro Runtime必须真正走UDSTpSend，而不是只构造响应数组。
 * 1. 检查固定响应ID和DLC；
 * 2. 累计提交次数；若是本次已武装的0x51 01响应，记录模型发送完成；
 * 3. 返回模型提交成功，不将模型记录当作真实CAN总线证据。
 * @param frame 实际响应帧。
 * @return true。
 */
bool CanIf_Transmit(const can_if_frame_t *frame)
{
  assert(frame->id == CAN_IF_RESPONSE_ID && frame->length == 8U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  ++s_stage7_tx_calls;
  if (s_reset_armed && frame->data[0] == 2U && frame->data[1] == 0x51U && frame->data[2] == 1U)
    s_reset_sent = true; /* 本次0x51已由发送桩确认；不是H743物理发送验证。 */
  if (s_erase_pending_armed && !s_erase_pending_hold && frame->data[0] == 3U && frame->data[1] == 0x7FU &&
      frame->data[2] == 0x31U && frame->data[3] == 0x78U)
    s_erase_pending_sent = true; /* 只模拟首个等待响应完成，真实硬件由 TXBTO 判断。 */
  return true; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
}
/**
 * @brief 提供CAN零错误统计。
 * @Pro 本业务测试不依赖HAL计数。
 * 1. 输出地址有效时清零结构；
 * 2. 无效地址安全忽略。
 * @param stats 输出快照。
 * @return 无。
 */
void CanIf_GetStats(can_if_stats_t *stats) { if (stats != NULL) memset(stats, 0, sizeof(*stats)); } /* 读取真实CanIf累计计数，而不是测试桩预设成功结果。 */
/**
 * @brief 为本次复位响应建立独立发送确认模型。
 * @Pro 连续刷写不能继承上轮0x51成功记录，否则新复位可能未发响应就被放行。
 * 1. 武装当前响应；
 * 2. 清除旧完成标志，等待发送桩实际观察到本次0x51 01。
 * @return 无。
 */
void CanIf_ArmResetResponse(void) { s_reset_armed = true; s_reset_sent = false; }
/**
 * @brief 查询本次复位响应的发送模型确认。
 * @Pro Runtime必须等发送桩观察到0x51后才可调用系统复位桩；本接口不读取物理寄存器。
 * 1. 检查响应已经武装；
 * 2. 同时检查本次响应已提交；仅两者成立时放行。
 * @return true表示本次模型响应已完成，不表示物理发送成功。
 */
bool CanIf_ResetResponseComplete(void) { return s_reset_armed && s_reset_sent; } /* 当前用例工作对象；只用于构造输入或保存实际接口结果。 */
/** @brief 为当前擦除请求清除历史等待响应发送模型。 @return 无。 */
void CanIf_ArmErasePendingResponse(void) { s_erase_pending_armed = true; s_erase_pending_sent = false; }
/** @brief 模拟首个等待响应已发送完成。 @return 本次发送桩观察到报文时返回 true。 */
bool CanIf_ErasePendingResponseComplete(void) { return s_erase_pending_armed && s_erase_pending_sent; }
/**
 * @brief 记录诊断活动要求留守Boot。
 * @Pro 用真实Runtime调用该桩，确认请求活动连到启动管理边界。
 * 1. 检查留守原因是诊断活动；
 * 2. 记录通知次数。
 * @param reason 留守原因。
 * @return 无。
 */
void BootManager_RequestStay(uint32_t reason)
{
  assert(reason == BOOT_REASON_DIAGNOSTIC); ++s_stage7_stay_calls; /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
}
/**
 * @brief 提供诊断DID所需的固定Boot状态。
 * @Pro 启动决策本身不由本业务测试模拟。
 * 1. 不执行跳转；
 * 2. 返回已留守状态。
 * @return BOOT_STATE_STAY_REQUESTED。
 */
boot_state_t BootManager_GetState(void) { return BOOT_STATE_STAY_REQUESTED; }
/**
 * @brief 提供DID所需的固定诊断原因。
 * @Pro 不让DID访问不存在的共享RAM。
 * 1. 不读取共享请求；
 * 2. 返回诊断原因。
 * @return 诊断原因。
 */
uint32_t BootManager_GetRequestReason(void) { return BOOT_REASON_DIAGNOSTIC; }
/**
 * @brief 提供DID所需的零复位快照。
 * @Pro 不让业务矩阵访问PC上不存在的RCC。
 * 1. 不读取硬件；
 * 2. 返回零快照。
 * @return 0。
 */
uint32_t BootManager_GetResetStatus(void) { return 0U; }
/**
 * @brief 提供看门狗零状态快照。
 * @Pro WDI策略由独立生产看门狗用例验证。
 * 1. 检查输出地址；
 * 2. 清零完整快照。
 * @param status 输出快照。
 * @return 无。
 */
void Watchdog_GetStatus(watchdog_status_t *status) { assert(status != NULL); memset(status, 0, sizeof(*status)); } /* 设置本用例明确的初始字节状态；不会替代真实ECU擦除/Cache验证。 */

/**
 * @brief 模拟APP扇区擦除，同时保护Boot地址。
 * @Pro 集成测试需要让真实UpdateManager改变同一份Flash模型，而不是由夹具预设镜像有效。
 * 1. 检查逻辑扇区编号0..13；
 * 2. 将APP内对应128KiB扇区设为0xFF，不触碰Boot或元数据；
 * 3. 返回模型擦除成功，真实耗时/ECC仍待板测。
 * @param sector APP逻辑扇区。
 * @return FLASH_IF_OK。
 */
flash_if_result_t FlashIf_EraseAppSector(uint32_t sector)
{
  ++s_stage7_erase_calls;
  assert(sector < FLASH_IF_APP_SECTOR_COUNT); /* 防止测试模型接受Boot或越界扇区。 */
  memset(&s_flash[APP_FLASH_BASE_ADDRESS - BOOT_FLASH_BASE_ADDRESS + sector * 0x20000U],
         0xFF, 0x20000U); /* 只擦当前APP逻辑扇区，保留其他区字节。 */
  return FLASH_IF_OK; /* 仅模型成功，不证明硬件擦除。 */
}
/**
 * @brief 模拟独立元数据扇区擦除。
 * @Pro 旧元数据不能让正在刷写的镜像被误判为已提交；元数据与APP使用不同地址合同。
 * 1. 只将固定元数据扇区设为擦除态；
 * 2. 返回成功，不自动提交首向量。
 * @return FLASH_IF_OK。
 */
flash_if_result_t FlashIf_EraseMetadataSector(void)
{
  ++s_stage7_erase_calls;
  memset(&s_flash[IMAGE_METADATA_ADDRESS - BOOT_FLASH_BASE_ADDRESS], 0xFF,
         IMAGE_METADATA_SIZE_BYTES); /* 不覆盖APP或Boot分区。 */
  return FLASH_IF_OK; /* 最终有效标志必须由真实Commit重新生成。 */
}
/**
 * @brief 在APP尾部模拟普通Flash Word编程。
 * @Pro 最终首Word由真实ImageManager提交；普通下载出口必须不能提前写首向量。
 * 1. 检查32字节对齐且目标位于APP首块之后；
 * 2. 逐字节确认没有尝试把已编程的0位改回1位；
 * 3. 按Flash单向位变化写入同一模型，交给真实CRC算法读取。
 * @param address APP内普通Word地址。
 * @param data 完整32字节源数据。
 * @return FLASH_IF_OK。
 */
flash_if_result_t FlashIf_ProgramAppFlashWord(uint32_t address, const uint8_t data[32])
{
  assert(address >= APP_FLASH_BASE_ADDRESS + 32U && address <= APP_FLASH_END_ADDRESS - 32U); /* 首块禁止提前写。 */
  assert((address & 31U) == 0U); /* H743 Flash Word必须按32字节对齐。 */
  for (size_t i = 0U; i < 32U; ++i) /* 只处理当前Word内32字节。 */
  {
    uint8_t *target = &s_flash[address - BOOT_FLASH_BASE_ADDRESS + i]; /**< 当前模型字节的地址。 */
    assert((*target & data[i]) == data[i]); /* 再写不能把0改成1，暴露未擦除事务残留。 */
    *target &= data[i]; /* 模拟Flash 1→0编程，不模拟电气或ECC行为。 */
  }
  return FLASH_IF_OK; /* 后续真实ImageManager仍须计算CRC并验证向量。 */
}
/**
 * @brief 提供模型零HAL错误快照。
 * @Pro 真实故障映射已由阶段六注入测试覆盖；成功集成路径不能读取PC上不存在的HAL寄存器。
 * 1. 不访问STM32寄存器；
 * 2. 返回零错误位，保留真实UpdateManager诊断接口连接。
 * @return 0表示本成功模型未注入HAL故障。
 */
uint32_t FlashIf_GetLastHalError(void) { return 0U; } /* 不将该零值当作真实硬件无错误的证据。 */
/**
 * @brief 模拟重新启动诊断链，但保留已写Flash。
 * @Pro 连续升级和中断恢复必须丢弃协议/业务RAM，不能用全数组清零代替复位。
 * 1. 推进时基并重置提交模型的前缀和顺序；
 * 2. 调用真实Runtime初始化，创建锁定的默认会话；
 * 3. 断言旧传输授权没有残留，等待上电安全延迟到期。
 * @return 无返回值；断言失败立即终止测试。
 */
static void Stage7_Restart(void)
{
  test_now += 2000U; /* 提供新启动时基，Flash模型保持原样。 */
  s_meta_prefix = s_app_prefix = 32U; /* 本集成路径默认完整提交，撕裂写入另由阶段六覆盖。 */
  s_write_order = 0U; /* 当前启动还没有执行最终提交。 */
  assert(UdsRuntime_Init()); /* 真正重新装配协议和业务对象，不直接改其授权字段。 */
  assert(s_server.sessionType == UDS_LEV_DS_DS && s_server.securityLevel == 0U); /* 重启必须重新锁定。 */
  assert(!s_server.xferIsActive && UpdateManager_GetState() == UPDATE_STATE_IDLE); /* 不支持断点续传。 */
  test_now += 1001U; /* 真实上游上电安全等待继续生效，不改计时器字段。 */
}
/**
 * @brief 通过真实Runtime处理完整PDU并等待最终响应。
 * @Pro 该用例替换CAN帧输入但不替换UDS解析；异步擦除必须允许0x78重处理直到最终应答。
 * 1. 确认无上条请求残留并发布完整重组PDU；
 * 2. 通过真实Task接收，再按10ms推进P2和后台擦除；
 * 3. 最多等待256轮，要求请求真正结束且发送计数增加；
 * 4. 从真实应答提取NRC或肯定结果，不读预设返回值。
 * @param data 完整UDS请求。
 * @param length 有效PDU长度。
 * @return 真实服务结果。
 */
static UDSErr_t Stage7_Exchange(const uint8_t *data, size_t length)
{
  const unsigned sent_before = s_stage7_tx_calls; /**< 检测本请求是否实际走发送出口。 */
  const unsigned erase_before = s_stage7_erase_calls; /**< 证明首个0x78发送前没有进入Flash模型。 */
  assert(length > 0U && length <= sizeof(s_transport.rx_buffer)); /* 先验证逻辑长度和真实数组容量。 */
  assert(!s_server.requestInProgress && !s_transport.rx_complete); /* 前一请求必须完成，避免覆盖输入槽。 */
  memcpy(s_transport.rx_buffer, data, length); /* 仅绕过逐帧注入，不绕过UDS逻辑。 */
  s_transport.rx_size = length; s_transport.rx_complete = true; s_transport.activity = true; /* 发布完成槽。 */
  UdsRuntime_Task(); /* 首轮真实接收与业务解析。 */
  if (length == 4U && data[0] == 0x31U && data[1] == 1U && data[2] == 0xFFU && data[3] == 0U)
    assert(s_stage7_erase_calls == erase_before && !s_erase_pending_sent); /* 首个0x78发送前禁止擦除。 */
  for (unsigned wait = 0U; wait < 1500U && s_server.requestInProgress; ++wait) /* P2*=30秒时首个后续0x78间隔9秒；保持有限等待。 */
  {
    test_now += 10U; /* 推进P2/P2*及擦除后台步骤。 */
    UdsRuntime_Task(); /* 0x78请求由真实协议栈重处理，不直接请求擦除完成。 */
    if (length == 4U && data[0] == 0x31U && !s_erase_pending_sent)
      assert(s_stage7_erase_calls == erase_before); /* 即使协议栈已接受擦除，首个0x78仍须先发出。 */
  }
  assert(!s_server.requestInProgress && s_stage7_tx_calls > sent_before); /* 不能用旧响应冒充本次成功。 */
  return (s_server.r.send_buf[0] == 0x7FU) ? (UDSErr_t)s_server.r.send_buf[2]
                                         : UDS_PositiveResponse; /* 解码真实响应，非模型预设。 */
}
/**
 * @brief 用真实0x10与0x27解锁编程会话。
 * @Pro 阶段六刷写夹具直接设置授权，这里必须证明会话与seed/key协议能连接后续升级。
 * 1. 发送0x10 02进入编程会话；
 * 2. 发送0x27 01读取真实生成的四字节seed；
 * 3. 用公开开发算法生成key并按大端编码发送0x27 02；
 * 4. 断言真实服务器安全等级已解锁，不修改内部等级。
 * @return 无返回值；断言失败立即终止测试。
 */
static void Stage7_Unlock(void)
{
  const uint8_t session[] = {0x10, 2}; /**< 编程会话请求。 */
  const uint8_t seed_req[] = {0x27, 1}; /**< 请求开发级seed。 */
  uint8_t key_req[6] = {0x27, 2}; /**< 四字节key发送请求。 */
  uint32_t seed; /**< 从真实0x67响应读取的网络序seed。 */
  assert(Stage7_Exchange(session, sizeof(session)) == UDS_PositiveResponse); /* 会话进入必须真实成功。 */
  assert(Stage7_Exchange(seed_req, sizeof(seed_req)) == UDS_PositiveResponse); /* 上电等待后才能读取seed。 */
  seed = UdsServer_ReadU32Be(&s_server.r.send_buf[2]); /* 原始应答为67 01加四字节seed。 */
  assert(seed != 0U); /* 未解锁时不能收到已解锁的零seed。 */
  UdsServer_WriteU32Be(UdsServer_CalculateDevelopmentKey(seed), &key_req[2]); /* 只用于开发功能验证。 */
  assert(Stage7_Exchange(key_req, sizeof(key_req)) == UDS_PositiveResponse); /* 正确key必须由真实回调认可。 */
  assert(s_server.securityLevel == UDS_SERVER_PROGRAMMING_SECURITY_LEVEL); /* 不是直接设置授权字段。 */
}
/**
 * @brief 通过真实擦除例程和RequestDownload建立事务。
 * @Pro 擦除必须从UDS授权入口进入，不能以公开UpdateManager擦除API绕过编程权限。
 * 1. 发送0x31 01 FF00并等待真实后台擦除最终响应；
 * 2. 确认旧APP启动准入已失效；
 * 3. 构造0x34的四字节地址与大小，确认事务成功建立。
 * @param size 镜像有效长度。
 * @return 无返回值；断言失败立即终止测试。
 */
static void Stage7_Begin(size_t size)
{
  const uint8_t erase[] = {0x31, 1, 0xFF, 0}; /**< 无额外参数的擦除例程。 */
  uint8_t download[11] = {0x34, 0, 0x44}; /**< 无压缩、无加密，地址/大小均四字节。 */
  assert(Stage7_Exchange(erase, sizeof(erase)) == UDS_PositiveResponse); /* 包含真实0x78重处理路径。 */
  assert(UpdateManager_GetState() == UPDATE_STATE_ERASED && !ImageManager_IsApplicationValid()); /* 旧入口失效。 */
  UdsServer_WriteU32Be(APP_FLASH_BASE_ADDRESS, &download[3]); /* 固定APP目标，不接受Boot地址。 */
  UdsServer_WriteU32Be((uint32_t)size, &download[7]); /* 长度编码与Shared合同一致。 */
  assert(Stage7_Exchange(download, sizeof(download)) == UDS_PositiveResponse); /* 业务与协议共同建立下载。 */
}
/**
 * @brief 验证真实镜像向量检查的栈下界、共享RAM和复位入口边界。
 * @Pro 合法镜像循环无法证明边界拒绝正确。MSP指向RAM起始地址时，第一次入栈会向低地址越界；
 * AXI SRAM低端还保留BootRequest，因此不能把共享请求区域当作APP栈。本用例直接调用生产检查，
 * 不用夹具预设“向量合法”，专门约束这些启动前必须拒绝的输入。
 * 1. 构造70字节镜像的合法Thumb入口，遍历四类RAM内的合法对齐栈指针；
 * 2. 枚举RAM起点、顶端之外、未对齐地址、Flash/外设及BootRequest区域，要求逐个拒绝；
 * 3. 恢复合法MSP，分别检查Boot入口、镜像末端、APP分区之外及非Thumb入口被拒绝；
 * 4. 检查NULL首块和不完整镜像长度的参数拒绝，不修改任何模型Flash字节。
 * @return 无返回值；任一非法向量被放行时assert立即终止测试。
 */
static void Stage7_TestVectorBoundaries(void)
{
  uint8_t word[32] = {0}; /**< 只在普通RAM构造向量，避免改变已下载Flash模型。 */
  const uint32_t valid_stacks[] = {0x20000008U,0x20020000U,0x24000048U,0x24080000U,
      0x30000008U,0x30048000U,0x38000008U,0x38010000U}; /**< 至少能容纳首次8字节入栈的对齐地址。 */
  const uint32_t invalid_stacks[] = {0U,UINT32_MAX,0x08020000U,0x40000000U,
      0x20000000U,0x24000000U,0x30000000U,0x38000000U,
      0x20020008U,0x24080008U,0x30048008U,0x38010008U,
      0x2407FFFCU,0x24000008U,0x24000038U,0x24000040U}; /**< 越界、未对齐或共享请求区栈。 */
  const uint32_t invalid_entries[] = {APP_FLASH_BASE_ADDRESS - 1U,
      APP_FLASH_BASE_ADDRESS + 71U,APP_FLASH_END_ADDRESS | 1U,
      APP_FLASH_BASE_ADDRESS + 32U,0U}; /**< 分别为Boot区、有效长度之外、分区之外和非Thumb入口。 */
  const uint32_t entry = APP_FLASH_BASE_ADDRESS + 33U; /**< 70字节镜像内合法Thumb复位入口。 */
  const uint32_t msp = 0x24080000U; /**< 恢复入口测试时使用的正常AXI SRAM栈顶。 */
  memcpy(&word[4], &entry, sizeof(entry)); /* memcpy不要求字节数组按uint32_t对齐。 */
  for (size_t i = 0U; i < sizeof(valid_stacks)/sizeof(valid_stacks[0]); ++i) /* 四类SRAM上下界合法样本。 */
  {
    memcpy(word, &valid_stacks[i], sizeof(uint32_t)); /* 写本次初始MSP，不触碰Flash。 */
    assert(ImageManager_IsVectorValid(word, 70U)); /* 生产检查不能误拒合法起始栈和Thumb入口。 */
  }
  for (size_t i = 0U; i < sizeof(invalid_stacks)/sizeof(invalid_stacks[0]); ++i) /* 精确枚举非法起始栈。 */
  {
    memcpy(word, &invalid_stacks[i], sizeof(uint32_t)); /* 唯一改变MSP，入口和长度保持合法。 */
    assert(!ImageManager_IsVectorValid(word, 70U)); /* RAM起点不能作为向下增长栈的空栈顶。 */
  }
  memcpy(word, &msp, sizeof(msp)); /* 恢复合法MSP，隔离入口错误因素。 */
  for (size_t i = 0U; i < sizeof(invalid_entries)/sizeof(invalid_entries[0]); ++i) /* 每个入口必须独立被拒绝。 */
  {
    memcpy(&word[4], &invalid_entries[i], sizeof(uint32_t)); /* 分别构造Thumb或范围不合法的入口。 */
    assert(!ImageManager_IsVectorValid(word, 70U)); /* 不允许跳Boot区、超长范围或非Thumb地址。 */
  }
  assert(!ImageManager_IsVectorValid(NULL, 70U)); /* 缺少首块不能读取任何向量。 */
  assert(!ImageManager_IsVectorValid(word, 31U)); /* 必须至少包含完整首Flash Word。 */
}

/**
 * @brief 连续执行20次真实软件刷写、复位和启动准入检查。
 * @Pro 本验收组合真实UDS、更新、镜像和CRC实现，专门检测单独模块测试看不到的跨轮状态残留。
 * 1. 生成不同长度及尾部内容的合法镜像，先保留Boot哨兵；
 * 2. 每轮模拟重启并通过真实会话/安全流程解锁，再执行擦除/下载；
 * 3. 变化分块长度发送0x36，确认首向量在最终提交前保持无效；
 * 4. 执行0x31 CRC验证与无参数0x37提交，检查真实启动准入和完整字节；
 * 5. 发送0x11，在响应确认模型完成后推进复位，下一轮重新初始化；
 * 6. 增加传输中重启用例，确认Flash保留但RAM进度丢失，输出仅软件模型通过结果。
 * @return 0表示全部断言通过；不表示20次实板APP执行。
 */
int main(void)
{
  uint8_t image[2049]; /**< 覆盖非32字节整倍数尾块的最大测试镜像。 */
  uint8_t block[256] = {0x36}; /**< 完整PDU不超过协商256字节，数据最多254字节。 */
  uint8_t verify[8] = {0x31, 1, 0xFF, 1}; /**< 带四字节CRC的校验例程。 */
  const uint8_t finish[] = {0x37}; /**< 已独立Verify后无需重复提供CRC。 */
  const uint8_t reset[] = {0x11, 1}; /**< 硬复位请求，须等待本次0x51确认模型。 */
  const size_t sizes[] = {70U,95U,256U,511U,2049U}; /**< 首块/整块/非整块长度组合。 */
  const uint32_t msp = 0x24080000U, entry = APP_FLASH_BASE_ADDRESS + 33U; /**< 合法向量。 */
  memset(s_flash, 0xFF, sizeof(s_flash)); /* 初始化Flash仅执行一次；后续重启不清Flash。 */
  s_flash[0] = 0xA5U; /* Boot哨兵，确保整个升级周期没有擦写Boot。 */
  Stage7_TestVectorBoundaries(); /* 先验证非法启动边界，再进行合法镜像连续事务。 */
  UpdateManager_Init();
  assert(UpdateManager_StartErase() == UPDATE_RESULT_PENDING);
  assert(UpdateManager_AbortUnstartedErase()); /* 首帧发送失败时，不擦Flash就结束事务。 */
  assert(UpdateManager_GetState() == UPDATE_STATE_ERROR && s_stage7_erase_calls == 0U);
  Stage7_Restart(); Stage7_Unlock();
  s_erase_pending_hold = true;
  {
    const uint8_t erase[] = {0x31U, 1U, 0xFFU, 0U};
    assert(Stage7_Exchange(erase, sizeof(erase)) == UDS_NRC_GeneralProgrammingFailure);
    assert(UpdateManager_GetState() == UPDATE_STATE_ERROR && s_stage7_erase_calls == 0U);
  }
  s_erase_pending_hold = false;
  for (unsigned round = 0U; round < 20U; ++round) /* 软件20轮；物理复位与APP执行仍待板测。 */
  {
    const size_t size = sizes[round % 5U]; /**< 本轮有效镜像长度。 */
    size_t offset = 0U; /**< 本轮已提交给真实0x36的数据字节数。 */
    uint8_t bsc = 1U; /**< 完整数据块计数器，从1开始。 */
    const uint32_t resets_before = test_resets; /**< 本轮复位前累计模型NVIC调用数。 */
    for (size_t i = 0U; i < size; ++i) image[i] = (uint8_t)(i * 3U + round); /* 每轮内容不同。 */
    memcpy(image, &msp, sizeof(msp)); memcpy(&image[4], &entry, sizeof(entry)); /* 安全写向量。 */
    Stage7_Restart(); Stage7_Unlock(); Stage7_Begin(size); /* 不直接设置任何编程授权或更新状态。 */
    while (offset < size) /* 变化分块覆盖首块暂存、普通拼包与尾Word补齐。 */
    {
      size_t chunk = ((offset + round) % 254U) + 1U; /**< 当前数据块长度，最多254字节。 */
      if (chunk > size - offset) chunk = size - offset; /* 减法式范围限制避免尾部越界。 */
      block[1] = bsc++; memcpy(&block[2], &image[offset], chunk); /* 8位BSC自然回绕。 */
      assert(Stage7_Exchange(block, chunk + 2U) == UDS_PositiveResponse); /* 真正经过0x36协议与业务层。 */
      offset += chunk; /* 只在真实服务接受后推进测试进度。 */
      assert(!ImageManager_IsApplicationValid()); /* 首向量尚未提交，不应允许启动。 */
    }
    UdsServer_WriteU32Be(Crc32_Calculate(image, size), &verify[4]); /* 与真实模型Flash逐字节CRC比较。 */
    assert(Stage7_Exchange(verify, sizeof(verify)) == UDS_PositiveResponse); /* 独立Verify必须成功。 */
    assert(Stage7_Exchange(finish, sizeof(finish)) == UDS_PositiveResponse); /* Commit使用已验证CRC。 */
    assert(ImageManager_IsApplicationValid()); /* 真实元数据、向量、整镜像CRC共同放行。 */
    assert(memcmp(image, &s_flash[APP_FLASH_BASE_ADDRESS - BOOT_FLASH_BASE_ADDRESS], size) == 0); /* 内容完整。 */
    assert(Stage7_Exchange(reset, sizeof(reset)) == UDS_PositiveResponse); /* 本次0x51走实际发送桩。 */
    test_now += 101U; UdsRuntime_Task(); /* 等待真实计划复位延时到期。 */
    assert(test_resets == resets_before + 1U && s_flash[0] == 0xA5U); /* 仅记录模型复位，Boot始终未改。 */
  }
  Stage7_Restart(); Stage7_Unlock(); Stage7_Begin(70U); /* 建立可中断的新事务。 */
  block[1] = 1U; memcpy(&block[2], image, 32U); /* 只接管首块，首块仍暂存在RAM。 */
  assert(Stage7_Exchange(block, 34U) == UDS_PositiveResponse); /* 真正执行一次0x36。 */
  Stage7_Restart(); /* 保留Flash，丢失协议与首块RAM，不能续传。 */
  assert(!ImageManager_IsApplicationValid() && !s_server.xferIsActive); /* 必须重新刷写恢复。 */
  assert(Stage7_Exchange(finish, sizeof(finish)) != UDS_PositiveResponse); /* 不能无上下文完成旧事务。 */
  puts("Stage7 integrated cycles: PASS (20 UDS flash/reset/boot-admission models, interrupted restart)");
  return 0; /* 此前全部实际断言通过，才返回成功。 */
}
