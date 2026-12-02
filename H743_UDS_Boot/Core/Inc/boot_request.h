#ifndef BOOT_REQUEST_H
#define BOOT_REQUEST_H

#include <stdbool.h>
#include <stdint.h>
#include "../../../Shared/Inc/boot_contract.h"

/** 校验 NOLOAD RAM 请求的魔数、反码和 CRC；有效返回 true。 */
bool BootRequest_IsValid(void);

/** 校验并一次性消费请求；@param reason 输出原因，可为 NULL；成功返回 true。 */
bool BootRequest_Consume(uint32_t *reason);

/** 写入带 CRC 和递增序号的请求；@param reason 进入 Boot 的原因。 */
void BootRequest_Set(uint32_t reason);

/** 清零共享请求并清理 D-Cache，防止下次复位重复消费。 */
void BootRequest_Clear(void);

#endif /* BOOT_REQUEST_H */
