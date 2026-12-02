#ifndef UDS_RUNTIME_H
#define UDS_RUNTIME_H

/**
 * @file uds_runtime.h
 * @brief UDS Server、ISO-TP 与主循环之间的生命周期接口。
 */

#include <stdbool.h>

/**
 * @brief 依次初始化 ISO-TP、CAN、iso14229 Server 和项目 UDS 业务。
 * @return true 表示所有层均就绪；false 表示初始化失败。
 */
bool UdsRuntime_Init(void);

/**
 * @brief 周期推进 Flash 后台任务、UDS Server 和诊断活动处理。
 * @return 无返回值；未初始化成功时函数安全返回。
 */
void UdsRuntime_Task(void);

/**
 * @brief 查询完整 UDS 通路是否初始化成功。
 * @return true 表示可以处理 CAN 诊断报文。
 */
bool UdsRuntime_IsReady(void);

#endif /* UDS_RUNTIME_H */
