#ifndef UDS_SERVER_H
#define UDS_SERVER_H

/**
 * @file uds_server.h
 * @brief 本项目对开源 iso14229 事件回调的业务实现。
 */

#include <stdbool.h>
#include <stdint.h>

#include "iso14229.h"

/** UDS 刷写使用的 SecurityAccess 请求种子等级。 */
#define UDS_SERVER_PROGRAMMING_SECURITY_LEVEL (0x01U)

/**
 * @brief 初始化会话、安全和更新业务上下文。
 * @param server 已经由 UDSServerInit() 初始化的服务器对象。
 * @return true 表示初始化成功，false 表示参数非法。
 */
bool UdsServer_Init(UDSServer_t *server);

/**
 * @brief 推进异步 Flash 擦除等后台任务。
 * @return 无返回值；必须在主循环中周期调用。
 */
void UdsServer_Task(void);

/**
 * @brief iso14229 的统一事件回调和 UDS 服务业务路由入口。
 * @param server 当前 UDS Server。
 * @param event iso14229 解析完成后给出的事件类型。
 * @param arg 与 event 对应的参数结构体。
 * @return UDS_PositiveResponse 或具体 NRC。
 */
UDSErr_t UdsServer_HandleEvent(UDSServer_t *server,
                               UDSEvent_t event,
                               void *arg);

/**
 * @brief 由开发级 seed 计算对应 key，供测试工具复用。
 * @param seed ECU 返回的 32 位种子。
 * @return 32 位开发级 key。
 * @warning 该算法只用于开发验证，不具备量产密码学安全性。
 */
uint32_t UdsServer_CalculateDevelopmentKey(uint32_t seed);

#endif /* UDS_SERVER_H */
