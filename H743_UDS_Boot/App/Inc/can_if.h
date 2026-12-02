#ifndef CAN_IF_H
#define CAN_IF_H

/**
 * @file can_if.h
 * @brief 把 STM32 HAL FDCAN1 封装成固定 8 字节诊断帧接口。
 */

#include <stdbool.h>
#include <stdint.h>

#define CAN_IF_REQUEST_ID       (0x7E0U)
#define CAN_IF_RESPONSE_ID      (0x7E8U)
#define CAN_IF_FRAME_DATA_SIZE  (8U)

typedef struct
{
  uint32_t id;                           /**< 11 位标准 CAN 标识符。 */
  uint8_t data[CAN_IF_FRAME_DATA_SIZE];  /**< 固定容量的 8 字节 Classical CAN 数据区。 */
  uint8_t length;                        /**< data 中实际有效字节数，发送时其余字节补零。 */
} can_if_frame_t;

typedef struct
{
  uint32_t rx_frames;		 // 合法接收帧数
  uint32_t rx_dropped;		 // 软件RX队列满等导致的丢帧数
  uint32_t tx_frames; 		 // 成功放入Tx FIFO的帧数
  uint32_t tx_busy;			// Tx FIFO没有空位的次数
  uint32_t hal_errors;		// HAL调用失败次数
  uint32_t error_status;  // FDCAN错误状态快照/记录
} can_if_stats_t;

/** 配置过滤器、启动 FDCAN 并开启通知；成功返回 true。 */
bool CanIf_Init(void);

/** 从 ISR 环形队列取一帧；@param frame 输出帧；有数据返回 true。 */
bool CanIf_Receive(can_if_frame_t *frame);

/** 发送固定响应 ID 的 Classical CAN 帧；@param frame 输入帧；成功返回 true。 */
bool CanIf_Transmit(const can_if_frame_t *frame);

/** 复制运行统计；@param stats 输出结构，NULL 时忽略。 */
void CanIf_GetStats(can_if_stats_t *stats);

/** 查询 FDCAN 是否完成启动且未进入 bus-off；可用返回 true。 */
bool CanIf_IsOperational(void);

/** 开始追踪本次复位肯定响应；清除上次确认状态。 */
void CanIf_ArmResetResponse(void);
/** 本次响应已在总线发送成功且控制器可用时返回true。 */
bool CanIf_ResetResponseComplete(void);

/** 开始追踪本次擦除例程的首个 NRC 0x78 单帧；清除上次确认状态。 */
void CanIf_ArmErasePendingResponse(void);
/** 首个 03 7F 31 78 已在 CAN 总线发送成功且控制器可用时返回 true。 */
bool CanIf_ErasePendingResponseComplete(void);

#endif /* CAN_IF_H */
