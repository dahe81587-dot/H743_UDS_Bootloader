#include "update_manager.h"

#include <string.h>

#include "boot_contract.h"
#include "flash_if.h"
#include "image_manager.h"
#include "image_format.h"

/** 擦除流程最后一步的逻辑序号；0..13 为 APP，14 为元数据。 */
#define UPDATE_ERASE_STEP_COUNT (FLASH_IF_APP_SECTOR_COUNT + 1U)

/** 下载过程中唯一的可变上下文；Bootloader 不使用动态内存。 */
typedef struct
{
  update_status_t status; /**< 对外可读状态。 */
  uint32_t erase_step;    /**< 下一个待擦除逻辑步骤。 */
  uint32_t next_address;  /**< 下一个非首块 Flash Word 的写入地址。 */
  uint32_t expected_crc32;/**< 最近验证通过的 Tester CRC。 */
  size_t first_count;     /**< first_flash_word 已填充字节数。 */
  size_t program_count;   /**< program_buffer 已填充字节数。 */
  uint8_t first_flash_word[FLASH_IF_FLASH_WORD_SIZE_BYTES]; /**< 延迟提交首块。 */
  uint8_t program_buffer[FLASH_IF_FLASH_WORD_SIZE_BYTES];   /**< 普通写入拼包缓冲。 */
} update_context_t;

/** 全局单实例下载上下文。 */
static update_context_t s_update;

/**
 * @brief 记录一次失败并把状态切换到不可继续的 ERROR。
 * @Pro 下载过程发生长度、CRC或Flash错误后不能继续沿用原上下文，否则后续0x36/0x37可能把不完整镜像
 * 提交。本函数集中保存具体结果和最近HAL Flash错误，并把状态锁定到ERROR；原样返回result让调用者
 * 可以一行完成状态更新和错误传播，且所有失败路径具有一致行为。
 * 1. 在覆盖当前状态前保存失败发生时的阶段、结果、HAL 错误和升级计数；
 * 2. 使用饱和方式递增累计失败次数，达到 UINT32_MAX 后不回绕；
 * 3. 更新当前 last_result 和 flash_hal_error；
 * 4. 把升级状态锁定为 ERROR，阻止后续数据继续进入旧上下文；
 * 5. 原样返回 result，供调用者直接向上层传播同一错误。
 * @param result 需要保存的具体错误。
 * @return 原样返回 result，便于调用者直接 `return`。
 * @note 阶段5在切换ERROR前另存失败发生状态、结果、HAL错误和升级计数；下一轮擦除仍保留该历史。
 */
static update_result_t UpdateManager_Fail(update_result_t result)
{
  s_update.status.last_failure_state = s_update.status.state;
  s_update.status.last_failure_result = result;
  s_update.status.last_failure_flash_hal_error =
      (result == UPDATE_RESULT_FLASH_ERROR) ? FlashIf_GetLastHalError() : 0U;
  s_update.status.last_failure_update_counter = s_update.status.update_counter;
  if (s_update.status.failure_counter != UINT32_MAX)
  {
    /* 诊断计数采用饱和而不是回绕，避免长期运行后把大量失败显示成0。 */
    ++s_update.status.failure_counter;
  }
  s_update.status.last_result = result;
  s_update.status.flash_hal_error = s_update.status.last_failure_flash_hal_error;
  s_update.status.state = UPDATE_STATE_ERROR;
  return result;
}

/**
 * @brief 把普通拼包缓冲补 0xFF 后写入一个 Flash Word。
 * @Pro UDS块长度可以任意分割，而H743 Flash只能按32字节编程。本函数把已收集的有效字节尾部填成擦除
 * 值0xFF，调用受限Flash接口写入并读回校验，然后推进下一地址并重置缓冲；若缓冲为空则直接成功，
 * 使整32字节块和传输结束时的不足32字节尾块都走同一安全路径。
 * 1. 检查普通拼包缓冲是否为空，空缓冲直接返回成功；
 * 2. 用擦除值 0xFF 填充有效数据之后的剩余字节；
 * 3. 把完整 32 字节写入 next_address，失败时统一记录 Flash 错误；
 * 4. 写入成功后把 next_address 推进一个 Flash Word；
 * 5. 清零有效计数并把缓冲恢复为 0xFF，准备接收下一批数据。
 * @return UPDATE_RESULT_OK 或 UPDATE_RESULT_FLASH_ERROR。
 * @note 最后一块不足 32 字节时填充擦除值 0xFF，但 CRC 只计算有效镜像长度。
 */
static update_result_t UpdateManager_FlushProgramBuffer(void)
{
  if (s_update.program_count == 0U)
  {
    return UPDATE_RESULT_OK;
  }

  memset(&s_update.program_buffer[s_update.program_count],
         0xFF,
         sizeof(s_update.program_buffer) - s_update.program_count);

  if (FlashIf_ProgramAppFlashWord(s_update.next_address,
                                  s_update.program_buffer) != FLASH_IF_OK)
  {
    return UpdateManager_Fail(UPDATE_RESULT_FLASH_ERROR);
  }

  s_update.next_address += FLASH_IF_FLASH_WORD_SIZE_BYTES;
  s_update.program_count = 0U;
  memset(s_update.program_buffer, 0xFF, sizeof(s_update.program_buffer));
  return UPDATE_RESULT_OK;
}

/**
 * @brief 初始化下载状态机并保留已有升级计数。
 * @Pro 每次Boot启动都需要清除上一次运行留下的RAM传输状态，同时让新镜像的update_counter基于已提交
 * 元数据递增。本函数先读取并验证旧元数据，计算带溢出保护的下一计数，再清空完整上下文、设置IDLE
 * 和默认0xFF缓冲；即使旧元数据无效，也能从确定的计数1开始。
 * 1. 以 1 作为旧元数据不可用时的默认下一升级计数；
 * 2. 读取并验证当前元数据，存在合法非擦除计数时执行加一；
 * 3. 计数发生 32 位回绕时饱和到 0xFFFFFFFE；
 * 4. 清空整个下载上下文并建立 IDLE、OK 和下一计数；
 * 5. 把首块和普通拼包缓冲初始化为 Flash 擦除值 0xFF。
 * @return 无返回值。
 */
void UpdateManager_Init(void)
{
  image_metadata_t metadata;     /**< 启动时读取的上一版有效镜像元数据。 */
  uint32_t next_counter = 1U;   /**< 本次提交将使用的单调升级计数。 */

  /* 擦除开始前读取旧计数；元数据扇区擦除后只能依靠 RAM 保留该值。 */
  if ((ImageManager_ReadMetadata(&metadata) == IMAGE_MANAGER_OK) &&
      (ImageManager_ValidateMetadata(&metadata) == IMAGE_MANAGER_OK) &&
      (metadata.update_counter != 0xFFFFFFFFUL))
  {
    next_counter = metadata.update_counter + 1U;
    if (next_counter == 0U)
    {
      /* 计数溢出时饱和到最大非擦除值，避免回到 0。 */
      next_counter = 0xFFFFFFFEUL;
    }
  }

  memset(&s_update, 0, sizeof(s_update));
  s_update.status.state = UPDATE_STATE_IDLE;
  s_update.status.last_result = UPDATE_RESULT_OK;
  s_update.status.update_counter = next_counter;
  memset(s_update.first_flash_word, 0xFF, sizeof(s_update.first_flash_word));
  memset(s_update.program_buffer, 0xFF, sizeof(s_update.program_buffer));
}

/**
 * @brief 启动 APP 与元数据区域的逐扇区擦除。
 * @Pro 完整单槽更新必须先让旧APP入口和旧元数据失效，但一次擦除全部扇区会长期阻塞UDS。本函数只
 * 重置传输上下文、保留已计算的升级计数并把状态置为ERASING，真正的15个擦除步骤留给周期Task执行，
 * 因而调用者立即得到PENDING并可持续发送0x78。
 * 1. 暂存当前升级计数及最近一次失败的全部诊断字段；
 * 2. 清空活动下载上下文，移除旧擦除、接收和校验进度；
 * 3. 进入 ERASING 状态，并把当前结果设为 PENDING；
 * 4. 恢复升级计数和最近失败历史，使新事务不抹除故障证据；
 * 5. 把两个数据缓冲恢复为 0xFF，并返回 PENDING 交由周期任务继续。
 * @return UPDATE_RESULT_PENDING；实际擦除由 UpdateManager_Task() 推进。
 */
update_result_t UpdateManager_StartErase(void)
{
  const uint32_t retained_counter = s_update.status.update_counter;
  const update_state_t retained_failure_state = s_update.status.last_failure_state;
  const update_result_t retained_failure_result = s_update.status.last_failure_result;
  const uint32_t retained_failure_hal_error = s_update.status.last_failure_flash_hal_error;
  const uint32_t retained_failure_counter = s_update.status.failure_counter;
  const uint32_t retained_failure_update_counter = s_update.status.last_failure_update_counter;

  memset(&s_update, 0, sizeof(s_update));
  s_update.status.state = UPDATE_STATE_ERASING;
  s_update.status.last_result = UPDATE_RESULT_PENDING;
  s_update.status.update_counter = retained_counter;
  s_update.status.last_failure_state = retained_failure_state;
  s_update.status.last_failure_result = retained_failure_result;
  s_update.status.last_failure_flash_hal_error = retained_failure_hal_error;
  s_update.status.failure_counter = retained_failure_counter;
  s_update.status.last_failure_update_counter = retained_failure_update_counter;
  memset(s_update.first_flash_word, 0xFF, sizeof(s_update.first_flash_word));
  memset(s_update.program_buffer, 0xFF, sizeof(s_update.program_buffer));
  return UPDATE_RESULT_PENDING;
}

/**
 * @brief 推进一个异步擦除步骤。
 * 1. 执行异步擦除任务，每一次循环执行一步，一步擦除一个物理扇区，前14步擦除APP，最后异步擦除metadata
 * @Pro 该函数把长擦除流程拆成“每次主循环一个物理扇区”：前14步擦除APP逻辑扇区，最后一步擦除独立
 * 元数据扇区。每步检查底层结果，失败立即进入ERROR；全部完成后才进入ERASED，保证0x34只能在整个
 * 目标区域都处于已知擦除状态时开始。
 * 1. 检查状态是否为 ERASING，其他阶段立即返回；
 * 2. erase_step 小于 14 时擦除对应 APP 逻辑扇区，否则擦除独立元数据扇区；
 * 3. 底层失败时记录 Flash 错误并进入 ERROR；
 * 4. 成功后递增 erase_step；
 * 5. 完成全部 15 步后切换为 ERASED、记录 OK 并清除当前 HAL 错误。
 * @return 无返回值。
 * @note 每次只擦一个扇区，使 UDS 层有机会周期发送 NRC 0x78 并喂看门狗。
 */
void UpdateManager_Task(void)
{
  flash_if_result_t flash_result; /**< 本轮唯一物理扇区擦除的底层结果。 */

  if (s_update.status.state != UPDATE_STATE_ERASING)
  {
    return;
  }

  if (s_update.erase_step < FLASH_IF_APP_SECTOR_COUNT)
  {
    flash_result = FlashIf_EraseAppSector(s_update.erase_step);
  }
  else
  {
    flash_result = FlashIf_EraseMetadataSector();
  }

  if (flash_result != FLASH_IF_OK)
  {
    (void)UpdateManager_Fail(UPDATE_RESULT_FLASH_ERROR);
    return;
  }

  ++s_update.erase_step;
  if (s_update.erase_step >= UPDATE_ERASE_STEP_COUNT)
  {
    s_update.status.state = UPDATE_STATE_ERASED;
    s_update.status.last_result = UPDATE_RESULT_OK;
    s_update.status.flash_hal_error = 0U;
  }
}

/**
 * @brief 首个 NRC 0x78 未成功发送时停止尚未开始的擦除。
 * @Pro CAN 发送失败不允许继续擦除 APP；仅 erase_step 为零时可确认没有 Flash 副作用。
 * 记录明确的传输失败和 ERROR 状态，后续可重新发起完整 0x31 事务。
 * @return 已中止返回 true；不满足未开始擦除条件返回 false。
 */
bool UpdateManager_AbortUnstartedErase(void)
{
  if ((s_update.status.state != UPDATE_STATE_ERASING) || (s_update.erase_step != 0U))
  {
    return false;
  }
  (void)UpdateManager_Fail(UPDATE_RESULT_TRANSPORT_ERROR);
  return true;
}

/**
 * @brief 建立只允许从 APP 首地址开始的顺序下载上下文。
 * @Pro 基础版不支持局部更新或任意地址写入，因此RequestDownload必须从APP基地址覆盖完整镜像。本函数
 * 要求前置擦除已经完成，拒绝小于首Flash Word、超过槽容量或不是APP首地址的请求，然后重置接收计数、
 * 写地址和两个拼包缓冲，为严格顺序的0x36传输建立干净上下文。
 * 1. 要求全部扇区擦除完成，其他状态返回 INVALID_STATE；
 * 2. 检查下载地址必须等于 APP 基址，长度覆盖至少一个 Flash Word 且不超过槽容量；
 * 3. 保存下载地址、总长度并清除接收进度、CRC 和当前 Flash 错误；
 * 4. 切换为 DOWNLOADING，并把下一物理写地址放在延迟首块之后；
 * 5. 清零两个拼包计数并以 0xFF 初始化缓冲，返回 OK。
 * @param address Tester 申请的下载地址。
 * @param size Tester 申请的镜像长度。
 * @return UPDATE_RESULT_OK 或范围/状态错误。
 */
update_result_t UpdateManager_BeginDownload(uint32_t address, size_t size)
{
  if (s_update.status.state != UPDATE_STATE_ERASED)
  {
    return UPDATE_RESULT_INVALID_STATE;
  }

  /* 基础版只接受完整 APP 镜像，不接受任意 APP 子区间写入。 */
  if ((address != APP_FLASH_BASE_ADDRESS) ||
      (size < FLASH_IF_FLASH_WORD_SIZE_BYTES) ||
      (size > APP_FLASH_SIZE_BYTES))
  {
    return UPDATE_RESULT_RANGE_ERROR;
  }

  s_update.status.download_address = address;
  s_update.status.total_size = (uint32_t)size;
  s_update.status.received_size = 0U;
  s_update.status.calculated_crc32 = 0U;
  s_update.status.flash_hal_error = 0U;
  s_update.status.last_result = UPDATE_RESULT_OK;
  s_update.status.state = UPDATE_STATE_DOWNLOADING;
  s_update.next_address = APP_FLASH_BASE_ADDRESS + FLASH_IF_FLASH_WORD_SIZE_BYTES;
  s_update.first_count = 0U;
  s_update.program_count = 0U;
  memset(s_update.first_flash_word, 0xFF, sizeof(s_update.first_flash_word));
  memset(s_update.program_buffer, 0xFF, sizeof(s_update.program_buffer));
  return UPDATE_RESULT_OK;
}

/**
 * @brief 接收一块数据，先缓存首 32 字节，再拼成 Flash Word 顺序写入。
 * @Pro 单槽可恢复的关键是下载未校验前不能出现可启动向量。本函数先检查参数、状态和剩余总长度，前
 * 32字节只保存在first_flash_word中；后续数据跨UDS块边界填充program_buffer，满32字节才顺序写Flash。
 * 全部有效字节收到后只进入READY，不在此处提交首块，因而断电或错误CRC都不会形成可启动APP。
 * 1. 检查数据指针、非零长度和当前 DOWNLOADING 状态；
 * 2. 计算声明总长度中的剩余容量，超长块进入 ERROR；
 * 3. 先把输入数据填入 RAM 中的 first_flash_word，始终不写 APP 向量；
 * 4. 剩余数据按跨 UDS 块边界方式填入普通 32 字节拼包缓冲；
 * 5. 普通缓冲填满时立即顺序写入 Flash，失败则终止本次传输；
 * 6. 累计实际接收长度，达到声明总长时只切换为 READY；
 * 7. 保存本次 OK 结果并返回，最终首块仍等待 CRC 验证后提交。
 * @param data 本块数据地址。
 * @param length 本块字节数。
 * @return UPDATE_RESULT_OK 或详细错误。
 */
update_result_t UpdateManager_Write(const uint8_t *data, size_t length)
{
  size_t input_offset = 0U; /**< 当前 UDS 数据块中已经消费的字节数。 */
  size_t remaining_total;  /**< 声明镜像长度中尚可接收的有效字节数。 */

  if ((data == NULL) || (length == 0U))
  {
    return UPDATE_RESULT_INVALID_ARG;
  }

  if (s_update.status.state != UPDATE_STATE_DOWNLOADING)
  {
    return UPDATE_RESULT_INVALID_STATE;
  }

  remaining_total = (size_t)s_update.status.total_size -
                    (size_t)s_update.status.received_size;
  if (length > remaining_total)
  {
    return UpdateManager_Fail(UPDATE_RESULT_LENGTH_ERROR);
  }

  while (input_offset < length)
  {
    size_t copy_length; /**< 本轮向首块或普通拼包缓冲复制的字节数。 */

    if (s_update.first_count < sizeof(s_update.first_flash_word))
    {
      copy_length = sizeof(s_update.first_flash_word) - s_update.first_count;
      if (copy_length > (length - input_offset))
      {
        copy_length = length - input_offset;
      }

      memcpy(&s_update.first_flash_word[s_update.first_count],
             &data[input_offset],
             copy_length);
      s_update.first_count += copy_length;
      input_offset += copy_length;
      continue;
    }

    copy_length = sizeof(s_update.program_buffer) - s_update.program_count;
    if (copy_length > (length - input_offset))
    {
      copy_length = length - input_offset;
    }

    memcpy(&s_update.program_buffer[s_update.program_count],
           &data[input_offset],
           copy_length);
    s_update.program_count += copy_length;
    input_offset += copy_length;

    if (s_update.program_count == sizeof(s_update.program_buffer))
    {
      if (UpdateManager_FlushProgramBuffer() != UPDATE_RESULT_OK)
      {
        return UPDATE_RESULT_FLASH_ERROR;
      }
    }
  }

  s_update.status.received_size += (uint32_t)length;
  if (s_update.status.received_size == s_update.status.total_size)
  {
    s_update.status.state = UPDATE_STATE_READY;
  }

  s_update.status.last_result = UPDATE_RESULT_OK;
  return UPDATE_RESULT_OK;
}

/**
 * @brief 刷新尾块并计算“RAM 首块 + Flash 尾部”的整镜像 CRC。
 * @Pro 收齐数据后，最后一个非首块缓冲可能不足32字节，必须先补0xFF并写入Flash，再按真实镜像长度
 * 计算CRC。本函数只允许READY或重复验证的VERIFIED状态，组合RAM首块和Flash尾部得到完整CRC，与
 * Tester期望值比较；不一致时进入ERROR，一致时保存期望值并进入VERIFIED。
 * 1. 只接受 READY 或已经 VERIFIED 的重复验证状态；
 * 2. 首次验证时先把不足 32 字节的尾块补 0xFF 并写入 Flash；
 * 3. 组合 RAM 首块与 Flash 尾部计算完整镜像 CRC；
 * 4. 保存 ECU 实际计算值，并与 Tester 期望值比较；
 * 5. 不一致时记录 CRC_ERROR 并进入 ERROR；
 * 6. 一致时保存期望 CRC、切换为 VERIFIED 并返回 OK。
 * @param expected_crc32 Tester 期望 CRC。
 * @return UPDATE_RESULT_OK 或 CRC/状态/Flash 错误。
 */
update_result_t UpdateManager_Verify(uint32_t expected_crc32)
{
  uint32_t calculated_crc; /**< ECU 对“RAM 首块 + Flash 尾部”计算的完整镜像 CRC。 */

  if ((s_update.status.state != UPDATE_STATE_READY) &&
      (s_update.status.state != UPDATE_STATE_VERIFIED))
  {
    return UPDATE_RESULT_INVALID_STATE;
  }

  if ((s_update.status.state == UPDATE_STATE_READY) &&
      (UpdateManager_FlushProgramBuffer() != UPDATE_RESULT_OK))
  {
    return UPDATE_RESULT_FLASH_ERROR;
  }

  if (ImageManager_CalculatePendingImageCrc(
          s_update.first_flash_word,
          s_update.status.total_size,
          &calculated_crc) != IMAGE_MANAGER_OK)
  {
    return UpdateManager_Fail(UPDATE_RESULT_FLASH_ERROR);
  }

  s_update.status.calculated_crc32 = calculated_crc;
  if (calculated_crc != expected_crc32)
  {
    return UpdateManager_Fail(UPDATE_RESULT_CRC_ERROR);
  }

  s_update.expected_crc32 = expected_crc32;
  s_update.status.state = UPDATE_STATE_VERIFIED;
  s_update.status.last_result = UPDATE_RESULT_OK;
  return UPDATE_RESULT_OK;
}

/**
 * @brief 验证并执行“元数据先写、APP 首块后写”的最终提交。
 * @Pro 0x37可能直接携带CRC，也可能依赖之前FF01的验证结果。本函数根据crc_is_provided决定立即验证
 * 还是要求状态已经VERIFIED，然后调用ImageManager检查向量、写元数据并最后写首块；它把向量错误和
 * Flash错误分别记录，只有全部成功才进入COMMITTED，使提交动作成为不可绕过的单一出口。
 * 1. 若 0x37 携带 CRC，则立即调用 Verify，并在验证失败时原样返回；
 * 2. 未携带 CRC 时要求此前 FF01 已把状态推进到 VERIFIED；
 * 3. 调用 ImageManager_Commit 校验向量，并按“元数据先、首块后”完成提交；
 * 4. 把向量非法单独记录为 VECTOR_ERROR，其他提交失败记录为 FLASH_ERROR；
 * 5. 成功时切换为 COMMITTED、保存 OK 并返回。
 * @param expected_crc32 本次提供的 CRC。
 * @param crc_is_provided 是否携带 CRC。
 * @param app_version APP 版本号。
 * @return UPDATE_RESULT_OK 或详细错误。
 */
update_result_t UpdateManager_Finish(uint32_t expected_crc32,
                                     bool crc_is_provided,
                                     uint32_t app_version)
{
  image_manager_result_t image_result; /**< ImageManager 最终向量检查与 Flash 提交结果。 */

  if (crc_is_provided)
  {
    update_result_t verify_result = UpdateManager_Verify(expected_crc32);
    if (verify_result != UPDATE_RESULT_OK)
    {
      return verify_result;
    }
  }
  else if (s_update.status.state != UPDATE_STATE_VERIFIED)
  {
    return UPDATE_RESULT_INVALID_STATE;
  }

  image_result = ImageManager_Commit(s_update.status.total_size,
                                     s_update.expected_crc32,
                                     app_version,
                                     s_update.status.update_counter,
                                     s_update.first_flash_word);
  if (image_result == IMAGE_MANAGER_VECTOR_INVALID)
  {
    return UpdateManager_Fail(UPDATE_RESULT_VECTOR_ERROR);
  }
  if (image_result != IMAGE_MANAGER_OK)
  {
    return UpdateManager_Fail(UPDATE_RESULT_FLASH_ERROR);
  }

  s_update.status.state = UPDATE_STATE_COMMITTED;
  s_update.status.last_result = UPDATE_RESULT_OK;
  return UPDATE_RESULT_OK;
}

/**
 * @brief 中止下载并保持 APP 不可启动。
 * @Pro 离开编程会话或S3超时时，未完成传输不能继续保留为可恢复的活跃上下文。本函数把DOWNLOADING、
 * READY或VERIFIED统一转为ERROR并记录顺序错误；由于首Flash Word尚未提交，已经写入的尾部数据即使
 * 保留在Flash中也没有合法启动向量，复位后BootManager会拒绝启动。
 * 1. 检查当前是否处在 DOWNLOADING、READY 或 VERIFIED 活动传输阶段；
 * 2. 活动阶段统一调用失败记录函数，以 INVALID_STATE 结束事务；
 * 3. IDLE、ERASING、ERASED、COMMITTED 或 ERROR 状态保持不变。
 * @return 无返回值。
 */
void UpdateManager_Abort(void)
{
  if ((s_update.status.state == UPDATE_STATE_DOWNLOADING) ||
      (s_update.status.state == UPDATE_STATE_READY) ||
      (s_update.status.state == UPDATE_STATE_VERIFIED))
  {
    (void)UpdateManager_Fail(UPDATE_RESULT_INVALID_STATE);
  }
}

/**
 * @brief 判断当前是否有不能被复位/跳转打断的升级上下文。
 * @Pro ECUReset和启动决策需要知道当前操作是否处于擦除、接收、待校验或待提交阶段。本函数把这些
 * 中间状态统一归类为busy，而IDLE、ERASED、COMMITTED和ERROR不属于正在进行的传输，避免调用者重复
 * 复制状态枚举判断并漏掉关键阶段。
 * 1. 读取当前更新状态；
 * 2. 判断是否属于 ERASING、DOWNLOADING、READY 或 VERIFIED；
 * 3. 属于任一不可打断中间状态时返回 true，否则返回 false。
 * @return true 表示擦除、下载、待校验或待提交中。
 */
bool UpdateManager_IsBusy(void)
{
  return (s_update.status.state == UPDATE_STATE_ERASING) ||
         (s_update.status.state == UPDATE_STATE_DOWNLOADING) ||
         (s_update.status.state == UPDATE_STATE_READY) ||
         (s_update.status.state == UPDATE_STATE_VERIFIED);
}

/**
 * @brief 获取当前下载状态。
 * @Pro UDS例程需要快速判断异步擦除是否继续返回0x78，其他模块也需要只读观察状态。本函数只返回枚举
 * 快照，不暴露内部上下文地址，使状态迁移仍只能通过UpdateManager规定的接口发生。
 * 1. 读取对外状态子结构中的 state 枚举；
 * 2. 原样返回快照，不触发状态迁移或修改下载缓冲。
 * @return update_state_t 枚举值。
 */
update_state_t UpdateManager_GetState(void)
{
  return s_update.status.state;
}

/**
 * @brief 复制当前状态快照，避免外部直接修改内部状态机。
 * @Pro 升级状态DID需要同时报告阶段、进度、CRC、HAL错误和升级计数。该函数在输出指针有效时一次性
 * 复制对外status子结构，而不暴露首块和编程缓冲等敏感内部数据；调用者得到的是观察快照，无法破坏
 * 下载状态机。
 * 1. 检查调用者输出指针是否有效；
 * 2. 有效时仅复制对外 status 子结构，不暴露首块与拼包缓冲；
 * 3. NULL 输入时不写内存，也不改变内部状态机。
 * @param status 输出结构体；NULL 时不执行任何操作。
 * @return 无返回值。
 */
void UpdateManager_GetStatus(update_status_t *status)
{
  if (status != NULL)
  {
    *status = s_update.status;
  }
}
