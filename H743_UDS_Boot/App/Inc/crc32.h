#ifndef CRC32_H
#define CRC32_H

/**
 * @file crc32.h
 * @brief CRC-32/ISO-HDLC 的无硬件依赖接口。
 */

#include <stddef.h>
#include <stdint.h>

/** CRC-32/ISO-HDLC 的初始寄存器值。 */
#define CRC32_ISO_HDLC_INITIAL_VALUE (0xFFFFFFFFUL)

/**
 * @brief 在尚未取反的 CRC 状态上连续累加一段数据。
 * @param crc_state 上一次返回的内部 CRC 状态；首次调用传初始值。
 * @param data 输入字节数组；当 length 大于 0 时不得为 NULL。
 * @param length 本次参与计算的字节数。
 * @return 更新后的内部 CRC 状态，仍未执行最终异或。
 */
uint32_t Crc32_Update(uint32_t crc_state, const uint8_t *data, size_t length);

/**
 * @brief 对内部 CRC 状态执行 CRC-32/ISO-HDLC 的最终异或。
 * @param crc_state 由 Crc32_Update() 返回的内部状态。
 * @return 可对外比较或保存的最终 CRC32。
 */
uint32_t Crc32_Finalize(uint32_t crc_state);

/**
 * @brief 一次性计算一段数据的 CRC-32/ISO-HDLC。
 * @param data 输入字节数组；当 length 大于 0 时不得为 NULL。
 * @param length 输入数据长度。
 * @return 最终 CRC32；非法的 NULL+非零长度输入返回 0。
 */
uint32_t Crc32_Calculate(const uint8_t *data, size_t length);

#endif /* CRC32_H */
