#ifndef BOOT_JUMP_H
#define BOOT_JUMP_H

/**
 * @brief 停止 Boot 外设/中断/Cache 并跳转到 APP Reset_Handler。
 * @return 正常情况下不返回；若 APP 意外返回则永久停机。
 */
void BootJump_ToApplication(void);

#endif /* BOOT_JUMP_H */
