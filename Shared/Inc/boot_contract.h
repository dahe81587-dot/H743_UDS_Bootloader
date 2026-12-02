#ifndef BOOT_CONTRACT_H
#define BOOT_CONTRACT_H

#include <stdint.h>

#define BOOT_FLASH_BASE_ADDRESS      (0x08000000UL)
#define BOOT_FLASH_SIZE_BYTES        (0x00020000UL)
#define APP_FLASH_BASE_ADDRESS       (0x08020000UL)
#define APP_FLASH_SIZE_BYTES         (0x001C0000UL)
#define APP_FLASH_END_ADDRESS        (APP_FLASH_BASE_ADDRESS + APP_FLASH_SIZE_BYTES)
#define IMAGE_METADATA_ADDRESS       (0x081E0000UL)
#define IMAGE_METADATA_SIZE_BYTES    (0x00020000UL)

#define BOOT_REQUEST_ADDRESS         (0x24000000UL)
#define BOOT_REQUEST_SIZE_BYTES      (64UL)
#define BOOT_REQUEST_MAGIC           (0x424F4F54UL)

#define BOOT_REASON_NONE             (0x00000000UL)
#define BOOT_REASON_APP_UPDATE       (0x00000001UL)
#define BOOT_REASON_DIAGNOSTIC       (0x00000002UL)
#define BOOT_REASON_APPLICATION_BAD  (0x00000003UL)

typedef struct
{
  uint32_t magic;          /**< 固定魔数，用于识别共享 RAM 中的请求类型。 */
  uint32_t magic_inverse;  /**< magic 的逐位反码，用于发现单字段破坏。 */
  uint32_t reason;         /**< APP 请求进入 Bootloader 的 BOOT_REASON_* 原因码。 */
  uint32_t sequence;       /**< 每次有效写入递增的请求序号，便于调试复位链路。 */
  uint32_t payload[11];    /**< 保留扩展区，当前写零并受 CRC 完整性保护。 */
  uint32_t crc32;          /**< 前 60 字节的 CRC-32/ISO-HDLC 校验值。 */
} boot_request_t;

typedef char boot_request_must_be_64_bytes[
    (sizeof(boot_request_t) == BOOT_REQUEST_SIZE_BYTES) ? 1 : -1];

#endif /* BOOT_CONTRACT_H */
