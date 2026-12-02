#ifndef IMAGE_MANAGER_H
#define IMAGE_MANAGER_H

/**
 * @file image_manager.h
 * @brief APP 镜像元数据、CRC、向量检查和最终提交接口。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "flash_if.h"
#include "image_format.h"

/** 镜像管理操作结果，保留 Flash 失败与 CRC/向量失败的区别。 */
typedef enum
{
  IMAGE_MANAGER_OK = 0,           /**< 操作成功。 */
  IMAGE_MANAGER_INVALID_ARGUMENT, /**< 指针、长度或地址参数非法。 */
  IMAGE_MANAGER_METADATA_INVALID, /**< 元数据字段或头 CRC 不合法。 */
  IMAGE_MANAGER_VECTOR_INVALID,   /**< MSP/Reset_Handler 向量不合法。 */
  IMAGE_MANAGER_IMAGE_CRC_FAILED, /**< APP 镜像 CRC 与元数据不一致。 */
  IMAGE_MANAGER_FLASH_FAILED      /**< 底层 Flash 编程或读回失败。 */
} image_manager_result_t;

/**
 * @brief 判断已提交 APP 是否满足“元数据+向量+整镜像 CRC”三重条件。
 * @return true 表示可以进入 APP，false 表示必须留在 Bootloader。
 */
bool ImageManager_IsApplicationValid(void);

/**
 * @brief 从固定元数据地址读取一份结构体快照。
 * @param metadata 输出缓冲区。
 * @return IMAGE_MANAGER_OK 或参数错误。
 */
image_manager_result_t ImageManager_ReadMetadata(image_metadata_t *metadata);

/**
 * @brief 验证元数据固定字段、长度和头 CRC。
 * @param metadata 待验证元数据。
 * @return IMAGE_MANAGER_OK 或具体无效原因。
 */
image_manager_result_t ImageManager_ValidateMetadata(const image_metadata_t *metadata);

/**
 * @brief 计算已写入 Flash 的 APP 镜像 CRC。
 * @param image_size 从 APP 首地址开始的有效字节数。
 * @param calculated_crc 输出 CRC32。
 * @return IMAGE_MANAGER_OK 或参数错误。
 */
image_manager_result_t ImageManager_CalculateApplicationCrc(
    size_t image_size,
    uint32_t *calculated_crc);

/**
 * @brief 计算“首 Flash Word 尚在 RAM、其余数据已在 Flash”的待提交镜像 CRC。
 * @param first_flash_word 缓存在 RAM 中的镜像前 32 字节。
 * @param image_size 完整镜像有效长度。
 * @param calculated_crc 输出 CRC32。
 * @return IMAGE_MANAGER_OK 或参数错误。
 */
image_manager_result_t ImageManager_CalculatePendingImageCrc(
    const uint8_t first_flash_word[FLASH_IF_FLASH_WORD_SIZE_BYTES],
    size_t image_size,
    uint32_t *calculated_crc);

/**
 * @brief 先写元数据、再写 APP 首 Flash Word，完成掉电安全提交。
 * @param image_size 镜像有效长度。
 * @param image_crc32 已验证的整镜像 CRC32。
 * @param app_version APP 版本号；基础版允许为 0。
 * @param update_counter 本次成功升级计数。
 * @param first_flash_word 待最后写入的镜像前 32 字节。
 * @return IMAGE_MANAGER_OK 或具体失败原因。
 */
image_manager_result_t ImageManager_Commit(
    size_t image_size,
    uint32_t image_crc32,
    uint32_t app_version,
    uint32_t update_counter,
    const uint8_t first_flash_word[FLASH_IF_FLASH_WORD_SIZE_BYTES]);

#endif /* IMAGE_MANAGER_H */
