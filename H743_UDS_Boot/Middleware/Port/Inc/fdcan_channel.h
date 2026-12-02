#ifndef FDCAN_CHANNEL_H
#define FDCAN_CHANNEL_H

/**
 * @file fdcan_channel.h
 * @brief 定义 UDS Bootloader 的 FDCAN 编译期通道选择接口。
 *
 * 本接口位于硬件驱动与 CanIf 之间，只负责选择由 CubeMX 生成的 FDCAN
 * 句柄和初始化入口。ISO-TP、UDS Server 和刷写状态机不得直接判断当前
 * 使用 FDCAN1 还是 FDCAN2。
 */

#include <stdbool.h>
#include <stdint.h>

#include "stm32h7xx_hal.h"

/** CAN A 对应的编译期通道编号，硬件连接为 FDCAN1/PA11/PA12。 */
#define FDCAN_CHANNEL_A (1U)

/** CAN B 对应的编译期通道编号，硬件连接为 FDCAN2/PB12/PB13。 */
#define FDCAN_CHANNEL_B (2U)

/**
 * 未通过编译参数指定时默认选择量产基础版本已经验证的 CAN A。
 * CAN B 构建应添加 `-DUDS_FDCAN_CHANNEL=FDCAN_CHANNEL_B`。
 */
#ifndef UDS_FDCAN_CHANNEL
#define UDS_FDCAN_CHANNEL FDCAN_CHANNEL_A
#endif

#if ((UDS_FDCAN_CHANNEL != FDCAN_CHANNEL_A) && \
     (UDS_FDCAN_CHANNEL != FDCAN_CHANNEL_B))
#error "UDS_FDCAN_CHANNEL must be FDCAN_CHANNEL_A or FDCAN_CHANNEL_B"
#endif

/**
 * @brief 初始化编译期选中的 FDCAN 外设。
 * @return 无返回值；CubeMX 初始化失败时沿用其 Error_Handler 处理策略。
 */
void FdcanChannel_InitializeSelected(void);

/**
 * @brief 返回编译期选中的 CubeMX FDCAN 句柄。
 * @return CAN A 构建返回 hfdcan1，CAN B 构建返回 hfdcan2。
 */
FDCAN_HandleTypeDef *FdcanChannel_GetHandle(void);

/**
 * @brief 判断 HAL 回调句柄是否属于当前编译选择的诊断通道。
 * @param handle HAL 回调提供的 FDCAN 句柄，允许为 NULL。
 * @return 与当前选择句柄相同返回 true，否则返回 false。
 */
bool FdcanChannel_IsSelectedHandle(const FDCAN_HandleTypeDef *handle);

/**
 * @brief 停止并反初始化当前诊断 FDCAN，为跳转 APP 清理硬件状态。
 * @return Stop 和 DeInit 均成功时返回 true，否则返回 false。
 */
bool FdcanChannel_StopAndDeInit(void);

/**
 * @brief 返回当前编译选择的逻辑通道编号。
 * @return FDCAN_CHANNEL_A 或 FDCAN_CHANNEL_B。
 */
uint32_t FdcanChannel_GetSelectedChannel(void);

#endif /* FDCAN_CHANNEL_H */
