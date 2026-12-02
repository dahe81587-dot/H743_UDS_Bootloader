#include "crc32.h"

/** 反射形式的 CRC-32/ISO-HDLC 多项式，对应正常形式 0x04C11DB7。 */
#define CRC32_ISO_HDLC_REFLECTED_POLYNOMIAL (0xEDB88320UL)

/**
 * @brief 在尚未取反的 CRC 状态上连续累加一段数据。
 * @Pro UDS数据分块到达、首Flash Word暂存在RAM而其余内容位于Flash，因此镜像CRC必须支持分段连续
 * 计算。本函数只推进内部CRC状态，不执行最终异或，调用者可以按任意块边界多次传入数据而得到与一次
 * 性计算相同的结果；按位算法牺牲部分速度以减少Bootloader中的查表空间和只读表依赖。
 * 1. 拒绝 NULL 指针与非零长度的非法组合，并保留调用者原 CRC 状态；
 * 2. 逐字节把输入数据异或到 CRC 状态的低 8 位；
 * 3. 对每个字节执行 8 次反射移位，并用无分支掩码按条件异或生成多项式；
 * 4. 返回尚未执行最终异或的内部状态，供下一数据块继续累计。
 * @param crc_state 首次调用为 0xFFFFFFFF，分段调用时传上次返回值。
 * @param data 输入字节数组。
 * @param length 输入字节数。
 * @return 更新后的内部 CRC 状态。
 * @note 本函数按位计算而不使用查表，代码较小且适合 Bootloader。
 */
uint32_t Crc32_Update(uint32_t crc_state, const uint8_t *data, size_t length)
{
  size_t byte_index;

  /* NULL 只允许与零长度组合，避免调用者把非法地址带入循环。 */
  if ((data == NULL) && (length != 0U))
  {
    return crc_state;
  }

  for (byte_index = 0U; byte_index < length; ++byte_index)
  {
    uint32_t bit_index;

    /* refin=true：当前输入字节直接与 CRC 低 8 位异或。 */
    crc_state ^= (uint32_t)data[byte_index];

    for (bit_index = 0U; bit_index < 8U; ++bit_index)
    {
      /*
       * `0U - (crc_state & 1U)` 会得到 0x00000000 或 0xFFFFFFFF。
       * 这是一种无分支掩码写法：最低位为 1 时异或多项式，否则异或 0。
       */
      const uint32_t polynomial_mask = 0U - (crc_state & 1U);
      crc_state = (crc_state >> 1U) ^
                  (CRC32_ISO_HDLC_REFLECTED_POLYNOMIAL & polynomial_mask);
    }
  }

  return crc_state;
}

/**
 * @brief 对内部 CRC 状态执行最终异或。
 * @Pro Crc32_Update返回的是算法中间状态，不能直接与PC工具或元数据中的标准CRC比较。本函数集中执行
 * CRC-32/ISO-HDLC规定的xorout=0xFFFFFFFF，使流式计算的结束动作明确且不会被调用者重复或遗漏。
 * 1. 取得 Crc32_Update 返回的未取反内部状态；
 * 2. 与标准 xorout 0xFFFFFFFF 异或并返回最终 CRC 值。
 * @param crc_state 由 Crc32_Update() 返回的内部状态。
 * @return CRC-32/ISO-HDLC 最终结果。
 */
uint32_t Crc32_Finalize(uint32_t crc_state)
{
  return crc_state ^ 0xFFFFFFFFUL;
}

/**
 * @brief 一次性计算一段数据的 CRC-32/ISO-HDLC。
 * @Pro 元数据头、完整Flash镜像等连续缓冲不需要手工管理初值和最终异或。本函数封装标准初值、Update
 * 和Finalize三步，确保所有调用点使用同一参数集；同时拒绝NULL配合非零长度，防止错误指针被当作
 * 合法空输入并产生误导性的校验值。
 * 1. 检查输入指针与长度组合，非法时返回 0 表示计算未执行；
 * 2. 以 CRC-32/ISO-HDLC 标准初值调用 Crc32_Update 处理全部数据；
 * 3. 把中间状态交给 Crc32_Finalize 完成最终异或并返回结果。
 * @param data 输入字节数组。
 * @param length 输入长度。
 * @return 最终 CRC32；NULL+非零长度输入返回 0。
 * @callgraph Crc32_Calculate -> Crc32_Update -> Crc32_Finalize
 */
uint32_t Crc32_Calculate(const uint8_t *data, size_t length)
{
  if ((data == NULL) && (length != 0U))
  {
    return 0U;
  }

  return Crc32_Finalize(
      Crc32_Update(CRC32_ISO_HDLC_INITIAL_VALUE, data, length));
}
