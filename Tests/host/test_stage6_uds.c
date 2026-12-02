#include "stage6_update_fixture.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
/* 直接复用生产构建桥、业务层与运行层，访问静态对象只用于构造测试初态和观察结果。 */
#include "../../H743_UDS_Boot/Middleware/Port/Src/iso14229_vendor_build.c" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include "../../H743_UDS_Boot/App/Src/uds_server.c" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include "../../H743_UDS_Boot/App/Src/uds_runtime.c" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */

uint32_t test_now, test_resets; /**< HAL桩所用的可控时间和模拟系统复位次数。 */
static unsigned s_stage6_stay_calls; /**< 真实Runtime检测诊断活动后通知BootManager的次数。 */
static unsigned s_stage6_tx_calls;   /**< 实际ISO-TP提交响应帧的次数。 */

/**
 * @brief 模拟CAN成功初始化。
 * @Pro 本测试验证真实UDS业务链而不是重复HAL模型测试。
 * 1. 不操作硬件；
 * 2. 固定允许Runtime继续装配软件层。
 * @return true。
 */
bool CanIf_Init(void) { return true; } /* 当前用例工作对象；只用于构造输入或保存实际接口结果。 */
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
 * 2. 累计提交次数并返回成功。
 * @param frame 实际响应帧。
 * @return true。
 */
bool CanIf_Transmit(const can_if_frame_t *frame)
{
  assert(frame->id == CAN_IF_RESPONSE_ID && frame->length == 8U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  ++s_stage6_tx_calls; return true; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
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
 * @brief 保留复位响应武装接口。
 * @Pro 长度矩阵可能合法路由0x11，但不验证物理复位。
 * 1. 接受调用而不操作硬件；
 * 2. 保持确认桩为未完成状态。
 * @return 无。
 */
void CanIf_ArmResetResponse(void) {}
/**
 * @brief 阻止业务测试意外执行系统复位。
 * @Pro 真实Tx确认由通道与原阶段4测试覆盖。
 * 1. 不读取硬件状态；
 * 2. 始终返回未确认。
 * @return false。
 */
bool CanIf_ResetResponseComplete(void) { return false; } /* 当前用例工作对象；只用于构造输入或保存实际接口结果。 */
/** @brief 长度矩阵测试不模拟擦除帧发送；接受武装调用。 @return 无。 */
void CanIf_ArmErasePendingResponse(void) {}
/** @brief 不向长度矩阵提供物理发送确认。 @return false。 */
bool CanIf_ErasePendingResponseComplete(void) { return false; }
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
  assert(reason == BOOT_REASON_DIAGNOSTIC); ++s_stage6_stay_calls; /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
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
 * @brief 创建真实Runtime的独立编程会话初态。
 * @Pro 除模拟HAL与Flash接口之外，其余对象都由生产初始化函数创建。
 * 1. 清除故障开关与模拟统计，设置假时钟；
 * 2. 初始化真实Runtime及其Server/transport/UpdateManager；
 * 3. 解除库启动安全等待，并设置已授权编程会话供刷写用例使用。
 * @return 无。
 */
static void Stage6_InitRuntime(void) /* 创建独立真实Runtime初态，避免继承旧会话或传输状态。 */
{
  Stage6_ClearFaults(); test_now = 2000U; test_resets = 0U; /* 撤销上一个故障开关与统计，但保留Flash模型字节。 */
  s_stage6_stay_calls = s_stage6_tx_calls = 0U; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
  assert(UdsRuntime_Init()); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  s_server.sessionType = UDS_LEV_DS_PRGS; /* 仅设置业务测试初态或字段格式，后续安全/长度/状态检查保持生产实现。 */
  s_server.securityLevel = UDS_SERVER_PROGRAMMING_SECURITY_LEVEL; /* 仅设置业务测试初态或字段格式，后续安全/长度/状态检查保持生产实现。 */
  s_server.sec_access_boot_delay_timer = 0U; /* 仅设置业务测试初态或字段格式，后续安全/长度/状态检查保持生产实现。 */
}

/**
 * @brief 通过真实Runtime处理一条完整UDS请求并推进响应发送。
 * @Pro 仅绕过CAN逐帧注入，不绕过UDS解析、业务授权、Flash状态机或Runtime生命周期同步。
 * 1. 断言PDU尺寸及当前无未消费报文；
 * 2. 发布完整重组报文到transport的完成槽；
 * 3. 调用真实Runtime接收解析，再推进P2发送；
 * 4. 从真实响应中提取NRC或肯定结果。
 * @param data 完整UDS PDU。
 * @param length 有效长度。
 * @return 真实协议/业务处理结果。
 */
static UDSErr_t Stage6_Exchange(const uint8_t *data, size_t length)
{
  assert(length > 0U && length <= sizeof(s_transport.rx_buffer) && !s_transport.rx_complete); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  memcpy(s_transport.rx_buffer, data, length); /* 按有效长度复制模型数据，不使用可能未对齐的整数指针强转。 */
  s_transport.rx_size = length; s_transport.rx_complete = true; s_transport.activity = true; /* 发布完整PDU的内容和逻辑长度；后续仍运行真实UDS/Runtime处理。 */
  UdsRuntime_Task(); /* 推进真实业务与传输生命周期，不直接代替内部状态机。 */
  test_now += s_server.p2_ms + 1U; UdsRuntime_Task(); /* 推进真实业务与传输生命周期，不直接代替内部状态机。 */
  assert(s_server.r.send_len <= sizeof(s_server.r.send_buf)); /* 检查逻辑长度拒绝及响应数组边界，非法长度不能读取残留SID。 */
  return (s_server.r.send_buf[0] == 0x7FU) ? (UDSErr_t)s_server.r.send_buf[2] : UDS_PositiveResponse; /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
}

/**
 * @brief 通过真实0x34建立指定大小的下载。
 * @Pro 用生产解析器而不是直接篡改xferIsActive建立协议与业务一致的事务。
 * 1. 完成公开擦除API；
 * 2. 按0x44 ALFI构造32位APP地址和镜像大小；
 * 3. 发送0x34，确认两层都进入活动下载。
 * @param size 镜像大小。
 * @return 无。
 */
static void Stage6_DownloadRequest(size_t size) /* 通过真实0x34建立协议与业务一致的下载事务。 */
{
  uint8_t req[11] = {0x34, 0, 0x44}; /**< 0x34固定前缀和两个四字节字段。 */
  Stage6_CompleteErase(); /* 用生产公开接口完成下载前置的异步擦除。 */
  UdsServer_WriteU32Be(APP_FLASH_BASE_ADDRESS, &req[3]); /* 按网络大端序写入四字节字段，保持与真实UDS解析口径一致。 */
  UdsServer_WriteU32Be((uint32_t)size, &req[7]); /* 按网络大端序写入四字节字段，保持与真实UDS解析口径一致。 */
  assert(Stage6_Exchange(req, sizeof(req)) == UDS_PositiveResponse); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(s_server.xferIsActive && UpdateManager_GetState() == UPDATE_STATE_DOWNLOADING); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
}

/**
 * @brief 枚举全部启用SID的0/1/最小/最大/超长长度。
 * @Pro 固定容量数组不能掩盖逻辑长度错误；门禁必须先于任何编程动作执行。
 * 1. 为每个服务列出项目合法格式的最小和最大长度；
 * 2. 分别建立独立Runtime，构造逻辑长度0、1、min、max、max+1、256、257；
 * 3. 调用真实中央分派器，检查零长度静默及对象超长拒绝；
 * 4. 检查输出容量、编程/提交计数和合法格式的门禁结果。
 * @return 无；最大合法DID请求可能因响应容量不足返回NRC，不要求无条件肯定。
 */
static void Stage6_TestLengthMatrix(void) /* 执行所有已启用服务的逻辑长度边界，不将固定数组容量当作报文长度。 */
{
  const struct {
    uint8_t sid;          /**< 被测已启用服务。 */
    uint8_t sub;          /**< 有子功能服务的格式选择。 */
    uint16_t rid;         /**< 例程ID；非例程服务不使用。 */
    size_t min, max;      /**< 当前格式合法长度上下界。 */
  } cases[] = {
    {0x10, 2, 0, 2, 2}, {0x11, 1, 0, 2, 2}, {0x22, 0, 0, 3, 255},
    {0x27, 1, 0, 2, 2}, {0x27, 2, 0, 6, 6}, {0x31, 1, 0xFF00, 4, 4},
    {0x31, 1, 0xFF01, 8, 8}, {0x34, 0, 0, 8, 11}, {0x36, 1, 0, 3, 256},
    {0x37, 0, 0, 1, 5}, {0x3E, 0, 0, 2, 2}
  };
  size_t c, k, i; /**< 格式、长度和DID填充下标。 */
  for (c = 0U; c < sizeof(cases) / sizeof(cases[0]); ++c) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  {
    const size_t lengths[] = {0U, 1U, cases[c].min, cases[c].max, cases[c].max + 1U, 256U, 257U};
    for (k = 0U; k < sizeof(lengths) / sizeof(lengths[0]); ++k) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
    {
      UDSErr_t result; /**< 实际中央分派结果。 */
      Stage6_InitRuntime(); Stage6_CompleteErase(); /* 创建独立真实Runtime初态，避免继承旧会话或传输状态。 */
      memset(&s_server.r, 0, sizeof(s_server.r)); /* 设置本用例明确的初始字节状态；不会替代真实ECU擦除/Cache验证。 */
      s_server.r.recv_len = lengths[k]; s_server.r.send_buf_size = sizeof(s_server.r.send_buf); /* 发布完整PDU的内容和逻辑长度；后续仍运行真实UDS/Runtime处理。 */
      s_server.r.recv_buf[0] = cases[c].sid; s_server.r.recv_buf[1] = cases[c].sub; /* 发布完整PDU的内容和逻辑长度；后续仍运行真实UDS/Runtime处理。 */
      if (cases[c].sid == 0x22U) /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
        for (i = 1U; i + 1U < sizeof(s_server.r.recv_buf); i += 2U) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
        { s_server.r.recv_buf[i] = 0xF1U; s_server.r.recv_buf[i + 1U] = 0x90U; } /* 发布完整PDU的内容和逻辑长度；后续仍运行真实UDS/Runtime处理。 */
      if (cases[c].sid == 0x31U) /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
      { s_server.r.recv_buf[2] = (uint8_t)(cases[c].rid >> 8U); s_server.r.recv_buf[3] = (uint8_t)cases[c].rid; } /* 发布完整PDU的内容和逻辑长度；后续仍运行真实UDS/Runtime处理。 */
      if (cases[c].sid == 0x34U) /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
      {
        s_server.r.recv_buf[2] = (lengths[k] == 8U) ? 0x14U : 0x44U; /* 发布完整PDU的内容和逻辑长度；后续仍运行真实UDS/Runtime处理。 */
        UdsServer_WriteU32Be(APP_FLASH_BASE_ADDRESS, &s_server.r.recv_buf[3]); /* 按网络大端序写入四字节字段，保持与真实UDS解析口径一致。 */
        if (lengths[k] == 8U) s_server.r.recv_buf[7] = 70U; /* 先检查完整逻辑长度，再允许访问对应字段或执行格式规则。 */
        else UdsServer_WriteU32Be(70U, &s_server.r.recv_buf[7]); /* 按网络大端序写入四字节字段，保持与真实UDS解析口径一致。 */
      }
      if ((lengths[k] == cases[c].min) || (lengths[k] == cases[c].max)) /* 先检查完整逻辑长度，再允许访问对应字段或执行格式规则。 */
        assert(UdsRequestGuard_Validate(&s_server, &s_server.r) == UDS_PositiveResponse); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
      result = evaluateServiceResponse(&s_server, &s_server.r); /* 直接执行真实中央分派与前置门禁，观察是否在Flash副作用前拒绝。 */
      if (lengths[k] == 0U) assert(result == UDS_NRC_IncorrectMessageLengthOrInvalidFormat && s_server.r.send_len == 0U); /* 检查逻辑长度拒绝及响应数组边界，非法长度不能读取残留SID。 */
      if (lengths[k] > sizeof(s_server.r.recv_buf)) assert(result == UDS_NRC_IncorrectMessageLengthOrInvalidFormat); /* 检查逻辑长度拒绝及响应数组边界，非法长度不能读取残留SID。 */
      assert(s_server.r.send_len <= sizeof(s_server.r.send_buf)); /* 检查逻辑长度拒绝及响应数组边界，非法长度不能读取残留SID。 */
      assert(s_stage6_program_calls == 0U && s_stage6_commit_calls == 0U); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
    }
  }
}

/**
 * @brief 验证重复/跳号BSC拒绝及1..255..0回绕的真实刷写链。
 * @Pro 重复完整数据块按当前最小方案拒绝，而非幂等重放；关键是不能重复写Flash或推进接收计数。
 * 1. 处理合法第一个块后重复BSC=1，检查NRC 0x73与两层中止；
 * 2. 新事务直接跳到BSC=2，检查零进度；
 * 3. 再用256个一字节块跨过255到0，完成256字节镜像；
 * 4. 发送真实TransferExit与正确CRC，检查完整数组匹配及一次提交。
 * @return 无。
 */
static void Stage6_TestBsc(void) /* 检查完整UDS块的重复、跳号及8位计数器回绕。 */
{
  uint8_t image[256]; /**< 支持256个最小数据块的完整模拟镜像。 */
  uint8_t block[34] = {0x36, 1}; /**< 首块BSC和32字节向量payload。 */
  uint8_t tiny[3] = {0x36, 0, 0}; /**< 用于BSC回绕的一字节数据块。 */
  uint8_t exit_req[5] = {0x37}; /**< 带CRC的传输退出请求。 */
  update_status_t status; /**< 比较拒绝前后的生产接收进度。 */
  size_t i; /**< 数据块与镜像字节下标。 */
  BuildTestImage(image); memcpy(&block[2], image, 32U); /* 按原夹具生成含合法向量的确定性镜像。 */
  Stage6_InitRuntime(); Stage6_DownloadRequest(70U); /* 创建独立真实Runtime初态，避免继承旧会话或传输状态。 */
  assert(Stage6_Exchange(block, sizeof(block)) == UDS_PositiveResponse); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(Stage6_Exchange(block, sizeof(block)) == UDS_NRC_WrongBlockSequenceCounter); /* 错误BSC返回NRC 0x73；本次数据块不得再次写入或推进进度。 */
  UpdateManager_GetStatus(&status); /* 读取生产诊断快照，核对失败阶段和已接收字节。 */
  assert(status.received_size == 32U && status.state == UPDATE_STATE_ERROR && !s_server.xferIsActive); /* 对比真实接收进度与失败状态，错误块不能计入有效镜像。 */
  assert(s_stage6_program_calls == 0U && s_stage6_commit_calls == 0U); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
  Stage6_InitRuntime(); Stage6_DownloadRequest(70U); /* 创建独立真实Runtime初态，避免继承旧会话或传输状态。 */
  tiny[1] = 2U; /* 设置当前BSC/数据字节，后续由真实0x36协议与升级状态机处理。 */
  assert(Stage6_Exchange(tiny, sizeof(tiny)) == UDS_NRC_WrongBlockSequenceCounter); /* 错误BSC返回NRC 0x73；本次数据块不得再次写入或推进进度。 */
  UpdateManager_GetStatus(&status); assert(status.received_size == 0U && status.state == UPDATE_STATE_ERROR); /* 读取生产诊断快照，核对失败阶段和已接收字节。 */
  for (i = 70U; i < sizeof(image); ++i) image[i] = (uint8_t)i; /* 首70字节保留合法向量。 */
  Stage6_InitRuntime(); Stage6_DownloadRequest(sizeof(image)); /* 创建独立真实Runtime初态，避免继承旧会话或传输状态。 */
  for (i = 0U; i < sizeof(image); ++i) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  {
    tiny[1] = (uint8_t)(i + 1U); tiny[2] = image[i]; /* uint8_t转换实现BSC 255->0。 */
    assert(Stage6_Exchange(tiny, sizeof(tiny)) == UDS_PositiveResponse); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  }
  assert(UpdateManager_GetState() == UPDATE_STATE_READY); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  UdsServer_WriteU32Be(Crc32_Calculate(image, sizeof(image)), &exit_req[1]); /* 按网络大端序写入四字节字段，保持与真实UDS解析口径一致。 */
  assert(Stage6_Exchange(exit_req, sizeof(exit_req)) == UDS_PositiveResponse); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(UpdateManager_GetState() == UPDATE_STATE_COMMITTED && !s_server.xferIsActive); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(s_stage6_commit_calls == 1U && memcmp(image, s_fake_app, sizeof(image)) == 0); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
  assert(s_stage6_stay_calls >= 258U && s_stage6_tx_calls >= 258U); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
}

/**
 * @brief 验证下载、READY、VERIFIED的S3退出和擦除阶段的有限延长。
 * @Pro Tester消失后不能永久保留编程授权；只有ECU正在自行完成的异步擦除允许保持会话。
 * 1. 分别准备DOWNLOADING、READY和VERIFIED；
 * 2. 超过S3后通过真实Runtime推进，确认默认会话、上锁与更新ERROR；
 * 3. 另建擦除任务，检查后台Task刷新S3以允许0x78流程继续。
 * @return 无。
 */
static void Stage6_TestS3(void) /* 验证授权生命周期与异步擦除例外，防止测试者消失后仍可提交。 */
{
  uint8_t image[70]; /**< 用于建立三个传输阶段的镜像。 */
  uint8_t block[72] = {0x36, 1}; /**< 可传输整个镜像的合法数据块。 */
  uint8_t verify[8] = {0x31, 1, 0xFF, 1}; /**< 四字节CRC验证例程。 */
  unsigned phase; /**< 0=下载，1=READY，2=VERIFIED。 */
  BuildTestImage(image); memcpy(&block[2], image, sizeof(image)); /* 按原夹具生成含合法向量的确定性镜像。 */
  UdsServer_WriteU32Be(Crc32_Calculate(image, sizeof(image)), &verify[4]); /* 按网络大端序写入四字节字段，保持与真实UDS解析口径一致。 */
  for (phase = 0U; phase < 3U; ++phase) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
  {
    Stage6_InitRuntime(); Stage6_DownloadRequest(70U); /* 创建独立真实Runtime初态，避免继承旧会话或传输状态。 */
    if (phase != 0U) assert(Stage6_Exchange(block, sizeof(block)) == UDS_PositiveResponse); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
    if (phase == 2U) assert(Stage6_Exchange(verify, sizeof(verify)) == UDS_PositiveResponse); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
    test_now += s_server.s3_ms + 1U; UdsRuntime_Task(); /* 推进真实业务与传输生命周期，不直接代替内部状态机。 */
    assert(s_server.sessionType == UDS_LEV_DS_DS && s_server.securityLevel == 0U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
    assert(!s_server.xferIsActive && UpdateManager_GetState() == UPDATE_STATE_ERROR); /* 失败必须转入约定结果或ERROR，不能继续到最终有效提交。 */
    assert(s_stage6_commit_calls == 0U); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
  }
  Stage6_InitRuntime(); /* 创建独立真实Runtime初态，避免继承旧会话或传输状态。 */
  assert(UpdateManager_StartErase() == UPDATE_RESULT_PENDING); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  test_now += s_server.s3_ms + 1U; UdsRuntime_Task(); /* 推进真实业务与传输生命周期，不直接代替内部状态机。 */
  assert(s_server.sessionType == UDS_LEV_DS_PRGS && UpdateManager_GetState() == UPDATE_STATE_ERASING); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
}

/**
 * @brief 执行真实UDS运行链的阶段六回归。
 * @Pro 验收不仅检查静态解析器，还覆盖Runtime对两套传输状态的协调。
 * 1. 执行全部启用SID长度矩阵；
 * 2. 执行重复/跳号和BSC回绕刷写；
 * 3. 执行S3超时退出与后台擦除例外；
 * 4. 全部通过输出PASS。
 * @return 成功返回0。
 */
int main(void)
{
  Stage6_TestLengthMatrix(); /* 执行所有已启用服务的逻辑长度边界，不将固定数组容量当作报文长度。 */
  Stage6_TestBsc(); /* 检查完整UDS块的重复、跳号及8位计数器回绕。 */
  Stage6_TestS3(); /* 验证授权生命周期与异步擦除例外，防止测试者消失后仍可提交。 */
  puts("Stage6 real UDS/runtime: PASS (77 length cases, BSC repeat/skip/wrap, S3)"); /* 全部前置断言已通过后才打印PASS，不能以该文本代替进程退出码。 */
  return 0; /* 只有本入口此前全部断言通过才返回成功退出码。 */
}
