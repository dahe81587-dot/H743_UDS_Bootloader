#ifndef APP_DIAG_ENTRY_H
#define APP_DIAG_ENTRY_H

#include <stdbool.h>

/** 初始化仅供 APP 进入 Boot 的物理寻址诊断入口；失败时保持关闭。 */
bool AppDiag_Init(void);
/** 在主循环中接收请求、推进响应并确认本次最终响应的硬件发送。 */
void AppDiag_Task(void);

#endif /* APP_DIAG_ENTRY_H */
