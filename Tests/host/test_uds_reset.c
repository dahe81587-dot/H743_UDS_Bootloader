#include <assert.h>
#include <stdio.h>
#include "../../H743_UDS_Boot/App/Src/uds_server.c"
uint32_t test_now, test_resets;
static bool busy, complete;
static unsigned armed, abort_count;
static uint8_t copied_bytes[32];
static uint16_t copied_length;
/* MinGW链接器保留公开事件路由的引用，故提供未测服务桩；任何误调用立即失败。 */
/**
 * @brief 记录会话退出触发的下载中止次数。
 * @Pro 阶段5需要证明切换会话会重新上锁但不会清除安全失败延时，因此把原先“不可调用”的桩改为计数
 * 桩；它仍不执行Flash动作，只让测试确认UdsServer_OnSessionControl确实通知了更新管理器。
 * 1. 接收会话退出产生的 Abort 调用；
 * 2. 递增中止次数，供安全重锁用例断言。
 * @return 无返回值。
 */
void UpdateManager_Abort(void) { ++abort_count; }
/** @brief 未测初始化接口。 @Pro 禁止单元测试意外依赖Flash初始化。 @return 无。 */
/** @Pro执行顺序：
 * 1. 捕获意外的初始化调用；
 * 2. 立即触发断言失败，阻止测试假通过。
 */
void UpdateManager_Init(void) { assert(0); }
/** @brief 未测后台接口。 @Pro 禁止本复位用例推进Flash擦除。 @return 无。 */
/** @Pro执行顺序：
 * 1. 捕获意外的后台任务调用；
 * 2. 立即触发断言失败。
 */
void UpdateManager_Task(void) { assert(0); }
/** @brief 未测擦除接口。 @Pro 任何误路由必须失败而非假装擦除成功。 @return 不会正常返回。 */
/** @Pro执行顺序：
 * 1. 捕获意外擦除调用并触发断言；
 * 2. 保留错误返回值以满足编译器控制流检查。
 */
update_result_t UpdateManager_StartErase(void) { assert(0); return UPDATE_RESULT_INVALID_STATE; }
/** @brief 未测状态接口。 @Pro 该用例仅模拟IsBusy，其他查询应暴露错误调用。 @return ERROR。 */
/** @Pro执行顺序：
 * 1. 捕获意外状态查询并触发断言；
 * 2. 保留 ERROR 返回值以满足函数签名。
 */
update_state_t UpdateManager_GetState(void) { assert(0); return UPDATE_STATE_ERROR; }
/**
 * @brief 为F1A0诊断编码提供一个包含失败原因的确定快照。
 * @Pro 阶段5把既有F1A0作为“上次升级失败”证据源，本桩填入固定状态、结果和HAL错误，使测试能验证
 * 协议层字节布局而不访问真实Flash状态机。
 * 1. 断言输出地址有效并清零结构；
 * 2. 填写当前 ERROR、Flash 错误和固定 HAL 错误；
 * 3. 填写最近失败阶段、结果、计数和所属升级序号；
 * 4. 返回给 DID 编码逻辑使用。
 * @param s 输出结构，必须非NULL。
 * @return 无返回值。
 */
void UpdateManager_GetStatus(update_status_t *s)
{
  assert(s != NULL);
  memset(s, 0, sizeof(*s));
  s->state = UPDATE_STATE_ERROR;
  s->last_result = UPDATE_RESULT_FLASH_ERROR;
  s->flash_hal_error = 0x11223344UL;
  s->last_failure_state = UPDATE_STATE_DOWNLOADING;
  s->last_failure_result = UPDATE_RESULT_FLASH_ERROR;
  s->last_failure_flash_hal_error = 0x55667788UL;
  s->failure_counter = 3U;
  s->last_failure_update_counter = 7U;
}
/** @brief 未测CRC接口。 @Pro 测试不访问Flash，误调用必须失败。 @param crc 期望值。 @return 错误。 */
/** @Pro执行顺序：
 * 1. 显式忽略 CRC 参数并捕获误调用；
 * 2. 触发断言后保留 INVALID_STATE 返回值。
 */
update_result_t UpdateManager_Verify(uint32_t crc) { (void)crc; assert(0); return UPDATE_RESULT_INVALID_STATE; }
/** @brief 未测下载接口。 @Pro 防止0x34被意外调用而通过测试。 @param a 地址。 @param n 长度。 @return 错误。 */
/** @Pro执行顺序：
 * 1. 显式忽略地址与长度并捕获误调用；
 * 2. 触发断言后保留 INVALID_STATE 返回值。
 */
update_result_t UpdateManager_BeginDownload(uint32_t a, size_t n) { (void)a; (void)n; assert(0); return UPDATE_RESULT_INVALID_STATE; }
/** @brief 未测写入接口。 @Pro 复位用例不能真的刷写。 @param d 数据。 @param n 长度。 @return 错误。 */
/** @Pro执行顺序：
 * 1. 显式忽略数据与长度并捕获误调用；
 * 2. 触发断言后保留 INVALID_STATE 返回值。
 */
update_result_t UpdateManager_Write(const uint8_t *d, size_t n) { (void)d; (void)n; assert(0); return UPDATE_RESULT_INVALID_STATE; }
/** @brief 未测提交接口。 @Pro 提交路径有独立测试，此处误调用失败。 @param c CRC。 @param p 是否提供。 @param v 版本。 @return 错误。 */
/** @Pro执行顺序：
 * 1. 显式忽略 CRC、存在标志和版本参数；
 * 2. 捕获误调用并保留 INVALID_STATE 返回值。
 */
update_result_t UpdateManager_Finish(uint32_t c, bool p, uint32_t v) { (void)c; (void)p; (void)v; assert(0); return UPDATE_RESULT_INVALID_STATE; }
/** @brief 未测元数据读取。 @Pro 主机不能读取MCU固定地址，误调用失败。 @param m 输出。 @return 错误。 */
/** @Pro执行顺序：
 * 1. 显式忽略输出地址并捕获固定 Flash 读取误调用；
 * 2. 触发断言后保留参数错误返回值。
 */
image_manager_result_t ImageManager_ReadMetadata(image_metadata_t *m) { (void)m; assert(0); return IMAGE_MANAGER_INVALID_ARGUMENT; }
/** @brief 未测元数据校验。 @Pro 复位路径无需该依赖，误调用失败。 @param m 输入。 @return 错误。 */
/** @Pro执行顺序：
 * 1. 显式忽略元数据并捕获误调用；
 * 2. 触发断言后保留参数错误返回值。
 */
image_manager_result_t ImageManager_ValidateMetadata(const image_metadata_t *m) { (void)m; assert(0); return IMAGE_MANAGER_INVALID_ARGUMENT; }
/**
 * @brief 模拟当前APP镜像有效。
 * @Pro F1A1必须把ImageManager判定转换为单字节诊断状态；固定返回true可验证编码而不读取主机不存在的
 * MCU Flash地址。
 * 1. 不访问主机不存在的 APP Flash；
 * 2. 固定返回 true 供 F1A1 编码测试。
 * @return true，代表测试设定的有效镜像。
 */
bool ImageManager_IsApplicationValid(void) { return true; }
/**
 * @brief 返回测试指定的Boot状态。
 * @Pro 该桩让F1A1验证状态枚举的编码位置，同时隔离真实BootManager启动和跳转逻辑。
 * 1. 不运行真实 Boot 启动决策；
 * 2. 固定返回 STAY_REQUESTED 状态。
 * @return BOOT_STATE_STAY_REQUESTED。
 */
boot_state_t BootManager_GetState(void) { return BOOT_STATE_STAY_REQUESTED; }
/**
 * @brief 返回测试指定的留守原因。
 * @Pro 固定非对称字节值可检查F1A1是否按大端顺序输出32位原因，而不是只检查全零等弱样例。
 * 1. 不读取真实 BootRequest；
 * 2. 返回固定非对称原因值 0x12345678。
 * @return 0x12345678。
 */
uint32_t BootManager_GetRequestReason(void) { return 0x12345678UL; }
/**
 * @brief 返回测试指定的RCC复位快照。
 * @Pro F1A1通过BootManager只读API获取原始复位位图，本桩用于验证该值被完整写入正确偏移。
 * 1. 不访问主机不存在的 RCC；
 * 2. 返回固定复位位图 0x89ABCDEF。
 * @return 0x89ABCDEF。
 */
uint32_t BootManager_GetResetStatus(void) { return 0x89ABCDEFUL; }
/**
 * @brief 提供固定的外部看门狗状态快照。
 * @Pro F1A3测试只关注UDS编码合同，不应依赖GPIO模块；本桩填写标志和五个不同计数值，使每个字段的
 * 偏移与大端顺序都能被断言检查。
 * 1. 断言输出地址有效并清零结构；
 * 2. 置位初始化、服务和长操作三项标志；
 * 3. 填写五组不同的非对称计数值；
 * 4. 返回给 F1A3 编码路径检查。
 * @param status 输出结构，必须非NULL。
 * @return 无返回值。
 */
void Watchdog_GetStatus(watchdog_status_t *status)
{
  assert(status != NULL);
  memset(status, 0, sizeof(*status));
  status->initialized = true;
  status->service_enabled = true;
  status->long_operation_active = true;
  status->feed_count = 0x01020304UL;
  status->inhibited_feed_count = 0x11121314UL;
  status->last_feed_ms = 0x21222324UL;
  status->max_feed_gap_ms = 0x31323334UL;
  status->late_feed_count = 0x41424344UL;
}
/** @brief 模拟下载忙状态。
 * @Pro 从测试控制忙状态以证明Flash活动期间0x11不会被接受。
 * 1. 读取测试用例控制的 busy 标志；
 * 2. 原样返回给复位服务。
 * @return 测试指定的忙标志。
 */
bool UpdateManager_IsBusy(void) { return busy; }
/** @brief 模拟为本次响应重新建立确认。
 * @Pro 清除上次完成状态，验证每次合法复位请求都重新追踪而不沿用旧确认。
 * 1. 累计本次武装调用；
 * 2. 清除旧 complete 标志。
 * @return 无返回值。
 */
void CanIf_ArmResetResponse(void) { ++armed; complete = false; }
/** @brief 模拟本次硬件Tx确认。
 * @Pro 独立控制成功与未完成，让测试区分延迟到期和真正发送成功。
 * 1. 读取测试控制的 complete 标志；
 * 2. 原样返回给复位计划处理器。
 * @return 本次测试指定的发送成功状态。
 */
bool CanIf_ResetResponseComplete(void) { return complete; }
/** @brief 复位测试不执行擦除事务；接受擦除确认武装调用。 @return 无。 */
void CanIf_ArmErasePendingResponse(void) {}
/** @brief 复位测试不模拟擦除等待响应发送。 @return false。 */
bool CanIf_ErasePendingResponseComplete(void) { return false; }

/**
 * @brief 保存SecurityAccess生成的四字节seed。
 * @Pro iso14229正常通过回调把业务数据复制到响应，本测试直接调用静态处理器，故用该桩保留seed并返回
 * 肯定结果；长度和空指针断言保证测试不会掩盖错误业务输出。
 * 1. 显式忽略 Server 对象；
 * 2. 断言源地址有效且长度不超过测试缓冲；
 * 3. 复制响应数据并保存实际长度；
 * 4. 返回肯定响应。
 * @param server 当前Server，本桩不修改它。
 * @param src 四字节seed源地址。
 * @param len 必须为4。
 * @return UDS_PositiveResponse。
 */
static uint8_t Test_CopyBytes(UDSServer_t *server, const void *src, uint16_t len)
{
  (void)server;
  assert(src != NULL && len <= sizeof(copied_bytes));
  memcpy(copied_bytes, src, len);
  copied_length = len;
  return (uint8_t)UDS_PositiveResponse;
}

/**
 * @brief 验证阶段5三个状态DID的长度、标志、失败原因和大端字段布局。
 * @Pro 依次读取F1A0/F1A1/F1A2/F1A3：F1A0必须保留升级失败与HAL错误，F1A1必须包含启动和RCC原因，
 * F1A2报告安全失败/剩余延时，F1A3报告WDI健康度。固定的非对称字节值能发现偏移或端序错误。
 * 1. 分别构造 F1A0、F1A1、F1A2、F1A3 和 F1A4 读取参数；
 * 2. 调用真实 DID 处理器并核对每项响应长度；
 * 3. 检查状态、标志、原因和 HAL 错误字段；
 * 4. 通过大端解码逐项验证 32 位字段的偏移和值。
 * @param server 已初始化为编程会话的测试Server。
 * @return 无返回值；任一字段不符合DID合同即assert失败。
 * @note 阶段5最终版追加F1A4断言，证明最近失败记录与F1A0当前操作状态相互独立。
 */
static void Test_StatusDids(UDSServer_t *server)
{
  UDSRDBIArgs_t update_args = { .dataId = UDS_DID_UPDATE_STATUS, .copy = Test_CopyBytes };
  UDSRDBIArgs_t boot_args = { .dataId = UDS_DID_BOOT_RUNTIME_STATUS, .copy = Test_CopyBytes };
  UDSRDBIArgs_t security_args = { .dataId = UDS_DID_SECURITY_STATUS, .copy = Test_CopyBytes };
  UDSRDBIArgs_t watchdog_args = { .dataId = UDS_DID_WATCHDOG_STATUS, .copy = Test_CopyBytes };
  UDSRDBIArgs_t failure_args = { .dataId = UDS_DID_LAST_UPDATE_FAILURE, .copy = Test_CopyBytes };

  assert(UdsServer_OnReadDataByIdentifier(server, &update_args) == UDS_PositiveResponse);
  assert(copied_length == 24U && copied_bytes[0] == UPDATE_STATE_ERROR);
  assert(copied_bytes[1] == UPDATE_RESULT_FLASH_ERROR);
  assert(UdsServer_ReadU32Be(&copied_bytes[16]) == 0x11223344UL);

  assert(UdsServer_OnReadDataByIdentifier(server, &boot_args) == UDS_PositiveResponse);
  assert(copied_length == 16U && copied_bytes[0] == UDS_STATUS_FORMAT_VERSION);
  assert(copied_bytes[1] == BOOT_STATE_STAY_REQUESTED && copied_bytes[2] == 1U);
  assert(UdsServer_ReadU32Be(&copied_bytes[4]) == 0x12345678UL);
  assert(UdsServer_ReadU32Be(&copied_bytes[8]) == 0x89ABCDEFUL);

  assert(UdsServer_OnReadDataByIdentifier(server, &security_args) == UDS_PositiveResponse);
  assert(copied_length == 12U && copied_bytes[0] == UDS_STATUS_FORMAT_VERSION);
  assert(copied_bytes[1] == 3U && copied_bytes[2] == 1U);
  assert(UdsServer_ReadU32Be(&copied_bytes[4]) == UDS_SECURITY_RETRY_DELAY_MS);

  assert(UdsServer_OnReadDataByIdentifier(server, &watchdog_args) == UDS_PositiveResponse);
  assert(copied_length == 24U && copied_bytes[1] == 0x07U);
  assert(UdsServer_ReadU32Be(&copied_bytes[4]) == 0x01020304UL);
  assert(UdsServer_ReadU32Be(&copied_bytes[20]) == 0x41424344UL);

  assert(UdsServer_OnReadDataByIdentifier(server, &failure_args) == UDS_PositiveResponse);
  assert(copied_length == 16U && copied_bytes[0] == UDS_STATUS_FORMAT_VERSION);
  assert(copied_bytes[1] == UPDATE_RESULT_FLASH_ERROR);
  assert(copied_bytes[2] == UPDATE_STATE_DOWNLOADING);
  assert(UdsServer_ReadU32Be(&copied_bytes[4]) == 0x55667788UL);
  assert(UdsServer_ReadU32Be(&copied_bytes[8]) == 3U);
  assert(UdsServer_ReadU32Be(&copied_bytes[12]) == 7U);
}

/**
 * @brief 验证0x27三次失败、10秒延时、会话切换防绕过及到期恢复。
 * @Pro 每轮先请求新seed，再发送与正确值异或1的错误key。前两次应返回0x35，第三次返回0x36并进入
 * 10秒等待；切到默认会话会重新上锁和中止下载，但失败状态必须保留。9999ms仍返回0x37，10000ms到期
 * 才允许新seed，随后正确key应清零全部失败状态。
 * 1. 清空 UDS 上下文并进入编程会话；
 * 2. 连续三次请求 seed 并提交错误 key，检查 0x35、0x36 和 seed 一次性消费；
 * 3. 验证安全 DID 与等待期内 NRC 0x37；
 * 4. 切到默认会话，确认重新上锁、中止下载但不清除失败延时；
 * 5. 检查 9999 ms 仍被拒绝，10000 ms 到期后允许新 seed；
 * 6. 提交正确 key，确认失败计数和延时状态清零。
 * @param server 测试Server，函数会改变其会话和安全等级。
 * @return 无返回值；安全策略任一边界不符即assert失败。
 */
static void Test_SecurityDelayAndRelock(UDSServer_t *server)
{
  UDSSecAccessRequestSeedArgs_t seed_args = {
      .level = UDS_SERVER_PROGRAMMING_SECURITY_LEVEL,
      .dataRecord = NULL,
      .len = 0U,
      .copySeed = Test_CopyBytes };
  UDSDiagSessCtrlArgs_t default_args = { .type = UDS_LEV_DS_DS };
  uint8_t key_bytes[4];
  uint32_t seed;
  uint32_t wrong_key;
  unsigned attempt;

  memset(&s_uds, 0, sizeof(s_uds));
  server->sessionType = UDS_LEV_DS_PRGS;
  test_now = 100U;

  for (attempt = 1U; attempt <= UDS_SECURITY_MAX_FAILED_KEYS; ++attempt)
  {
    assert(UdsServer_OnSecuritySeed(server, &seed_args) == UDS_PositiveResponse);
    assert(copied_length == 4U);
    seed = UdsServer_ReadU32Be(copied_bytes);
    wrong_key = UdsServer_CalculateDevelopmentKey(seed) ^ 1U;
    UdsServer_WriteU32Be(wrong_key, key_bytes);
    {
      UDSSecAccessValidateKeyArgs_t key_args = {
          .level = UDS_SERVER_PROGRAMMING_SECURITY_LEVEL,
          .key = key_bytes,
          .len = sizeof(key_bytes) };
      const UDSErr_t expected = (attempt < UDS_SECURITY_MAX_FAILED_KEYS)
                                    ? UDS_NRC_InvalidKey
                                    : UDS_NRC_ExceedNumberOfAttempts;
      assert(UdsServer_OnSecurityKey(server, &key_args) == expected);
      assert(s_uds.active_seed == 0U);
    }
  }

  assert(s_uds.security_delay_active && s_uds.failed_key_count == 3U);
  Test_StatusDids(server);
  assert(UdsServer_OnSecuritySeed(server, &seed_args) ==
         UDS_NRC_RequiredTimeDelayNotExpired);

  server->securityLevel = UDS_SERVER_PROGRAMMING_SECURITY_LEVEL;
  assert(UdsServer_OnSessionControl(server, &default_args) == UDS_PositiveResponse);
  assert(server->securityLevel == 0U && abort_count == 1U);
  assert(s_uds.security_delay_active && s_uds.failed_key_count == 3U);

  server->sessionType = UDS_LEV_DS_PRGS;
  test_now += UDS_SECURITY_RETRY_DELAY_MS - 1U;
  assert(UdsServer_OnSecuritySeed(server, &seed_args) ==
         UDS_NRC_RequiredTimeDelayNotExpired);
  ++test_now;
  assert(UdsServer_OnSecuritySeed(server, &seed_args) == UDS_PositiveResponse);
  assert(!s_uds.security_delay_active && s_uds.failed_key_count == 0U);

  seed = UdsServer_ReadU32Be(copied_bytes);
  UdsServer_WriteU32Be(UdsServer_CalculateDevelopmentKey(seed), key_bytes);
  {
    UDSSecAccessValidateKeyArgs_t key_args = {
        .level = UDS_SERVER_PROGRAMMING_SECURITY_LEVEL,
        .key = key_bytes,
        .len = sizeof(key_bytes) };
    assert(UdsServer_OnSecurityKey(server, &key_args) == UDS_PositiveResponse);
  }
}
/** @brief 验证实际UDS复位处理器的授权条件、发送等待和超时。
 * @Pro 直接包含项目源文件以访问静态处理器；链接器删除无关服务，不替代被测复位实现。
 * 测试忙拒绝、抑制响应拒绝、未发送不复位、成功复位及超时取消后的迟到确认无效。
 * 1. 验证升级忙时 HardReset 被拒绝且不武装响应；
 * 2. 验证抑制肯定响应的子功能被拒绝；
 * 3. 接受合法请求后检查未完成发送不能复位、完成后才能复位；
 * 4. 在 Tick 回绕附近验证 1000 ms 超时取消及迟到确认无效；
 * 5. 运行 SecurityAccess 延时和各状态 DID 用例；
 * 6. 全部断言通过后输出 PASS 并返回 0。
 * @return 所有断言通过返回0。
 */
int main(void)
{
  UDSServer_t server = {0};
  UDSECUResetArgs_t args = { .type = UDS_LEV_RT_HR };
  server.r.recv_buf[1] = 1U;
  busy = true;
  assert(UdsServer_OnEcuReset(&server, &args) == UDS_NRC_ConditionsNotCorrect);
  assert(armed == 0U);
  busy = false;
  server.r.recv_buf[1] = 0x81U;
  assert(UdsServer_OnEcuReset(&server, &args) == UDS_NRC_SubFunctionNotSupported);
  server.r.recv_buf[1] = 1U;
  assert(UdsServer_OnEcuReset(&server, &args) == UDS_PositiveResponse);
  server.ecuResetScheduled = 1U;
  test_now = 100U;
  UdsServer_ProcessReset(&server);
  assert(test_resets == 0U);
  complete = true;
  UdsServer_ProcessReset(&server);
  assert(test_resets == 1U);
  test_now = UINT32_MAX - 99U;
  assert(UdsServer_OnEcuReset(&server, &args) == UDS_PositiveResponse);
  server.ecuResetScheduled = 1U;
  server.notReadyToReceive = true;
  test_now += 1000U;
  UdsServer_ProcessReset(&server);
  assert(server.ecuResetScheduled == 0U && server.notReadyToReceive);
  complete = true;
  UdsServer_ProcessReset(&server);
  assert(test_resets == 1U);
  Test_SecurityDelayAndRelock(&server);
  puts("Stage4 reset and Stage5 UDS diagnostics/security tests: PASS");
  return 0;
}
