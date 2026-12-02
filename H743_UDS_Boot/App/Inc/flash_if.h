#ifndef FLASH_IF_H
#define FLASH_IF_H

/**
 * @file flash_if.h
 * @brief STM32H743 内部 Flash 的受限访问接口。
 *
 * 本接口故意不提供“任意地址擦写”函数：APP 与元数据采用不同 API，
 * 从接口层降低 UDS 参数错误覆盖 Bootloader 的风险。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** STM32H743 的最小并行编程单位：一个 256-bit Flash Word。 */
#define FLASH_IF_FLASH_WORD_SIZE_BYTES (32U)

/** APP 分区包含 14 个 128 KB 扇区。 */
#define FLASH_IF_APP_SECTOR_COUNT       (14U)

/** Flash 操作结果；上层会把它转换成相应 UDS NRC。 */
typedef enum
{
  FLASH_IF_OK = 0,            /**< 操作成功且读回一致。 */
  FLASH_IF_INVALID_ARGUMENT,  /**< 空指针、错位地址或越界范围。 */
  FLASH_IF_UNLOCK_FAILED,     /**< HAL_FLASH_Unlock() 失败。 */
  FLASH_IF_ERASE_FAILED,      /**< HAL 扇区擦除失败。 */
  FLASH_IF_PROGRAM_FAILED,    /**< HAL Flash Word 编程失败。 */
  FLASH_IF_VERIFY_FAILED      /**< 编程后读回内容不一致。 */
} flash_if_result_t;

/**
 * @brief 擦除 APP 分区中的一个逻辑扇区。
 * @param logical_sector APP 内逻辑序号 0..13，不是 HAL 的 bank 内扇区号。
 * @return 详细 Flash 操作结果。
 */
flash_if_result_t FlashIf_EraseAppSector(uint32_t logical_sector);

/**
 * @brief 擦除专用镜像元数据扇区（Bank2 Sector7）。
 * @return 详细 Flash 操作结果。
 */
flash_if_result_t FlashIf_EraseMetadataSector(void);

/**
 * @brief 在 APP 分区编程一个对齐的 32 字节 Flash Word。
 * @param address 32 字节对齐的 APP 目标地址。
 * @param data 恰好 32 字节的源数据。
 * @return 详细 Flash 操作结果。
 */
flash_if_result_t FlashIf_ProgramAppFlashWord(uint32_t address,
                                             const uint8_t data[FLASH_IF_FLASH_WORD_SIZE_BYTES]);

/**
 * @brief 在元数据扇区编程一个对齐的 32 字节 Flash Word。
 * @param address 32 字节对齐的元数据目标地址。
 * @param data 恰好 32 字节的源数据。
 * @return 详细 Flash 操作结果。
 * @note 项目约定只有 image_manager 可以调用该函数。
 */
flash_if_result_t FlashIf_ProgramMetadataFlashWord(
    uint32_t address,
    const uint8_t data[FLASH_IF_FLASH_WORD_SIZE_BYTES]);

/**
 * @brief 使指定 Flash 地址范围的 CPU Cache 视图与物理 Flash 同步。
 * @param address 需要重新读取的起始地址。
 * @param length 需要同步的字节数。
 * @return 无返回值。
 */
void FlashIf_SynchronizeRead(uint32_t address, size_t length);

/**
 * @brief 读取最近一次 HAL Flash 错误位，供诊断记录使用。
 * @return HAL_FLASH_GetError() 的最近快照。
 */
uint32_t FlashIf_GetLastHalError(void);

#endif /* FLASH_IF_H */
