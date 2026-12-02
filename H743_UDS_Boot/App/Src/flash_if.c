#include "flash_if.h"

#include <string.h>

#include "boot_contract.h"
#include "stm32h7xx_hal.h"
#include "watchdog_if.h"

/** APP 在 Bank1 中占用 Sector1..7，共 7 个扇区。 */
#define FLASH_IF_BANK1_APP_SECTORS (7U)

/** D-Cache line 为 32 字节；Flash Word 地址也天然满足这一对齐。 */
#define FLASH_IF_CACHE_LINE_BYTES  (32UL)

/** 最近一次 HAL 错误快照；成功操作会清零。 */
static uint32_t s_last_hal_error;

/**
 * @brief 判断一个地址范围是否完整位于指定半开区间 [start, end)。
 * @Pro 刷写地址来自外部诊断请求，任何越界都可能覆盖Bootloader或元数据。本函数采用半开区间并先
 * 检查起始地址，再用end-address与length比较，避免直接计算address+length产生32位溢出后错误放行；
 * 所有底层编程入口共用这一检查，使保护规则不会散落在UDS服务中。
 * 1. 检查起始地址是否落在允许半开区间内，拒绝低于 start 或达到 end 的地址；
 * 2. 用 end-address 得到剩余容量，避免执行可能溢出的 address+length；
 * 3. 比较请求长度与剩余容量，返回整个范围是否都受允许区间保护。
 * @param address 待检查范围的起始地址。
 * @param length 待检查范围长度。
 * @param start 允许区间的首地址。
 * @param end 允许区间的尾后地址。
 * @return true 表示范围完整位于允许区间，false 表示越界或长度非法。
 * @note 先做减法再比较，避免 `address + length` 的整数溢出。
 */
static bool FlashIf_IsRangeInside(uint32_t address,
                                  size_t length,
                                  uint32_t start,
                                  uint32_t end)
{
  if ((address < start) || (address >= end))
  {
    return false;
  }

  return (length <= (size_t)(end - address));
}

/**
 * @brief 擦除一个已经转换好的 HAL Bank/Sector。
 * @Pro HAL擦除需要Bank、Sector、电压范围和解锁/上锁顺序，而UpdateManager只应处理逻辑擦除步骤。
 * 本函数封装一次物理扇区操作，在耗时调用前后喂外部看门狗，失败时快照HAL错误并重新锁定Flash；
 * 无论成功或失败都不让Flash长期处于解锁状态，降低其他代码误写的风险。
 * 1. 清除旧 HAL 错误快照，并尝试解锁 Flash；
 * 2. 解锁失败时保存 HAL 错误并返回，不进入擦除流程；
 * 3. 填写单扇区擦除参数，包括 Bank、Sector、数量和电压范围；
 * 4. 标记长操作、调用 HAL 擦除，再结束长操作以记录实际喂狗间隔；
 * 5. 擦除失败时保存错误并锁回 Flash，成功时同样锁回 Flash；
 * 6. 返回与解锁、擦除结果相对应的详细状态码。
 * @param bank HAL 定义的 FLASH_BANK_1 或 FLASH_BANK_2。
 * @param sector Bank 内扇区号 0..7。
 * @return 详细 Flash 操作结果。
 * @callgraph FlashIf_ErasePhysicalSector -> HAL_FLASH_Unlock -> HAL_FLASHEx_Erase
 */
static flash_if_result_t FlashIf_ErasePhysicalSector(uint32_t bank, uint32_t sector)
{
  FLASH_EraseInitTypeDef erase_config = {0};
  uint32_t failed_sector = 0xFFFFFFFFUL;
  HAL_StatusTypeDef hal_result;

  s_last_hal_error = 0U;
  if (HAL_FLASH_Unlock() != HAL_OK)
  {
    s_last_hal_error = HAL_FLASH_GetError();
    return FLASH_IF_UNLOCK_FAILED;
  }

  erase_config.TypeErase = FLASH_TYPEERASE_SECTORS;
  erase_config.Banks = bank;
  erase_config.Sector = sector;
  erase_config.NbSectors = 1U;
  erase_config.VoltageRange = FLASH_VOLTAGE_RANGE_3;

  /* 长操作标志先置位；若HAL永久卡死，WDI停止变化并由独立外部器件复位MCU。 */
  Watchdog_BeginLongOperation();
  hal_result = HAL_FLASHEx_Erase(&erase_config, &failed_sector);
  Watchdog_EndLongOperation();

  if (hal_result != HAL_OK)
  {
    s_last_hal_error = HAL_FLASH_GetError();
    (void)HAL_FLASH_Lock();
    return FLASH_IF_ERASE_FAILED;
  }

  (void)HAL_FLASH_Lock();
  return FLASH_IF_OK;
}

/**
 * @brief 在受限地址区间内编程并读回校验一个 Flash Word。
 * @Pro H743只能按32字节Flash Word编程，而且HAL还要求源数据对齐。该函数先验证指针、目标对齐和完整
 * 写入范围，再复制到32字节对齐的局部缓冲，完成解锁、编程、上锁和Cache同步；最后逐字节读回比较，
 * 使“HAL返回成功但实际内容不一致”也会被上层识别为编程失败。
 * 1. 检查源指针、目标 32 字节对齐以及整个 Flash Word 是否位于允许区间；
 * 2. 把调用者数据复制到满足 HAL 要求的 32 字节对齐局部缓冲，并清除旧错误；
 * 3. 解锁 Flash，失败时保存 HAL 错误并返回；
 * 4. 在长操作监控范围内调用 HAL 按 Flash Word 编程；
 * 5. 编程失败时保存错误并重新上锁，成功时也立即上锁；
 * 6. 同步 Cache 后逐字节读回比较，不一致则返回校验失败；
 * 7. 只有参数、编程和读回全部通过时返回 FLASH_IF_OK。
 * @param address 32 字节对齐的目标地址。
 * @param data 32 字节源数据。
 * @param allowed_start 允许写入区间首地址。
 * @param allowed_end 允许写入区间尾后地址。
 * @return 详细 Flash 操作结果。
 */
static flash_if_result_t FlashIf_ProgramRestricted(
    uint32_t address,
    const uint8_t data[FLASH_IF_FLASH_WORD_SIZE_BYTES],
    uint32_t allowed_start,
    uint32_t allowed_end)
{
  /*
   * HAL 会把 DataAddress 当成 8 个连续 uint32_t 读取。
   * 显式 32 字节对齐的局部副本既满足 HAL，又避免调用者传入非对齐缓冲。
   */
  uint8_t aligned_data[FLASH_IF_FLASH_WORD_SIZE_BYTES]
      __attribute__((aligned(FLASH_IF_FLASH_WORD_SIZE_BYTES)));
  HAL_StatusTypeDef hal_result;

  if ((data == NULL) ||
      ((address & (FLASH_IF_FLASH_WORD_SIZE_BYTES - 1U)) != 0U) ||
      !FlashIf_IsRangeInside(address,
                             FLASH_IF_FLASH_WORD_SIZE_BYTES,
                             allowed_start,
                             allowed_end))
  {
    return FLASH_IF_INVALID_ARGUMENT;
  }

  memcpy(aligned_data, data, sizeof(aligned_data));
  s_last_hal_error = 0U;

  if (HAL_FLASH_Unlock() != HAL_OK)
  {
    s_last_hal_error = HAL_FLASH_GetError();
    return FLASH_IF_UNLOCK_FAILED;
  }

  Watchdog_BeginLongOperation();
  hal_result = HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD,
                                address,
                                (uint32_t)aligned_data);
  Watchdog_EndLongOperation();

  if (hal_result != HAL_OK)
  {
    s_last_hal_error = HAL_FLASH_GetError();
    (void)HAL_FLASH_Lock();
    return FLASH_IF_PROGRAM_FAILED;
  }

  (void)HAL_FLASH_Lock();
  FlashIf_SynchronizeRead(address, FLASH_IF_FLASH_WORD_SIZE_BYTES);

  /* 编程成功只代表 HAL 操作完成，量产式流程还需要逐字节读回确认。 */
  if (memcmp((const void *)address, aligned_data, sizeof(aligned_data)) != 0)
  {
    return FLASH_IF_VERIFY_FAILED;
  }

  return FLASH_IF_OK;
}

/**
 * @brief 擦除 APP 分区中的一个逻辑扇区。
 * @Pro APP跨越H743两个Flash Bank，若上层直接计算物理扇区，边界错误可能擦掉Bank1 Sector0中的Boot。
 * 本函数只接受0..13的APP逻辑编号，并集中映射为Bank1 Sector1..7及Bank2 Sector0..6；调用者因此无法
 * 通过该接口选择Boot扇区或元数据扇区。
 * 1. 检查逻辑扇区号是否处于 APP 的 0..13 范围；
 * 2. 对 0..6 映射到 Bank1 Sector1..7，显式避开 Boot 所在 Sector0；
 * 3. 对 7..13 映射到 Bank2 Sector0..6，并调用统一物理擦除函数。
 * @param logical_sector APP 内逻辑序号 0..13。
 * @return 详细 Flash 操作结果。
 * @note 逻辑序号隐藏了 H743 Bank 切换，调用者无需自行计算 Bank2 Sector。
 */
flash_if_result_t FlashIf_EraseAppSector(uint32_t logical_sector)
{
  if (logical_sector >= FLASH_IF_APP_SECTOR_COUNT)
  {
    return FLASH_IF_INVALID_ARGUMENT;
  }

  if (logical_sector < FLASH_IF_BANK1_APP_SECTORS)
  {
    /* APP 的逻辑 Sector0 对应物理 Bank1 Sector1，避开 Boot Sector0。 */
    return FlashIf_ErasePhysicalSector(FLASH_BANK_1, logical_sector + 1U);
  }

  /* 逻辑 Sector7 对应物理 Bank2 Sector0。 */
  return FlashIf_ErasePhysicalSector(
      FLASH_BANK_2,
      logical_sector - FLASH_IF_BANK1_APP_SECTORS);
}

/**
 * @brief 擦除独立镜像元数据扇区。
 * @Pro 新下载开始时旧元数据必须先失效，否则复位后Bootloader可能继续信任旧镜像描述。本函数把元数据
 * 擦除固定到Bank2 Sector7，不接收外部地址或扇区参数，从接口设计上防止UDS请求把它变成任意擦除原语。
 * 1. 使用编译期固定的 Bank2 与 Sector7，不接受诊断报文提供的物理地址；
 * 2. 调用统一物理扇区擦除函数，并把其详细结果原样返回上层。
 * @return 详细 Flash 操作结果。
 */
flash_if_result_t FlashIf_EraseMetadataSector(void)
{
  return FlashIf_ErasePhysicalSector(FLASH_BANK_2, FLASH_SECTOR_7);
}

/**
 * @brief 在 APP 分区编程一个 Flash Word。
 * @Pro UpdateManager需要写APP数据，但不应知道或重复实现Boot保护边界。本函数把允许区间固定为完整
 * APP槽，再交给统一受限编程函数执行对齐、写入和读回校验；即使上层地址计算错误，也不能越过APP尾部。
 * 1. 把 APP 起始地址和尾后地址作为不可修改的写入边界；
 * 2. 调用受限 Flash Word 编程函数，并把参数、HAL 或读回结果原样返回。
 * @param address 32 字节对齐的目标地址。
 * @param data 32 字节源数据。
 * @return 详细 Flash 操作结果。
 */
flash_if_result_t FlashIf_ProgramAppFlashWord(
    uint32_t address,
    const uint8_t data[FLASH_IF_FLASH_WORD_SIZE_BYTES])
{
  return FlashIf_ProgramRestricted(address,
                                   data,
                                   APP_FLASH_BASE_ADDRESS,
                                   APP_FLASH_END_ADDRESS);
}

/**
 * @brief 在元数据分区编程一个 Flash Word。
 * @Pro 镜像提交需要写一份32字节元数据，但普通APP写接口不能开放该区域。本函数提供单独且同样受限的
 * 元数据入口，范围严格固定在保留区，既支持最终提交，又保持Boot、APP与元数据写权限相互隔离。
 * 1. 把独立元数据区的起始与尾后地址固定为允许边界；
 * 2. 调用受限 Flash Word 编程函数，并把详细执行结果返回提交层。
 * @param address 32 字节对齐的元数据地址。
 * @param data 32 字节源数据。
 * @return 详细 Flash 操作结果。
 */
flash_if_result_t FlashIf_ProgramMetadataFlashWord(
    uint32_t address,
    const uint8_t data[FLASH_IF_FLASH_WORD_SIZE_BYTES])
{
  return FlashIf_ProgramRestricted(address,
                                   data,
                                   IMAGE_METADATA_ADDRESS,
                                   IMAGE_METADATA_ADDRESS + IMAGE_METADATA_SIZE_BYTES);
}

/**
 * @brief 使指定 Flash 范围的 D-Cache/I-Cache 视图失效。
 * @Pro Flash擦写后，Cortex-M7的D-Cache可能仍返回旧数据，I-Cache也可能保留旧指令；直接读回或跳转
 * 会因此得到与物理Flash不一致的结果。本函数把地址向下对齐到Cache line、扩展覆盖长度，按启用状态
 * 失效相应Cache并执行DSB/ISB，确保后续校验和取指观察到最新Flash内容。
 * 1. 零长度请求直接返回，避免无意义的 Cache 操作；
 * 2. 把起始地址向下对齐到 32 字节 Cache line，并把前缀长度计入维护范围；
 * 3. D-Cache 开启时使覆盖范围失效，I-Cache 开启时使指令缓存失效；
 * 4. 执行数据和指令同步屏障，保证后续访问发生在 Cache 维护完成之后。
 * @param address 起始地址。
 * @param length 字节数。
 * @return 无返回值。
 */
void FlashIf_SynchronizeRead(uint32_t address, size_t length)
{
  uint32_t aligned_start;
  uint32_t prefix_length;
  size_t aligned_length;

  if (length == 0U)
  {
    return;
  }

  /* Cache API 要求首地址按 32 字节向下对齐，并把前缀计入失效长度。 */
  aligned_start = address & ~(FLASH_IF_CACHE_LINE_BYTES - 1UL);
  prefix_length = address - aligned_start;
  aligned_length = length + prefix_length;

  /*
   * 只有相应 Cache 已开启时才调用失效接口。这样既避免无意义的寄存器操作，
   * 也清楚表达：Cache 关闭时，CPU 读取 Flash 本身就是最新内容。
   */
  if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U)
  {
    SCB_InvalidateDCache_by_Addr((void *)aligned_start, (int32_t)aligned_length);
  }
  if ((SCB->CCR & SCB_CCR_IC_Msk) != 0U)
  {
    SCB_InvalidateICache();
  }

  /* 数据/指令同步屏障保证后续取数、取指发生在 Cache 维护完成之后。 */
  __DSB();
  __ISB();
}

/**
 * @brief 获取最近一次 HAL Flash 错误位快照。
 * @Pro UpdateManager和诊断DID需要报告底层失败原因，但不应直接依赖HAL全局状态。本函数返回最近一次
 * 受限擦写保存的错误位，成功操作会把快照清零；这样上层可在状态结构中保留与本次失败对应的证据。
 * 1. 读取最近一次受限 Flash 操作保存的 HAL 错误位；
 * 2. 原样返回快照，不清除错误，允许诊断层重复读取同一现场。
 * @return 最近错误；最近一次操作成功时为 0。
 */
uint32_t FlashIf_GetLastHalError(void)
{
  return s_last_hal_error;
}
