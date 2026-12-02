#ifndef IMAGE_FORMAT_H
#define IMAGE_FORMAT_H

/**
 * @file image_format.h
 * @brief Bootloader、APP 和离线工具共同使用的镜像元数据合同。
 *
 * 本文件只描述“Flash 中的二进制布局”，不包含任何硬件访问代码。
 * 三端共用同一结构体，可以避免字段顺序、大小或 CRC 范围不一致。
 */

#include <stdint.h>

/** 元数据固定占用一个 STM32H743 Flash Word（32 字节）。 */
#define IMAGE_METADATA_RECORD_SIZE_BYTES (32U)

/** 元数据有效记录的固定魔数，ASCII 近似表示为 "IMGE"。 */
#define IMAGE_METADATA_MAGIC             (0x494D4745UL)

/** 当前元数据结构版本；结构发生不兼容变化时必须递增。 */
#define IMAGE_METADATA_FORMAT_VERSION    (1UL)

/** 表示元数据已经完整提交的标志，不得与擦除值 0xFFFFFFFF 相同。 */
#define IMAGE_METADATA_VALID_MARKER      (0x56414C49UL)

/**
 * @brief 固化在内部 Flash 元数据扇区首地址的镜像描述记录。
 *
 * `header_crc32` 是前 28 字节的 CRC-32/ISO-HDLC；它不包含自身。
 * `reserved` 当前写零，后续版本可以在不改变记录大小的前提下使用。
 */
typedef struct
{
  uint32_t magic;          /**< 固定为 IMAGE_METADATA_MAGIC。 */
  uint32_t format_version; /**< 固定为 IMAGE_METADATA_FORMAT_VERSION。 */
  uint32_t image_size;     /**< 从 APP 首地址开始计算的有效镜像字节数。 */
  uint32_t image_crc32;    /**< APP 有效字节的 CRC-32/ISO-HDLC。 */
  uint32_t app_version;    /**< 由刷写流程提供的应用版本；基础版可为 0。 */
  uint32_t update_counter; /**< 每次成功提交后递增，用于诊断追溯。 */
  uint32_t valid_marker;   /**< 固定为 IMAGE_METADATA_VALID_MARKER。 */
  uint32_t header_crc32;   /**< 本结构前 28 字节的 CRC-32/ISO-HDLC。 */
} image_metadata_t;

/*
 * C11 `_Static_assert` 并非所有旧工具链都启用，因此这里使用“负数组长度”
 * 这一经典编译期断言：条件为假时数组长度为 -1，编译器会直接报错。
 */
typedef char image_metadata_must_be_one_flash_word[
    (sizeof(image_metadata_t) == IMAGE_METADATA_RECORD_SIZE_BYTES) ? 1 : -1];

#endif /* IMAGE_FORMAT_H */
