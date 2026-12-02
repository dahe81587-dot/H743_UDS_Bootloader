#include "uds_server.h"

#include <stddef.h>
#include <string.h>

#include "boot_manager.h"
#include "image_manager.h"
#include "can_if.h"
#include "stm32h7xx_hal.h"
#include "update_manager.h"
#include "watchdog_if.h"

/** 项目自定义擦除 APP RoutineIdentifier。 */
#define UDS_ROUTINE_ERASE_APPLICATION (0xFF00U)

/** 项目自定义验证待提交镜像 CRC RoutineIdentifier。 */
#define UDS_ROUTINE_VERIFY_IMAGE      (0xFF01U)

/** UDS RequestDownload 肯定响应公布的最大完整 0x36 报文长度。 */
#define UDS_PROGRAMMING_MAX_BLOCK_LENGTH (256U)

/** 连续错误 key 达到该次数后返回 NRC 0x36。 */
#define UDS_SECURITY_MAX_FAILED_KEYS     (3U)

/** 达到失败阈值后的开发级重试等待时间；RAM断电后不保留。 */
#define UDS_SECURITY_RETRY_DELAY_MS       (10000U)

/** HardReset 肯定响应后的基础延迟；阶段4再接入 Tx Complete 确认。 */
#define UDS_RESET_DELAY_MS                (100U)

/** Boot 软件识别 DID。 */
#define UDS_DID_BOOT_SOFTWARE_ID          (0xF180U)

/** APP 软件识别 DID。 */
#define UDS_DID_APPLICATION_SOFTWARE_ID   (0xF181U)

/** 项目自定义升级状态 DID。 */
#define UDS_DID_UPDATE_STATUS             (0xF1A0U)

/** 项目自定义Boot启动与复位原因DID。 */
#define UDS_DID_BOOT_RUNTIME_STATUS       (0xF1A1U)

/** 项目自定义SecurityAccess状态DID。 */
#define UDS_DID_SECURITY_STATUS           (0xF1A2U)

/** 项目自定义外部看门狗状态DID。 */
#define UDS_DID_WATCHDOG_STATUS           (0xF1A3U)

/** 项目自定义最近升级失败记录DID。 */
#define UDS_DID_LAST_UPDATE_FAILURE       (0xF1A4U)

/** 阶段5自定义DID数据格式版本，后续扩字段时必须递增。 */
#define UDS_STATUS_FORMAT_VERSION          (1U)

/** UDS Server 单实例业务状态。 */
typedef struct
{
  UDSServer_t *server;          /**< 绑定的 iso14229 Server。 */
  uint32_t active_seed;         /**< 最近一次发出的非零 seed。 */
  uint32_t seed_counter;        /**< 防止同一次上电重复生成相同 seed。 */
  uint8_t failed_key_count;     /**< 连续错误 key 次数。 */
  bool security_delay_active;   /**< 达到失败阈值后是否仍处于等待期。 */
  uint32_t security_delay_deadline_ms; /**< 允许再次请求seed的绝对Tick。 */
  bool erase_request_active;    /**< 当前 0x31 FF00 是否正在等待异步完成。 */
  bool erase_pending_confirmed; /**< 首个 0x78 已经由 FDCAN 确认发送，可开始扇区擦除。 */
  uint32_t erase_pending_deadline_ms; /**< 首个等待响应最多允许 1000 ms 完成发送。 */
  uint32_t reset_deadline_ms;   /**< 最多等待发送确认1000ms。 */
} uds_server_context_t;

/** 全局单实例上下文。 */
static uds_server_context_t s_uds;

/**
 * @brief 使用可处理32位Tick回绕的方式判断截止时刻是否到达。
 * @Pro HAL Tick约49.7天会回绕，直接使用now>=deadline会在边界附近误判。这里把无符号差值解释为有
 * 符号数，只要单次定时小于2^31毫秒，就能统一服务于10秒安全等待并正确跨越回绕点。
 * 1. 用无符号减法计算 now_ms 与 deadline_ms 的回绕安全差值；
 * 2. 把差值解释为 int32_t，非负表示截止时刻已到；
 * 3. 返回判断结果，不修改任何定时状态。
 * @param now_ms 当前HAL毫秒计数。
 * @param deadline_ms 先前按now+duration计算的绝对截止值。
 * @return true表示当前时刻已经到达或超过截止值，false表示仍需等待。
 */
static bool UdsServer_TimeReached(uint32_t now_ms, uint32_t deadline_ms)
{
  return ((int32_t)(now_ms - deadline_ms) >= 0);
}

/**
 * @brief 到期时解除SecurityAccess重试等待并清零连续失败次数。
 * 1. 错误的key达到限制，启动安全延时，这段时间拒绝安全访问。
 * 2. 延迟到期，清除延时标志、截止时间、连续失败次数，Tester可以重新请求Seed并开始新的0x27流程
 * @Pro 失败延时不能只在请求seed时临时判断，否则诊断DID会长期显示过期状态。本函数集中维护延时状态：
 * 若未激活则不动作；若10秒未到保持锁定；到期后同时清除active标志、deadline和失败次数，允许Tester
 * 从新的seed重新开始。它不修改iso14229的securityLevel，因此会话退出后的重新锁定仍然有效。
 * 1. 检查安全延时是否已激活；
 * 2. 用回绕安全函数判断当前时间是否达到截止点；
 * 3. 未到期或未激活时保持全部安全状态不变；
 * 4. 到期时清除活动标志、截止 Tick 和连续失败次数，允许重新请求 seed。
 * @param now_ms 当前HAL毫秒计数，用于确定延时是否结束。
 * @return 无返回值；结果保存在s_uds安全上下文中。
 */
static void UdsServer_UpdateSecurityDelay(uint32_t now_ms)
{
  if (s_uds.security_delay_active &&
      UdsServer_TimeReached(now_ms, s_uds.security_delay_deadline_ms))
  {
    s_uds.security_delay_active = false;
    s_uds.security_delay_deadline_ms = 0U;
    s_uds.failed_key_count = 0U;
  }
}

/**
 * @brief 计算SecurityAccess当前剩余等待毫秒数。
 * @Pro 0xF1A2需要把内部绝对截止Tick转换成Tester可理解的剩余时间。本函数先推进到期状态，再用无符号
 * 减法返回剩余值；未激活或刚到期均返回0，避免把回绕后的巨大数值误报给诊断工具。
 * 1. 先调用安全延时维护函数，及时清除已经到期的锁定；
 * 2. 延时仍活动时以 deadline-now 计算剩余毫秒；
 * 3. 未活动时返回 0，避免报告无效剩余时间。
 * @param now_ms 当前HAL毫秒计数。
 * @return 仍需等待的毫秒数；没有活动延时时为0。
 */
static uint32_t UdsServer_GetSecurityDelayRemaining(uint32_t now_ms)
{
  UdsServer_UpdateSecurityDelay(now_ms);
  return s_uds.security_delay_active
             ? (uint32_t)(s_uds.security_delay_deadline_ms - now_ms)
             : 0U;
}

/**
 * @brief 在计划复位事件中核对本次响应的物理发送结果。
 * @Pro 第三方协议栈按延迟产生复位事件，但延迟不能代替Tx成功。本函数要求有效计划及本次CAN确认，
 * 确认后才复位；1000ms未确认则取消计划并保留接收锁定，避免迟到响应与后续请求混淆。
 * 超时后主循环继续运行，需人工复位恢复；未确认的超时绝不当作成功。
 * 1. 检查 Server 指针和 ecuResetScheduled 计划标志，无有效计划时立即返回；
 * 2. 查询本次 0x11 肯定响应对应的硬件 Tx 完成状态；
 * 3. 确认成功时调用 NVIC_SystemReset 执行复位；
 * 4. 未确认且等待超过 1000 ms 时取消复位计划；
 * 5. 尚未确认也未超时时保持计划，等待下一轮任务再次检查。
 * @param server 当前服务器，NULL时忽略。
 * @return 无返回值，成功时触发系统复位。
 */
static void UdsServer_ProcessReset(UDSServer_t *server)
{
  if ((server == NULL) || !server->ecuResetScheduled) return;
  if (CanIf_ResetResponseComplete())
  {
    NVIC_SystemReset();
  }
  else if ((int32_t)(HAL_GetTick() - s_uds.reset_deadline_ms) >= 0)
  {
    server->ecuResetScheduled = 0U;
  }
}

/**
 * @brief 把 4 字节大端数组转换为 CPU uint32_t。
 * @Pro UDS在线路上使用高字节在前的网络序，而STM32H743按小端方式存放uint32_t，不能通过指针强转
 * 直接读取。本函数逐字节移位组合，既与CPU端序无关，也不要求输入地址四字节对齐，用于统一解析CRC、
 * seed/key和例程参数，避免不同服务各自实现时出现字节顺序差异。
 * 1. 读取输入数组的四个网络序字节；
 * 2. 分别左移 24、16、8、0 位后进行按位或；
 * 3. 返回与 CPU 存储端序无关的 32 位数值。
 * @param bytes 指向至少 4 字节的网络序数据。
 * @return 主机字节序 32 位整数。
 */
static uint32_t UdsServer_ReadU32Be(const uint8_t *bytes)
{
  return ((uint32_t)bytes[0] << 24U) |
         ((uint32_t)bytes[1] << 16U) |
         ((uint32_t)bytes[2] << 8U) |
         (uint32_t)bytes[3];
}

/**
 * @brief 把 CPU uint32_t 编码为 4 字节大端数组。
 * @Pro DID响应、SecurityAccess seed和CRC响应都必须以UDS约定的大端顺序发送。本函数显式提取32位数值
 * 的四个字节写入输出缓冲，使所有服务共用同一编码规则，同时避免未对齐uint32_t写访问。
 * 1. 从 32 位输入依次提取最高到最低四个字节；
 * 2. 按网络序写入调用者提供的连续字节缓冲；
 * 3. 不通过 uint32_t 指针写入，因此不引入端序或对齐依赖。
 * @param value 待编码数值。
 * @param bytes 输出缓冲区，至少 4 字节。
 * @return 无返回值。
 */
static void UdsServer_WriteU32Be(uint32_t value, uint8_t *bytes)
{
  bytes[0] = (uint8_t)(value >> 24U);
  bytes[1] = (uint8_t)(value >> 16U);
  bytes[2] = (uint8_t)(value >> 8U);
  bytes[3] = (uint8_t)value;
}

/**
 * @brief 判断当前是否同时满足 Programming Session 和已解锁条件。
 * @Pro 擦除和写Flash属于高风险操作，不能仅凭服务格式正确就执行。本函数把“已进入编程会话”和“已
 * 完成指定安全等级解锁”组合成统一授权条件，供0x31、0x34、0x36和0x37复用；这样新增刷写服务时不会
 * 因漏掉其中一项检查而意外开放编程能力。
 * 1. 检查 Server 指针是否有效；
 * 2. 检查当前诊断会话是否为 Programming Session；
 * 3. 检查当前安全等级是否等于项目编程解锁等级；
 * 4. 三项同时满足时返回 true，否则拒绝编程操作。
 * @param server 当前 UDS Server。
 * @return true 表示允许刷写服务，false 表示权限不足。
 */
static bool UdsServer_ProgrammingIsAllowed(const UDSServer_t *server)
{
  return (server != NULL) &&
         (server->sessionType == UDS_LEV_DS_PRGS) &&
         (server->securityLevel == UDS_SERVER_PROGRAMMING_SECURITY_LEVEL);
}

/**
 * @brief 把 UpdateManager 结果转换为 ISO 14229 NRC。
 * @Pro UpdateManager使用与协议无关的内部结果枚举，而Tester只能理解ISO14229肯定响应和NRC。本函数
 * 建立唯一映射：参数、顺序、范围、长度、CRC和Flash错误分别转换为稳定的诊断语义，使底层状态机保持
 * 可测试、可移植，同时避免每个UDS服务对同一内部错误返回不同NRC。
 * 1. 读取 UpdateManager 返回的协议无关结果枚举；
 * 2. 通过 switch 将成功、等待、参数、顺序、范围和长度错误映射到对应响应；
 * 3. 把 CRC、向量、Flash 及未知错误统一映射为 GeneralProgrammingFailure；
 * 4. 返回唯一的 UDS 响应码，业务函数不重复解释底层错误。
 * @param result 更新管理器结果。
 * @return UDS 肯定响应代码或具体 NRC。
 */
static UDSErr_t UdsServer_MapUpdateResult(update_result_t result)
{
  switch (result)
  {
    case UPDATE_RESULT_OK:
      return UDS_PositiveResponse;
    case UPDATE_RESULT_PENDING:
      return UDS_NRC_RequestCorrectlyReceived_ResponsePending;
    case UPDATE_RESULT_INVALID_ARG:
      return UDS_NRC_IncorrectMessageLengthOrInvalidFormat;
    case UPDATE_RESULT_INVALID_STATE:
      return UDS_NRC_RequestSequenceError;
    case UPDATE_RESULT_RANGE_ERROR:
      return UDS_NRC_RequestOutOfRange;
    case UPDATE_RESULT_LENGTH_ERROR:
      return UDS_NRC_TransferDataSuspended;
    case UPDATE_RESULT_CRC_ERROR:
    case UPDATE_RESULT_VECTOR_ERROR:
    case UPDATE_RESULT_FLASH_ERROR:
    default:
      return UDS_NRC_GeneralProgrammingFailure;
  }
}

/**
 * @brief 生成本次 SecurityAccess 的非零开发级 seed。
 * @Pro 开发阶段需要让0x27链路具备每次请求不完全相同的seed，以验证会话、请求顺序和key计算流程。
 * 本函数混合芯片UID、毫秒值和单调计数器，并把偶然得到的0替换为固定非零值；它只降低重复概率，不
 * 提供密码学安全，量产时必须替换为具有秘密材料、防重放和失败延时的安全实现。
 * 1. 递增本次上电周期内的 seed_counter；
 * 2. 混合三组芯片 UID、当前 Tick、计数器及固定常量生成开发级 seed；
 * 3. 若混合结果偶然为零，则替换为固定非零值；
 * 4. 保存计数器并返回本次非零 seed。
 * @return 32 位非零 seed。
 * @note 混合 UID、系统毫秒和计数器只为减少重复，不是密码学随机数。
 */
static uint32_t UdsServer_GenerateSeed(void)
{
  uint32_t seed; /**< 混合 UID、时间和计数器后生成的本次开发级挑战值。 */

  ++s_uds.seed_counter;
  seed = HAL_GetUIDw0() ^
         (HAL_GetUIDw1() << 7U) ^
         HAL_GetTick() ^
         (s_uds.seed_counter * 0x9E3779B9UL);

  if (seed == 0U)
  {
    seed = 0xA5C39E71UL;
  }
  return seed;
}

/**
 * @brief 处理 0x10 会话切换事件。
 * @Pro UDS服务的可用范围和超时行为都由当前会话决定。本函数只接受默认、编程和扩展三种已实现会话，
 * 为肯定响应填写P2/P2*，并在离开编程会话时清除安全等级、seed、失败计数和未提交下载上下文；这样
 * Tester不能把一次编程授权或半完成传输带入其他会话继续使用。
 * 1. 检查 Server 与事件参数指针，非法调用返回 GeneralReject；
 * 2. 只接受默认、编程和扩展会话，其他子功能返回不支持；
 * 3. 为肯定响应填写项目 P2 与 P2* 时间；
 * 4. 离开编程会话时清除安全等级和活动 seed，并中止未提交下载；
 * 5. 返回肯定响应，由第三方栈完成会话状态切换。
 * @param server 当前服务器。
 * @param args 会话请求及 P2/P2* 输出参数。
 * @return 肯定响应或不支持的子功能 NRC。
 * @note 阶段5保留失败计数和活动延时，防止通过切换会话绕过0x27等待；离开编程会话仍立即重新上锁。
 */
static UDSErr_t UdsServer_OnSessionControl(UDSServer_t *server,
                                           UDSDiagSessCtrlArgs_t *args)
{
  if ((server == NULL) || (args == NULL))
  {
    return UDS_NRC_GeneralReject;
  }

  if ((args->type != UDS_LEV_DS_DS) &&
      (args->type != UDS_LEV_DS_PRGS) &&
      (args->type != UDS_LEV_DS_EXTDS))
  {
    return UDS_NRC_SubFunctionNotSupported;
  }

  args->p2_ms = 50U;
  /* 单次 HAL_FLASHEx_Erase 阻塞实测约 7.23 s；P2* 留出温度、电压和调度裕量。 */
  args->p2_star_ms = 30000U;

  if (args->type != UDS_LEV_DS_PRGS)
  {
    /* 离开编程会话必须重新上锁，未提交下载保持不可启动。 */
    server->securityLevel = 0U;
    s_uds.active_seed = 0U;
    UpdateManager_Abort();
  }

  return UDS_PositiveResponse;
}

/**
 * @brief 处理 0x11 ECUReset 请求。
 * @Pro 复位可能中断Flash擦除或下载，因此本函数只支持HardReset，并在UpdateManager忙时返回条件不
 * 正确。允许复位时只向iso14229提供响应后的基础延迟，不在回调内立即复位，使协议栈有机会先发送肯定
 * 响应；真正的Tx Complete确认将在阶段4接入。
 * 1. 检查 Server 和复位参数指针；
 * 2. 只接受 HardReset，拒绝未实现的其他复位子功能；
 * 3. 查询 UpdateManager，擦除或下载进行中时拒绝复位；
 * 4. 检查原始子功能的抑制响应位，确保本流程一定会发送肯定响应；
 * 5. 清除旧 Tx 确认并武装本次响应跟踪，设置最长确认截止时间；
 * 6. 向协议栈提供基础响应延时并返回肯定响应，实际复位留给计划事件处理。
 * @param server 当前服务器。
 * @param args 复位类型及响应后延迟。
 * @return 肯定响应或条件/子功能 NRC。
 */
static UDSErr_t UdsServer_OnEcuReset(UDSServer_t *server,
                                     UDSECUResetArgs_t *args)
{
  if ((args == NULL) || (server == NULL))
  {
    return UDS_NRC_GeneralReject;
  }
  if (args->type != UDS_LEV_RT_HR)
  {
    return UDS_NRC_SubFunctionNotSupported;
  }
  if (UpdateManager_IsBusy())
  {
    return UDS_NRC_ConditionsNotCorrect;
  }

  /* 阶段4要求肯定响应确认，明确拒绝抑制响应的0x81子功能，避免无响应却等待发送。 */
  if ((server->r.recv_buf[1] & 0x80U) != 0U)
  {
    return UDS_NRC_SubFunctionNotSupported;
  }
  CanIf_ArmResetResponse();
  s_uds.reset_deadline_ms = HAL_GetTick() + 1000U;
  args->powerDownTimeMillis = UDS_RESET_DELAY_MS;
  return UDS_PositiveResponse;
}

/**
 * @brief 处理 0x22 的版本、升级、启动、安全和看门狗状态DID。
 * @Pro Bootloader需要向Tester提供自身版本、已提交APP信息和当前升级状态，便于刷写前确认目标、失败
 * 后定位阶段。本函数按DID选择固定长度响应：Boot ID来自常量，APP版本和CRC只在元数据有效时返回，
 * 更新状态则从UpdateManager快照编码；所有数据都通过iso14229提供的边界安全copy函数写入响应。
 * @param server 当前服务器。
 * @param args DID 和 iso14229 提供的安全拷贝函数。
 * @return 肯定响应、长度错误或 RequestOutOfRange。
 * @note 阶段5追加F1A1/F1A2/F1A3/F1A4，分别报告启动复位、安全等待、外部看门狗和最近失败；原有
 * F1A0继续保存当前升级状态、最近操作结果和HAL Flash错误，保持既有Tester解析兼容。
 * 1. 检查 Server、事件参数及安全复制函数；
 * 2. 按 dataId 路由到 Boot ID、APP 信息、当前升级、启动、安全、看门狗或失败记录；
 * 3. 需要运行状态的 DID 先从对应管理模块取得只读快照；
 * 4. 清零固定响应缓冲，并按各 DID 版本化布局填入标志和大端 32 位字段；
 * 5. 通过 iso14229 的 copy 回调执行边界安全复制并返回其结果；
 * 6. 未实现 DID 返回 RequestOutOfRange，且不泄露未初始化缓冲内容。
 */
static UDSErr_t UdsServer_OnReadDataByIdentifier(UDSServer_t *server,
                                                 UDSRDBIArgs_t *args)
{
  static const uint8_t boot_id[] = "H743-UDS-BL-0.3"; /**< DID F180 返回的 Boot 软件标识。 */
  image_metadata_t metadata;             /**< 从独立 Flash 区读取的 APP 元数据快照。 */
  update_status_t update_status;         /**< 当前升级或最近失败状态快照。 */
  watchdog_status_t watchdog_status;     /**< 外部看门狗运行统计快照。 */
  uint32_t now_ms;                       /**< 计算安全延时剩余时间的当前 Tick。 */
  uint8_t response[24];                  /**< 所有二进制 DID 共用的最大响应暂存区。 */

  if ((server == NULL) || (args == NULL) || (args->copy == NULL))
  {
    return UDS_NRC_GeneralReject;
  }

  switch (args->dataId)
  {
    case UDS_DID_BOOT_SOFTWARE_ID:
      return (UDSErr_t)args->copy(server, boot_id, (uint16_t)(sizeof(boot_id) - 1U));

    case UDS_DID_APPLICATION_SOFTWARE_ID:
      memset(response, 0, 8U);
      if ((ImageManager_ReadMetadata(&metadata) == IMAGE_MANAGER_OK) &&
          (ImageManager_ValidateMetadata(&metadata) == IMAGE_MANAGER_OK))
      {
        UdsServer_WriteU32Be(metadata.app_version, &response[0]);
        UdsServer_WriteU32Be(metadata.image_crc32, &response[4]);
      }
      return (UDSErr_t)args->copy(server, response, 8U);

    case UDS_DID_UPDATE_STATUS:
      UpdateManager_GetStatus(&update_status);
      memset(response, 0, sizeof(response));
      response[0] = (uint8_t)update_status.state;
      response[1] = (uint8_t)update_status.last_result;
      UdsServer_WriteU32Be(update_status.total_size, &response[4]);
      UdsServer_WriteU32Be(update_status.received_size, &response[8]);
      UdsServer_WriteU32Be(update_status.calculated_crc32, &response[12]);
      UdsServer_WriteU32Be(update_status.flash_hal_error, &response[16]);
      UdsServer_WriteU32Be(update_status.update_counter, &response[20]);
      return (UDSErr_t)args->copy(server, response, sizeof(response));

    case UDS_DID_BOOT_RUNTIME_STATUS:
      memset(response, 0, 16U);
      response[0] = UDS_STATUS_FORMAT_VERSION;
      response[1] = (uint8_t)BootManager_GetState();
      response[2] = ImageManager_IsApplicationValid() ? 1U : 0U;
      UdsServer_WriteU32Be(BootManager_GetRequestReason(), &response[4]);
      UdsServer_WriteU32Be(BootManager_GetResetStatus(), &response[8]);
      UdsServer_WriteU32Be(HAL_GetTick(), &response[12]);
      return (UDSErr_t)args->copy(server, response, 16U);

    case UDS_DID_SECURITY_STATUS:
      now_ms = HAL_GetTick();
      memset(response, 0, 12U);
      UdsServer_WriteU32Be(UdsServer_GetSecurityDelayRemaining(now_ms), &response[4]);
      response[0] = UDS_STATUS_FORMAT_VERSION;
      response[1] = s_uds.failed_key_count;
      response[2] = s_uds.security_delay_active ? 1U : 0U;
      response[3] = server->securityLevel;
      UdsServer_WriteU32Be(s_uds.seed_counter, &response[8]);
      return (UDSErr_t)args->copy(server, response, 12U);

    case UDS_DID_WATCHDOG_STATUS:
      Watchdog_GetStatus(&watchdog_status);
      memset(response, 0, sizeof(response));
      response[0] = UDS_STATUS_FORMAT_VERSION;
      response[1] = (watchdog_status.initialized ? 0x01U : 0U) |
                    (watchdog_status.service_enabled ? 0x02U : 0U) |
                    (watchdog_status.long_operation_active ? 0x04U : 0U);
      UdsServer_WriteU32Be(watchdog_status.feed_count, &response[4]);
      UdsServer_WriteU32Be(watchdog_status.inhibited_feed_count, &response[8]);
      UdsServer_WriteU32Be(watchdog_status.last_feed_ms, &response[12]);
      UdsServer_WriteU32Be(watchdog_status.max_feed_gap_ms, &response[16]);
      UdsServer_WriteU32Be(watchdog_status.late_feed_count, &response[20]);
      return (UDSErr_t)args->copy(server, response, sizeof(response));

    case UDS_DID_LAST_UPDATE_FAILURE:
      UpdateManager_GetStatus(&update_status);
      memset(response, 0, 16U);
      response[0] = UDS_STATUS_FORMAT_VERSION;
      response[1] = (uint8_t)update_status.last_failure_result;
      response[2] = (uint8_t)update_status.last_failure_state;
      UdsServer_WriteU32Be(update_status.last_failure_flash_hal_error, &response[4]);
      UdsServer_WriteU32Be(update_status.failure_counter, &response[8]);
      UdsServer_WriteU32Be(update_status.last_failure_update_counter, &response[12]);
      return (UDSErr_t)args->copy(server, response, 16U);

    default:
      return UDS_NRC_RequestOutOfRange;
  }
}

/**
 * @brief 处理 0x27 奇数子功能的种子请求。
 * @Pro SecurityAccess必须遵循“先请求seed、再发送key”的顺序。本函数要求当前处于编程会话、等级与
 * 项目定义一致且请求记录为空，然后生成并保存active_seed，再按大端格式返回；保存seed使后续key只能
 * 针对此次挑战计算，格式或会话错误不会产生新的有效挑战。
 * 1. 检查 Server、参数和 seed 复制回调；
 * 2. 要求当前处于编程会话且安全等级、选项记录长度符合项目约定；
 * 3. 推进并检查 10 秒失败延时，活动期间返回 NRC 0x37；
 * 4. 生成并保存新的非零 active_seed；
 * 5. 将 seed 编码为 4 字节大端数据，通过协议栈回调写入响应。
 * @param server 当前服务器。
 * @param args 安全等级、记录和 seed 拷贝函数。
 * @return 肯定响应或会话/等级 NRC。
 * @note 阶段5在发新seed前检查10秒重试等待，活动期间固定返回NRC 0x37。
 */
static UDSErr_t UdsServer_OnSecuritySeed(UDSServer_t *server,
                                         UDSSecAccessRequestSeedArgs_t *args)
{
  uint8_t seed_bytes[4]; /**< 返回 Tester 的 4 字节网络序 seed。 */

  if ((server == NULL) || (args == NULL) || (args->copySeed == NULL))
  {
    return UDS_NRC_GeneralReject;
  }
  if (server->sessionType != UDS_LEV_DS_PRGS)
  {
    return UDS_NRC_ServiceNotSupportedInActiveSession;
  }
  if ((args->level != UDS_SERVER_PROGRAMMING_SECURITY_LEVEL) || (args->len != 0U))
  {
    return UDS_NRC_RequestOutOfRange;
  }

  UdsServer_UpdateSecurityDelay(HAL_GetTick());
  if (s_uds.security_delay_active)
  {
    return UDS_NRC_RequiredTimeDelayNotExpired;
  }

  s_uds.active_seed = UdsServer_GenerateSeed();
  UdsServer_WriteU32Be(s_uds.active_seed, seed_bytes);
  return (UDSErr_t)args->copySeed(server, seed_bytes, sizeof(seed_bytes));
}

/**
 * @brief 处理 0x27 偶数子功能的 key 验证。
 * @Pro 该函数完成SecurityAccess第二步：检查会话、等级、4字节长度以及是否存在未消费seed，随后把
 * Tester key与本地算法结果比较。错误key会累计次数并在阈值后返回尝试次数超限；正确时清除seed和
 * 失败计数，由iso14229把当前securityLevel更新为已解锁，防止同一seed被重复使用。
 * 1. 检查 Server、参数和当前编程会话；
 * 2. 推进并检查失败重试延时，锁定期间统一返回 NRC 0x37；
 * 3. 校验安全等级、key 指针、4 字节长度及未消费 seed；
 * 4. 解析 Tester key，并根据 active_seed 计算期望值；
 * 5. key 错误时立即消费 seed、累计失败次数，达到三次则启动 10 秒延时；
 * 6. key 正确时清除 seed、失败计数和延时状态，并返回肯定响应。
 * @param server 当前服务器。
 * @param args 安全等级和 Tester key。
 * @return 肯定响应、InvalidKey 或 ExceedNumberOfAttempts。
 * @note 阶段5每次key都消费active_seed；第三次失败启动10秒延时，期间seed/key均返回NRC 0x37。
 */
static UDSErr_t UdsServer_OnSecurityKey(UDSServer_t *server,
                                        UDSSecAccessValidateKeyArgs_t *args)
{
  uint32_t received_key; /**< 从 Tester 网络序字节解析出的 key。 */
  uint32_t expected_key; /**< 使用本次 active_seed 在 ECU 端计算的期望 key。 */

  if ((server == NULL) || (args == NULL))
  {
    return UDS_NRC_GeneralReject;
  }
  if (server->sessionType != UDS_LEV_DS_PRGS)
  {
    return UDS_NRC_ServiceNotSupportedInActiveSession;
  }
  UdsServer_UpdateSecurityDelay(HAL_GetTick());
  if (s_uds.security_delay_active)
  {
    return UDS_NRC_RequiredTimeDelayNotExpired;
  }
  if ((args->level != UDS_SERVER_PROGRAMMING_SECURITY_LEVEL) ||
      (args->key == NULL) ||
      (args->len != 4U) ||
      (s_uds.active_seed == 0U))
  {
    return UDS_NRC_RequestSequenceError;
  }

  received_key = UdsServer_ReadU32Be(args->key);
  expected_key = UdsServer_CalculateDevelopmentKey(s_uds.active_seed);
  if (received_key != expected_key)
  {
    /* 每个seed只允许一次key尝试，下一次必须重新请求挑战。 */
    s_uds.active_seed = 0U;
    ++s_uds.failed_key_count;
    if (s_uds.failed_key_count >= UDS_SECURITY_MAX_FAILED_KEYS)
    {
      s_uds.security_delay_active = true;
      s_uds.security_delay_deadline_ms = HAL_GetTick() + UDS_SECURITY_RETRY_DELAY_MS;
      return UDS_NRC_ExceedNumberOfAttempts;
    }
    return UDS_NRC_InvalidKey;
  }

  s_uds.active_seed = 0U;
  s_uds.failed_key_count = 0U;
  s_uds.security_delay_active = false;
  s_uds.security_delay_deadline_ms = 0U;
  return UDS_PositiveResponse;
}

/**
 * @brief 处理 0x31 擦除与 CRC 校验例程。
 * @Pro 刷写前必须显式擦除APP和元数据，传输结束前又需要可独立执行CRC验证。本函数在统一的会话和
 * 安全检查后路由FF00与FF01：FF00首次调用启动逐扇区擦除并返回0x78，后续调用根据后台状态继续等待或
 * 返回最终结果；FF01读取四字节CRC并调用验证状态机，其他例程ID或控制类型被拒绝。
 * 1. 检查 Server、参数、编程会话和安全解锁授权；
 * 2. 只接受 StartRoutine 控制类型；
 * 3. 对 FF00 首次调用启动异步擦除并返回 0x78，后续调用查询擦除状态；
 * 4. 擦除结束后清除请求活动标志，并返回成功或通用编程失败；
 * 5. 对 FF01 检查 4 字节选项记录，解析期望 CRC 并调用 UpdateManager_Verify；
 * 6. 未实现例程返回 RequestOutOfRange，内部结果统一映射为 NRC。
 * @param server 当前服务器。
 * @param args 例程 ID、控制类型、选项记录和响应拷贝函数。
 * @return 肯定响应、NRC 0x78 或具体失败 NRC。
 */
static UDSErr_t UdsServer_OnRoutineControl(UDSServer_t *server,
                                           UDSRoutineCtrlArgs_t *args)
{
  update_result_t update_result; /**< FF01 镜像验证返回的协议无关结果。 */

  if ((server == NULL) || (args == NULL))
  {
    return UDS_NRC_GeneralReject;
  }
  if (server->sessionType != UDS_LEV_DS_PRGS)
  {
    return UDS_NRC_ServiceNotSupportedInActiveSession;
  }
  if (!UdsServer_ProgrammingIsAllowed(server))
  {
    return UDS_NRC_SecurityAccessDenied;
  }
  if (args->ctrlType != UDS_LEV_RCTP_STR)
  {
    return UDS_NRC_SubFunctionNotSupported;
  }

  if (args->id == UDS_ROUTINE_ERASE_APPLICATION)
  {
    if (!s_uds.erase_request_active)
    {
      (void)UpdateManager_StartErase();
      s_uds.erase_request_active = true;
      s_uds.erase_pending_confirmed = false;
      s_uds.erase_pending_deadline_ms = HAL_GetTick() + 1000U;
      CanIf_ArmErasePendingResponse();
      return UDS_NRC_RequestCorrectlyReceived_ResponsePending;
    }

    if (UpdateManager_GetState() == UPDATE_STATE_ERASING)
    {
      return UDS_NRC_RequestCorrectlyReceived_ResponsePending;
    }

    s_uds.erase_request_active = false;
    s_uds.erase_pending_confirmed = false;
    return (UpdateManager_GetState() == UPDATE_STATE_ERASED)
               ? UDS_PositiveResponse
               : UDS_NRC_GeneralProgrammingFailure;
  }

  if (args->id == UDS_ROUTINE_VERIFY_IMAGE)
  {
    if ((args->optionRecord == NULL) || (args->len != 4U))
    {
      return UDS_NRC_IncorrectMessageLengthOrInvalidFormat;
    }

    update_result = UpdateManager_Verify(UdsServer_ReadU32Be(args->optionRecord));
    return UdsServer_MapUpdateResult(update_result);
  }

  return UDS_NRC_RequestOutOfRange;
}

/**
 * @brief 处理 0x34 并建立下载上下文。
 * @Pro RequestDownload只声明即将发送的地址和长度，本身不能写Flash。本函数先验证编程授权和未压缩、
 * 未加密格式，再把地址与大小交给UpdateManager执行APP首地址、镜像长度和状态检查；成功后向Tester
 * 公布最大0x36报文长度256字节，使后续分块规则由ECU明确给出。
 * 1. 检查 Server、参数、编程会话及 SecurityAccess 授权；
 * 2. 只接受未压缩、未加密的数据格式标识 0；
 * 3. 把下载地址和大小交给 UpdateManager 建立传输上下文；
 * 4. 成功时在肯定响应中公布最大完整 TransferData 报文长度 256；
 * 5. 把内部结果映射为稳定的 UDS 响应码后返回。
 * @param server 当前服务器。
 * @param args 下载地址、大小、格式和最大块长度。
 * @return 肯定响应或会话/安全/范围 NRC。
 */
static UDSErr_t UdsServer_OnRequestDownload(UDSServer_t *server,
                                            UDSRequestDownloadArgs_t *args)
{
  update_result_t result; /**< 建立下载上下文的内部结果。 */

  if ((server == NULL) || (args == NULL))
  {
    return UDS_NRC_GeneralReject;
  }
  if (server->sessionType != UDS_LEV_DS_PRGS)
  {
    return UDS_NRC_ServiceNotSupportedInActiveSession;
  }
  if (!UdsServer_ProgrammingIsAllowed(server))
  {
    return UDS_NRC_SecurityAccessDenied;
  }
  if (args->dataFormatIdentifier != 0U)
  {
    return UDS_NRC_RequestOutOfRange;
  }

  result = UpdateManager_BeginDownload((uint32_t)(uintptr_t)args->addr, args->size);
  if (result == UPDATE_RESULT_OK)
  {
    args->maxNumberOfBlockLength = UDS_PROGRAMMING_MAX_BLOCK_LENGTH;
  }
  return UdsServer_MapUpdateResult(result);
}

/**
 * @brief 处理 0x36 数据块并交给单槽写入状态机。
 * @Pro iso14229核心负责校验BlockSequenceCounter和提取本块payload，本项目回调负责权限及写入结果。
 * 本函数在编程会话且已解锁时把数据和长度原样交给UpdateManager，由后者处理总长度、32字节拼包和
 * 首块延迟提交，再把内部结果转换成Tester可理解的NRC。
 * 1. 检查 Server 与参数指针；
 * 2. 要求当前处于编程会话且安全等级已解锁；
 * 3. 把本块 payload 和长度原样交给 UpdateManager_Write；
 * 4. 将写入、长度、顺序或 Flash 结果映射为 UDS 响应并返回。
 * @param server 当前服务器。
 * @param args 本块数据及可选响应拷贝函数。
 * @return 肯定响应或顺序/长度/Flash NRC。
 */
static UDSErr_t UdsServer_OnTransferData(UDSServer_t *server,
                                         UDSTransferDataArgs_t *args)
{
  if ((server == NULL) || (args == NULL))
  {
    return UDS_NRC_GeneralReject;
  }
  if (server->sessionType != UDS_LEV_DS_PRGS)
  {
    return UDS_NRC_ServiceNotSupportedInActiveSession;
  }
  if (!UdsServer_ProgrammingIsAllowed(server))
  {
    return UDS_NRC_SecurityAccessDenied;
  }

  return UdsServer_MapUpdateResult(UpdateManager_Write(args->data, args->len));
}

/**
 * @brief 处理 0x37，验证 CRC 并执行最终提交。
 * @Pro TransferExit是单槽镜像从“收到全部数据”变成“允许启动”的唯一提交点。本函数允许Tester携带
 * 四字节CRC，或在先执行FF01验证后省略CRC；UpdateManager验证成功并按元数据先、首块后的顺序提交，
 * 随后把ECU实际计算的CRC回传。长度、授权或状态不符时不会写首块。
 * 1. 检查 Server、参数、编程会话和安全授权；
 * 2. 只接受零字节参数或 4 字节期望 CRC；
 * 3. 参数存在时按大端解析 CRC，否则使用先前 FF01 的验证结果；
 * 4. 调用 UpdateManager_Finish 完成长度检查、CRC 验证和最终提交；
 * 5. 提交失败时映射并返回 NRC，不构造成功数据；
 * 6. 提交成功后读取实际 CRC，编码为 4 字节响应并通过安全复制回调返回。
 * @param server 当前服务器。
 * @param args 退出参数；基础版允许 0 字节或 4 字节 CRC。
 * @return 肯定响应或具体失败 NRC。
 */
static UDSErr_t UdsServer_OnRequestTransferExit(
    UDSServer_t *server,
    UDSRequestTransferExitArgs_t *args)
{
  bool crc_is_provided;          /**< TransferExit 是否携带 4 字节期望 CRC。 */
  uint32_t expected_crc = 0U;   /**< 从请求解析的期望 CRC，无参数时保持零。 */
  update_result_t result;       /**< UpdateManager 最终验证和提交结果。 */
  update_status_t status;       /**< 提交成功后的升级状态快照。 */
  uint8_t response_crc[4];      /**< 返回 Tester 的实际计算 CRC 网络序字节。 */

  if ((server == NULL) || (args == NULL))
  {
    return UDS_NRC_GeneralReject;
  }
  if (server->sessionType != UDS_LEV_DS_PRGS)
  {
    return UDS_NRC_ServiceNotSupportedInActiveSession;
  }
  if (!UdsServer_ProgrammingIsAllowed(server))
  {
    return UDS_NRC_SecurityAccessDenied;
  }
  if ((args->len != 0U) && (args->len != 4U))
  {
    return UDS_NRC_IncorrectMessageLengthOrInvalidFormat;
  }

  crc_is_provided = (args->len == 4U);
  if (crc_is_provided)
  {
    expected_crc = UdsServer_ReadU32Be(args->data);
  }

  result = UpdateManager_Finish(expected_crc, crc_is_provided, 0U);
  if (result != UPDATE_RESULT_OK)
  {
    return UdsServer_MapUpdateResult(result);
  }

  UpdateManager_GetStatus(&status);
  UdsServer_WriteU32Be(status.calculated_crc32, response_crc);
  return (args->copyResponse != NULL)
             ? (UDSErr_t)args->copyResponse(server, response_crc, sizeof(response_crc))
             : UDS_PositiveResponse;
}

/**
 * @brief 初始化 UDS 业务上下文。
 * @Pro iso14229 Server只处理通用协议，本项目还需要保存seed、错误次数、异步擦除请求和更新状态。
 * 本函数验证server指针后清空单实例业务上下文、绑定服务器并初始化UpdateManager，保证每次Boot启动
 * 都从锁定、无活动请求的确定状态开始。
 * 1. 检查第三方 Server 指针，NULL 时拒绝初始化；
 * 2. 清零 UDS 单实例上下文，包括 seed、失败次数、延时和复位状态；
 * 3. 保存绑定的 Server 指针；
 * 4. 初始化 UpdateManager 的单槽升级状态；
 * 5. 返回 true 表示项目业务上下文可用。
 * @param server 已初始化的 iso14229 Server。
 * @return true 表示成功，false 表示参数非法。
 */
bool UdsServer_Init(UDSServer_t *server)
{
  if (server == NULL)
  {
    return false;
  }

  memset(&s_uds, 0, sizeof(s_uds));
  s_uds.server = server;
  UpdateManager_Init();
  return true;
}

/**
 * @brief 推进安全等待计时、擦除管理，擦除时延长s3等异步业务任务。
 * @Pro Flash擦除不能全部塞进一次0x31回调。收到请求后先让协议栈发送首个0x78，
 * 硬件确认该帧完成后才允许阻塞式扇区擦除；确认超时则中止，避免无限期卡在擦除态。
 * 每轮只推进UpdateManager一个后台步骤；擦除期间刷新S3，保留编程上下文。
 * 1. 读取当前 Tick 并推进 SecurityAccess 延时状态；
 * 2. 擦除前确认首个 0x78 已由 FDCAN 发送成功；超时则中止事务；
 * 3. 获得确认后调用 UpdateManager_Task，每轮最多推进一个后台擦除步骤；
 * 3. 检查 Server 存在、升级忙且当前不在默认会话；
 * 4. 条件满足时刷新 S3 截止时间，避免长擦除期间会话超时。
 * @return 无返回值。
 */
void UdsServer_Task(void)
{
	// 1. 读取当前 Tick 并推进 SecurityAccess 计时状态；
  UdsServer_UpdateSecurityDelay(HAL_GetTick());
  /* 收到 0x31 的第一轮只建立擦除事务；协议栈下一轮才提交首个 0x78。
   * 必须等硬件 Tx Complete，再进入可能阻塞数秒的 HAL_FLASHEx_Erase。 */
  if (s_uds.erase_request_active && (UpdateManager_GetState() == UPDATE_STATE_ERASING) &&
      !s_uds.erase_pending_confirmed)
  {
    if (CanIf_ErasePendingResponseComplete())
    {
      s_uds.erase_pending_confirmed = true;
    }
    else if (UdsServer_TimeReached(HAL_GetTick(), s_uds.erase_pending_deadline_ms))
    {
      (void)UpdateManager_AbortUnstartedErase();
    }
  }
  if ((UpdateManager_GetState() != UPDATE_STATE_ERASING) || s_uds.erase_pending_confirmed)
  {
    /* 每次主循环最多擦一个物理扇区；等待首帧确认时不会触及 Flash。 */
    UpdateManager_Task();
  }

  //3. 检查 Server 存在、升级忙且当前不在默认会话；
  /* 阶段6修正：只有后台擦除允许延长S3；接收、待校验和待提交阶段必须能正常超时。 */
  if ((s_uds.server != NULL) && (UpdateManager_GetState() == UPDATE_STATE_ERASING) &&
      (s_uds.server->sessionType != UDS_LEV_DS_DS))
  {
	  //4. 条件满足时刷新 S3 截止时间，避免长擦除期间会话超时。
    /* 长擦除期间没有新 Tester 请求，主动延长 S3，避免正在发 0x78 时退出会话。 */
    s_uds.server->s3_session_timeout_timer = HAL_GetTick() + s_uds.server->s3_ms;
  }
}

/**
 * @brief iso14229 事件统一路由入口。
 * @Pro 固定的iso14229库通过一个回调报告会话、复位、DID、安全、例程和下载事件。本函数是第三方协议
 * 核心与项目业务的唯一边界：先把有效业务请求计入S3活动，再按event分派到专用处理函数；会话超时时
 * 统一上锁并中止传输，计划复位事件才调用系统复位，未知服务返回明确NRC。
 * 1. 对非默认会话中的有效业务事件刷新 S3 会话计时；
 * 2. 按事件类型把会话、复位、DID、安全、例程和下载请求分派给专用处理函数；
 * 3. 会话超时时恢复默认会话、重新上锁并清除传输及擦除上下文；
 * 4. 收到计划复位事件时调用发送确认处理函数；
 * 5. 协议错误事件保持 Server 运行，未知事件返回 ServiceNotSupported。
 * @param server 当前 UDS Server。
 * @param event 事件类型。
 * @param arg 事件专用参数。
 * @return 肯定响应或具体 NRC。
 */
UDSErr_t UdsServer_HandleEvent(UDSServer_t *server,
                               UDSEvent_t event,
                               void *arg)
{
  if ((server != NULL) && (server->sessionType != UDS_LEV_DS_DS) &&
      (event != UDS_EVT_SessionTimeout) && (event != UDS_EVT_Err))
  {
    /* iso14229 仅在 0x10/0x3E 内部刷新 S3；业务请求也应视为诊断活动。 */
    server->s3_session_timeout_timer = HAL_GetTick() + server->s3_ms;
  }

  switch (event)
  {
    case UDS_EVT_DiagSessCtrl:
      return UdsServer_OnSessionControl(server, (UDSDiagSessCtrlArgs_t *)arg);
    case UDS_EVT_EcuReset:
      return UdsServer_OnEcuReset(server, (UDSECUResetArgs_t *)arg);
    case UDS_EVT_ReadDataByIdent:
      return UdsServer_OnReadDataByIdentifier(server, (UDSRDBIArgs_t *)arg);
    case UDS_EVT_SecAccessRequestSeed:
      return UdsServer_OnSecuritySeed(server, (UDSSecAccessRequestSeedArgs_t *)arg);
    case UDS_EVT_SecAccessValidateKey:
      return UdsServer_OnSecurityKey(server, (UDSSecAccessValidateKeyArgs_t *)arg);
    case UDS_EVT_RoutineCtrl:
      return UdsServer_OnRoutineControl(server, (UDSRoutineCtrlArgs_t *)arg);
    case UDS_EVT_RequestDownload:
      return UdsServer_OnRequestDownload(server, (UDSRequestDownloadArgs_t *)arg);
    case UDS_EVT_TransferData:
      return UdsServer_OnTransferData(server, (UDSTransferDataArgs_t *)arg);
    case UDS_EVT_RequestTransferExit:
      return UdsServer_OnRequestTransferExit(server, (UDSRequestTransferExitArgs_t *)arg);

    case UDS_EVT_SessionTimeout:
      server->sessionType = UDS_LEV_DS_DS;
      server->securityLevel = 0U;
      server->xferIsActive = false;
      s_uds.active_seed = 0U;
      s_uds.erase_request_active = false;
      s_uds.erase_pending_confirmed = false;
      UpdateManager_Abort();
      return UDS_OK;

    case UDS_EVT_DoScheduledReset:
      /* 阶段4追加：原@Pro保留为阶段3说明。延迟到期后仍须核对本次硬件Tx完成。 */
      UdsServer_ProcessReset(server);
      return UDS_OK;

    case UDS_EVT_Err:
      return UDS_OK;

    default:
      return UDS_NRC_ServiceNotSupported;
  }
}

/**
 * @brief 根据开发级固定算法计算 SecurityAccess key。
 * @Pro PC端联调和ECU端必须共享一个确定算法才能验证0x27完整交互。本函数对seed异或固定常量、循环
 * 左移7位并加第二常量，保证实现简单且容易在测试工具中复现；算法和常量都可从固件逆向得到，因此
 * 只用于开发级功能验证，不能作为量产ECU安全边界。
 * 1. 将输入 seed 与开发阶段固定常量进行异或；
 * 2. 对混合值执行 32 位循环左移 7 位；
 * 3. 加上第二个固定常量并返回开发级 key。
 * @param seed ECU seed。
 * @return 开发级 key。
 * @warning 仅用于功能联调，无法抵抗逆向、重放或密钥提取。
 */
uint32_t UdsServer_CalculateDevelopmentKey(uint32_t seed)
{
  uint32_t mixed = seed ^ 0xC3A5F17DUL; /**< seed 与第一固定常量异或后的中间值。 */

  /* `(x << 7) | (x >> 25)` 是 32 位循环左移 7 位，不会丢失高位。 */
  mixed = (mixed << 7U) | (mixed >> 25U);
  return mixed + 0x13579BDFUL;
}
