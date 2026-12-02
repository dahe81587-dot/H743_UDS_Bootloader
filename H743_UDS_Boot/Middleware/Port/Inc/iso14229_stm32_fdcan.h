#ifndef ISO14229_STM32_FDCAN_H
#define ISO14229_STM32_FDCAN_H

/**
 * @file iso14229_stm32_fdcan.h
 * @brief Classical CAN 上的静态 ISO-TP 状态机及 iso14229 transport 适配。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iso14229.h"

#define ISO_TP_MAX_PAYLOAD       (256U)
#define ISO_TP_BLOCK_SIZE        (8U)
#define ISO_TP_STMIN_MS          (1U)
#define ISO_TP_N_BS_MS           (1000U)//等待流控帧的时间
#define ISO_TP_N_CR_MS           (1000U)//等待连续帧的时间

typedef enum
{
  ISO_TP_ERROR_NONE = 0,     /**< 当前没有未报告的传输错误。 */
  ISO_TP_ERROR_OVERFLOW,     /**< 报文长度或缓冲偏移超过静态容量。 */
  ISO_TP_ERROR_SEQUENCE,     /**< 连续帧 SN 与期望值不一致。 */
  ISO_TP_ERROR_TIMEOUT,      /**< N_Bs 或 N_Cr 定时到期。 */
  ISO_TP_ERROR_FLOW_STATUS,  /**< FC 状态非法或 WAIT 次数超限。 */
  ISO_TP_ERROR_CAN_TX,       /**< CanIf 未能接管待发送 N_PDU。 */
  ISO_TP_ERROR_PROTOCOL      /**< PCI、长度、STmin 或调用上下文不合法。 */
} iso_tp_error_t;

typedef struct
{
  UDSTp_t base;                         /**< 必须位于首成员的 iso14229 transport 函数表基类。 */
  uint8_t rx_buffer[ISO_TP_MAX_PAYLOAD];/**< 多帧请求重组缓冲。 */
  uint8_t tx_buffer[ISO_TP_MAX_PAYLOAD];/**< 多帧响应分段发送缓冲。 */
  size_t rx_size;                       /**< FirstFrame 声明的完整接收长度。 */
  //已写入接收缓冲的字节数
  size_t rx_offset;                     /**< 已写入接收缓冲的字节数。 */
  size_t tx_size;                       /**< iso14229 提交的完整响应长度。 */
  //buffer中已经发送出去的字节数
  size_t tx_offset;                     /**< 已由 SF/FF/CF 接管的发送字节数。 */
  //N_Cr时间
  uint32_t rx_deadline_ms;              /**< 等待下一 CF 的 N_Cr 绝对截止 Tick。 */
  //N_Bs时间
  uint32_t tx_deadline_ms;              /**< 等待 FC 的 N_Bs 绝对截止 Tick。 */
  uint32_t tx_next_cf_ms;               /**< 满足 STmin 的下一 CF 最早发送 Tick。 */
  //CF的序列号
  uint8_t rx_next_sn;                   /**< 下一接收 CF 应携带的 4 位序号。 */
  uint8_t rx_block_count;               /**< 当前接收块内已接受的 CF 数量。 */
  uint8_t tx_next_sn;                   /**< 下一发送 CF 使用的 4 位序号。 */
  //指定的block数量
  uint8_t tx_block_size;                /**< Tester 在 FC 中指定的发送块大小，零表示不限。 */
  //当前流控帧下，已经发送的block数量
  uint8_t tx_block_count;               /**< 当前发送块内已发送的 CF 数量。 */
  uint8_t tx_stmin_ms;                  /**< Tester STmin 转换后的整数毫秒间隔。 */
  uint8_t tx_wait_count;                /**< 当前事务已接受的 FC WAIT 数量。 */
  //
  bool rx_in_progress;                  /**< 正在等待多帧请求的后续 CF。 */
  bool rx_complete;                     /**< 已重组一条等待 iso14229 取走的完整请求。 */
  //等待FC
  bool tx_wait_fc;                      /**< FF 或一个 Block 结束后正在等待 Tester FC。 */
  bool tx_in_progress;                  /**< 静态发送缓冲当前被一条多帧响应占用。 */
  //置位后，在UdsRuntime_Task()函数中，判断当前接收到can帧，处于诊断活动，阻止跳转application
  bool activity;                        /**< 自上次查询后收到过目标诊断 CAN 帧。 */
  iso_tp_error_t last_error;            /**< 最近一次不可恢复的 ISO-TP 错误。 */
} iso14229_stm32_fdcan_t;

/** 初始化 transport 及其 send/recv/poll 函数指针；@param transport 实例。 */
void IsoTpStm32Fdcan_Init(iso14229_stm32_fdcan_t *transport);

/** 返回嵌入实例首部的 UDSTp_t 句柄；NULL 输入返回 NULL。 */
UDSTp_t *IsoTpStm32Fdcan_GetHandle(iso14229_stm32_fdcan_t *transport);

/** 读取并清除诊断活动标志；有新目标帧时返回 true。 */
bool IsoTpStm32Fdcan_TakeActivity(iso14229_stm32_fdcan_t *transport);

/** 返回最近协议错误；NULL 输入返回 ISO_TP_ERROR_PROTOCOL。 */
iso_tp_error_t IsoTpStm32Fdcan_GetLastError(const iso14229_stm32_fdcan_t *transport);

#endif /* ISO14229_STM32_FDCAN_H */
