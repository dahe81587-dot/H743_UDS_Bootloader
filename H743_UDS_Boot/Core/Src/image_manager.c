#include "image_manager.h"

#include <string.h>

#include "boot_contract.h"
#include "crc32.h"

/** 元数据头 CRC 覆盖 header_crc32 字段之前的 28 字节。 */
#define IMAGE_MANAGER_HEADER_CRC_LENGTH (offsetof(image_metadata_t, header_crc32))

/**
 * @brief 判断 MSP 是否落在 H743 可用 SRAM 且满足 8 字节对齐。
 * @Pro APP 向量表第一个字必须是复位后的主栈指针；若它指向 Flash、外设区或未实现 RAM，跳转后的第一
 * 次入栈就可能触发 Fault。本函数集中维护 H743 可接受的 DTCM、AXI SRAM、D2 SRAM 和 D3 SRAM 范围，
 * 同时检查 ABI 要求的 8 字节对齐，为最终跳转建立最基础的内存安全条件。
 * 1. 分别判断地址是否处于 DTCM、AXI SRAM、D2 SRAM 或 D3 SRAM 范围；
 * 2. 检查主栈地址最低 3 位是否为零，满足 8 字节对齐；
 * 3. 仅在“地址属于任一有效 SRAM 且对齐”时返回 true。
 * @param stack_pointer APP 向量表中的初始 MSP。
 * @return true 表示 MSP 可接受，false 表示地址或对齐非法。
 * @note RAM 顶端地址允许作为“空栈”初值，因此区间上界使用 <=。
 */
static bool ImageManager_IsStackPointerValid(uint32_t stack_pointer)
{
  /*
   * 满递减栈先降低 MSP 再写内存：SRAM 下界不是可用空栈，必须严格大于下界。
   * AXI SRAM 最低 BOOT_REQUEST_SIZE_BYTES 字节属于跨复位请求，不属于 APP 栈；
   * 同样排除共享区末地址，避免第一次压栈覆盖请求。此检查仅证明初始边界，
   * 不能代替 APP 链接脚本的栈容量设计或运行时栈溢出防护。
   */
  const bool in_dtcm = (stack_pointer > 0x20000000UL) &&
                       (stack_pointer <= 0x20020000UL);
  const bool in_axi_sram =
                           (stack_pointer > (BOOT_REQUEST_ADDRESS + BOOT_REQUEST_SIZE_BYTES)) &&
                           (stack_pointer <= 0x24080000UL);
  const bool in_d2_sram = (stack_pointer > 0x30000000UL) &&
                          (stack_pointer <= 0x30048000UL);
  const bool in_d3_sram = (stack_pointer > 0x38000000UL) &&
                          (stack_pointer <= 0x38010000UL);

  return ((stack_pointer & 0x7UL) == 0UL) &&
         (in_dtcm || in_axi_sram || in_d2_sram || in_d3_sram);
}

/**
 * @brief 验证一个位于 RAM 或 Flash 的 APP 首 Flash Word 向量。
 * @Pro 单槽更新会把 APP 首 32 字节延迟到最后写入，因此校验对象既可能来自 RAM 暂存块，也可能来自
 * 已提交 Flash。本函数用 memcpy 安全提取 MSP 和 Reset_Handler，检查 MSP、Thumb 位以及复位入口是否
 * 落在本镜像有效长度内，防止把损坏向量或跳向 Boot/任意地址的镜像标记为可启动。
 * 1. 检查首块指针和镜像长度边界，非法输入立即拒绝；
 * 2. 用 memcpy 从首块安全提取初始 MSP 与 Reset_Handler，并清除入口地址的 Thumb 位；
 * 3. 调用栈指针检查，确认 MSP 位于有效 SRAM 且满足对齐；
 * 4. 检查 Reset_Handler 最低位为 1，满足 Cortex-M Thumb 入口要求；
 * 5. 确认实际入口地址落在 APP 基址至 image_size 定义的有效镜像范围内。
 * @param first_flash_word 至少包含初始 MSP 和 Reset_Handler 的 32 字节。
 * @param image_size 镜像有效长度，用于限制 Reset_Handler 目标范围。
 * @return true 表示两个向量均合法。
 */
static bool ImageManager_IsVectorValid(
    const uint8_t first_flash_word[FLASH_IF_FLASH_WORD_SIZE_BYTES],
    size_t image_size)
{
  uint32_t initial_stack_pointer; /**< APP 向量表第一个字：复位后的主栈指针。 */
  uint32_t reset_handler;         /**< APP 向量表第二个字：包含 Thumb 位的复位入口。 */
  uint32_t reset_address;         /**< 清除 Thumb 位后用于范围比较的实际入口地址。 */

  if ((first_flash_word == NULL) ||
      (image_size < FLASH_IF_FLASH_WORD_SIZE_BYTES) ||
      (image_size > APP_FLASH_SIZE_BYTES))
  {
    return false;
  }

  /* memcpy 避免把可能未按 4 字节对齐的 uint8_t 缓冲强转成 uint32_t 指针。 */
  memcpy(&initial_stack_pointer, &first_flash_word[0], sizeof(initial_stack_pointer));
  memcpy(&reset_handler, &first_flash_word[sizeof(uint32_t)], sizeof(reset_handler));
  reset_address = reset_handler & ~1UL;

  if (!ImageManager_IsStackPointerValid(initial_stack_pointer))
  {
    return false;
  }

  /* Cortex-M 函数入口必须设置 Thumb bit，也就是地址最低位必须为 1。 */
  if ((reset_handler & 1UL) == 0UL)
  {
    return false;
  }

  return (reset_address >= APP_FLASH_BASE_ADDRESS) &&
         ((size_t)(reset_address - APP_FLASH_BASE_ADDRESS) < image_size);
}

/**
 * @brief 从固定元数据地址读取结构体快照。
 * @Pro 镜像大小、CRC、版本和有效标志集中保存在独立元数据扇区，启动判断和诊断查询都需要读取同一份
 * 信息。本函数先使对应 Cache 视图失效，再一次性复制到普通 RAM，避免调用者直接反复访问可被 Cache
 * 影响的 Flash 地址，并统一处理空输出参数。
 * 1. 检查元数据输出指针，NULL 时返回参数错误；
 * 2. 同步固定元数据 Flash 区域的 Cache 视图；
 * 3. 把完整元数据复制到普通 RAM，并返回读取成功。
 * @param metadata 输出缓冲区。
 * @return IMAGE_MANAGER_OK 或参数错误。
 */
image_manager_result_t ImageManager_ReadMetadata(image_metadata_t *metadata)
{
  if (metadata == NULL)
  {
    return IMAGE_MANAGER_INVALID_ARGUMENT;
  }

  FlashIf_SynchronizeRead(IMAGE_METADATA_ADDRESS, sizeof(*metadata));
  memcpy(metadata, (const void *)IMAGE_METADATA_ADDRESS, sizeof(*metadata));
  return IMAGE_MANAGER_OK;
}

/**
 * @brief 验证元数据固定字段、镜像长度和头 CRC。
 * @Pro 元数据存在并不代表它有效，擦除态 0xFF、旧格式或掉电中断后的半写入结构都必须被拒绝。本函数
 * 依次检查 magic、格式版本、最终有效标志、镜像长度边界和元数据头 CRC，只有结构与当前Bootloader
 * 合同完全一致时才允许继续读取向量或计算整镜像 CRC。
 * 1. 检查输入指针，NULL 时返回参数错误；
 * 2. 联合校验 magic、格式版本、有效标志及镜像长度上下界；
 * 3. 对 header_crc32 之前的固定头部重新计算 CRC；
 * 4. 比较计算值与保存值，不一致时拒绝元数据；
 * 5. 所有结构合同均通过后返回 IMAGE_MANAGER_OK。
 * @param metadata 待验证元数据。
 * @return IMAGE_MANAGER_OK 或 IMAGE_MANAGER_METADATA_INVALID。
 */
image_manager_result_t ImageManager_ValidateMetadata(const image_metadata_t *metadata)
{
  uint32_t header_crc;

  if (metadata == NULL)
  {
    return IMAGE_MANAGER_INVALID_ARGUMENT;
  }

  if ((metadata->magic != IMAGE_METADATA_MAGIC) ||
      (metadata->format_version != IMAGE_METADATA_FORMAT_VERSION) ||
      (metadata->valid_marker != IMAGE_METADATA_VALID_MARKER) ||
      (metadata->image_size < FLASH_IF_FLASH_WORD_SIZE_BYTES) ||
      (metadata->image_size > APP_FLASH_SIZE_BYTES))
  {
    return IMAGE_MANAGER_METADATA_INVALID;
  }

  header_crc = Crc32_Calculate((const uint8_t *)metadata,
                               IMAGE_MANAGER_HEADER_CRC_LENGTH);
  if (header_crc != metadata->header_crc32)
  {
    return IMAGE_MANAGER_METADATA_INVALID;
  }

  return IMAGE_MANAGER_OK;
}

/**
 * @brief 计算已经完整位于 APP Flash 中的镜像 CRC。
 * @Pro 启动前需要证明当前 Flash 内容与提交时记录的镜像一致，而不能只验证元数据或首向量。本函数
 * 校验长度后同步整个 APP 有效范围的 Cache，再按实际 image_size 计算 CRC；尾部未使用的擦除填充值
 * 不参与计算，使结果与PC端对原始 bin 文件的计算口径一致。
 * 1. 检查输出地址及镜像长度是否处于 APP 允许范围；
 * 2. 同步 APP 有效字节范围的 Cache 视图；
 * 3. 直接对 Flash 中 image_size 个字节计算 CRC 并写入输出参数；
 * 4. 返回 IMAGE_MANAGER_OK 表示计算完成。
 * @param image_size 镜像有效字节数。
 * @param calculated_crc 输出 CRC32。
 * @return IMAGE_MANAGER_OK 或参数错误。
 */
image_manager_result_t ImageManager_CalculateApplicationCrc(
    size_t image_size,
    uint32_t *calculated_crc)
{
  if ((calculated_crc == NULL) ||
      (image_size < FLASH_IF_FLASH_WORD_SIZE_BYTES) ||
      (image_size > APP_FLASH_SIZE_BYTES))
  {
    return IMAGE_MANAGER_INVALID_ARGUMENT;
  }

  FlashIf_SynchronizeRead(APP_FLASH_BASE_ADDRESS, image_size);
  *calculated_crc = Crc32_Calculate((const uint8_t *)APP_FLASH_BASE_ADDRESS,
                                    image_size);
  return IMAGE_MANAGER_OK;
}

/**
 * @brief 计算尚未提交首 Flash Word 的待提交镜像 CRC。
 * @Pro 在掉电安全流程中，APP 首块仍保留在 RAM，而其余镜像已经写入 Flash，普通连续地址 CRC 无法直接
 * 使用。本函数先对 RAM 中前32字节累加CRC，再继续累加 Flash 尾部，得到与完整 bin 完全一致的结果；
 * 校验通过之前仍不写首块，因此损坏或不完整镜像保持不可启动。
 * 1. 检查首块、CRC 输出指针和完整镜像长度；
 * 2. 计算首 Flash Word 之后仍位于 Flash 的尾部长度，并同步对应 Cache；
 * 3. 以标准初值先累计 RAM 中暂存的 32 字节首块；
 * 4. 从上一步状态继续累计 Flash 尾部；
 * 5. 执行最终异或，输出与完整 bin 相同的 CRC 后返回成功。
 * @param first_flash_word RAM 中的镜像前 32 字节。
 * @param image_size 完整镜像有效长度。
 * @param calculated_crc 输出 CRC32。
 * @return IMAGE_MANAGER_OK 或参数错误。
 */
image_manager_result_t ImageManager_CalculatePendingImageCrc(
    const uint8_t first_flash_word[FLASH_IF_FLASH_WORD_SIZE_BYTES],
    size_t image_size,
    uint32_t *calculated_crc)
{
  uint32_t crc_state;       /**< 跨 RAM 首块与 Flash 尾部连续传递的 CRC 内部状态。 */
  size_t flash_tail_length; /**< 不含暂存首块、已经写入 APP Flash 的尾部字节数。 */

  if ((first_flash_word == NULL) || (calculated_crc == NULL) ||
      (image_size < FLASH_IF_FLASH_WORD_SIZE_BYTES) ||
      (image_size > APP_FLASH_SIZE_BYTES))
  {
    return IMAGE_MANAGER_INVALID_ARGUMENT;
  }

  flash_tail_length = image_size - FLASH_IF_FLASH_WORD_SIZE_BYTES;
  FlashIf_SynchronizeRead(APP_FLASH_BASE_ADDRESS + FLASH_IF_FLASH_WORD_SIZE_BYTES,
                          flash_tail_length);

  crc_state = Crc32_Update(CRC32_ISO_HDLC_INITIAL_VALUE,
                           first_flash_word,
                           FLASH_IF_FLASH_WORD_SIZE_BYTES);
  crc_state = Crc32_Update(
      crc_state,
      (const uint8_t *)(APP_FLASH_BASE_ADDRESS + FLASH_IF_FLASH_WORD_SIZE_BYTES),
      flash_tail_length);
  *calculated_crc = Crc32_Finalize(crc_state);
  return IMAGE_MANAGER_OK;
}

/**
 * @brief 写元数据后再写 APP 首 Flash Word，完成最终提交。
 * @Pro CRC 正确还不足以启动 APP，还必须验证待提交向量并建立可追溯元数据。本函数生成包含镜像长度、
 * CRC、版本、升级计数和头CRC的完整元数据，先写独立元数据Flash Word，最后才写APP首Flash Word。
 * 若提交前任何步骤失败，首向量保持擦除态；只有所有检查和元数据写入成功后，镜像才具备启动入口。
 * 1. 检查首块指针与镜像长度，拒绝不完整或越界输入；
 * 2. 校验暂存首块中的 MSP 和 Reset_Handler，非法向量不进入提交；
 * 3. 清零并填写元数据的格式、长度、镜像 CRC、版本、计数和最终有效标志；
 * 4. 计算元数据头 CRC，使结构本身可检测半写入或损坏；
 * 5. 先把完整元数据写入独立扇区，失败时保持 APP 首块未提交；
 * 6. 最后写 APP 首 Flash Word，建立启动向量；
 * 7. 两次写入均成功后返回 IMAGE_MANAGER_OK。
 * @param image_size 镜像有效长度。
 * @param image_crc32 已验证的镜像 CRC。
 * @param app_version APP 版本号。
 * @param update_counter 本次升级计数。
 * @param first_flash_word RAM 中的镜像前 32 字节。
 * @return IMAGE_MANAGER_OK 或具体失败原因。
 */
image_manager_result_t ImageManager_Commit(
    size_t image_size,
    uint32_t image_crc32,
    uint32_t app_version,
    uint32_t update_counter,
    const uint8_t first_flash_word[FLASH_IF_FLASH_WORD_SIZE_BYTES])
{
  image_metadata_t metadata;

  if ((first_flash_word == NULL) ||
      (image_size < FLASH_IF_FLASH_WORD_SIZE_BYTES) ||
      (image_size > APP_FLASH_SIZE_BYTES))
  {
    return IMAGE_MANAGER_INVALID_ARGUMENT;
  }

  if (!ImageManager_IsVectorValid(first_flash_word, image_size))
  {
    return IMAGE_MANAGER_VECTOR_INVALID;
  }

  memset(&metadata, 0, sizeof(metadata));
  metadata.magic = IMAGE_METADATA_MAGIC;
  metadata.format_version = IMAGE_METADATA_FORMAT_VERSION;
  metadata.image_size = (uint32_t)image_size;
  metadata.image_crc32 = image_crc32;
  metadata.app_version = app_version;
  metadata.update_counter = update_counter;
  metadata.valid_marker = IMAGE_METADATA_VALID_MARKER;
  metadata.header_crc32 = Crc32_Calculate((const uint8_t *)&metadata,
                                         IMAGE_MANAGER_HEADER_CRC_LENGTH);

  /* 掉电安全顺序：元数据先写，APP 首块最后写。 */
  if (FlashIf_ProgramMetadataFlashWord(
          IMAGE_METADATA_ADDRESS,
          (const uint8_t *)&metadata) != FLASH_IF_OK)
  {
    return IMAGE_MANAGER_FLASH_FAILED;
  }

  if (FlashIf_ProgramAppFlashWord(APP_FLASH_BASE_ADDRESS,
                                  first_flash_word) != FLASH_IF_OK)
  {
    return IMAGE_MANAGER_FLASH_FAILED;
  }

  return IMAGE_MANAGER_OK;
}

/**
 * @brief 完整判断当前 APP 是否允许启动。
 * @Pro BootManager 需要一个唯一、保守的启动准入结论，避免不同调用点采用不一致的简化检查。本函数按
 * 固定顺序完成元数据读取与验证、首向量验证和整镜像CRC比较；任一步失败都返回false，使控制权留在
 * Bootloader。只有结构、入口和全部有效字节同时可信时才返回true。
 * 1. 从固定地址读取元数据，读取失败时拒绝启动；
 * 2. 校验元数据合同与头 CRC，任何不一致均拒绝启动；
 * 3. 同步并复制 APP 首 Flash Word 到普通 RAM；
 * 4. 校验 MSP、Thumb 位和 Reset_Handler 镜像范围；
 * 5. 计算 Flash 中完整有效镜像 CRC，计算失败时拒绝启动；
 * 6. 比较计算值与元数据记录值，仅完全一致时返回 true。
 * @return true 表示元数据、向量和镜像 CRC 全部有效。
 * @callgraph ReadMetadata -> ValidateMetadata -> IsVectorValid -> CalculateApplicationCrc
 */
bool ImageManager_IsApplicationValid(void)
{
  image_metadata_t metadata;
  uint8_t first_flash_word[FLASH_IF_FLASH_WORD_SIZE_BYTES];
  uint32_t calculated_crc;

  if (ImageManager_ReadMetadata(&metadata) != IMAGE_MANAGER_OK)
  {
    return false;
  }

  if (ImageManager_ValidateMetadata(&metadata) != IMAGE_MANAGER_OK)
  {
    return false;
  }

  FlashIf_SynchronizeRead(APP_FLASH_BASE_ADDRESS, sizeof(first_flash_word));
  memcpy(first_flash_word,
         (const void *)APP_FLASH_BASE_ADDRESS,
         sizeof(first_flash_word));

  if (!ImageManager_IsVectorValid(first_flash_word, metadata.image_size))
  {
    return false;
  }

  if (ImageManager_CalculateApplicationCrc(metadata.image_size,
                                           &calculated_crc) != IMAGE_MANAGER_OK)
  {
    return false;
  }

  return calculated_crc == metadata.image_crc32;
}
