#ifndef BOOT_REQUEST_H
#define BOOT_REQUEST_H

#include <stdbool.h>
#include <stdint.h>
#include "../../../Shared/Inc/boot_contract.h"

bool BootRequest_IsValid(void);
bool BootRequest_Consume(uint32_t *reason);
void BootRequest_Set(uint32_t reason);
void BootRequest_Clear(void);

#endif /* BOOT_REQUEST_H */
