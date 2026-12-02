#include "boot_request.h"
#include "stm32h7xx_hal.h"
#include <stddef.h>

__attribute__((section(".boot_request"), used, aligned(32)))
volatile boot_request_t g_boot_request;

/**
 * @brief 计算APP侧BootRequest结构的CRC-32/ISO-HDLC。
 * @Pro APP和Bootloader必须使用完全相同的请求完整性算法，否则复位后Bootloader会拒绝APP写入的请求。
 * 本函数覆盖crc32字段之前的所有主体字节，用于发现半写入、RAM破坏和字段不一致；独立放在AppDemo中
 * 可让APP工程不依赖Bootloader目标文件。
 * 1. 使用 0xFFFFFFFF 初始化 CRC 状态；
 * 2. 逐字节把请求主体异或到 CRC 低位；
 * 3. 每字节执行 8 次反射移位和条件多项式异或；
 * 4. 执行最终异或并返回与 Bootloader 相同口径的 CRC。
 * @param data 请求结构的起始字节。
 * @param length 参与校验的长度，不包含crc32字段本身。
 * @return 最终CRC-32/ISO-HDLC值。
 */
static uint32_t BootRequest_Crc32(const uint8_t *data, size_t length)
{
  uint32_t crc = 0xFFFFFFFFUL; /**< 尚未最终取反的 CRC 内部状态。 */
  size_t index;                /**< 当前处理的请求主体字节下标。 */
  uint32_t bit;                /**< 当前字节内的反射位迭代下标。 */

  for (index = 0U; index < length; ++index)
  {
    crc ^= data[index];
    for (bit = 0U; bit < 8U; ++bit)
    {
      crc = (crc >> 1U) ^ ((crc & 1U) ? 0xEDB88320UL : 0UL);
    }
  }
  return crc ^ 0xFFFFFFFFUL;
}

/**
 * @brief 在读取共享请求前使对应D-Cache line失效。
 * @Pro 跨复位NOLOAD RAM可能已被另一个程序阶段写入，而当前CPU仍保留旧Cache副本。本函数在D-Cache
 * 开启时丢弃该区域缓存，使随后读取来自物理SRAM；Cache关闭时直接返回，兼容简化APP配置。
 * 1. 检查 D-Cache 是否启用；
 * 2. 启用时使共享请求对应的 Cache line 失效；
 * 3. 返回后读取路径将从物理 SRAM 获得最新内容。
 * @return 无返回值。
 */
static void BootRequest_InvalidateCache(void)
{
  if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U)
  {
    SCB_InvalidateDCache_by_Addr((uint32_t *)&g_boot_request,
                                (int32_t)sizeof(g_boot_request));
  }
}

/**
 * @brief 把APP写入的共享请求从D-Cache清理到物理SRAM。
 * @Pro 软件复位不会替调用者自动把所有脏Cache line写回RAM。本函数在写入请求后执行Cache clean和
 * 数据同步屏障，确保Bootloader复位启动时能够读取完整的新请求，而不是复位前仍滞留在Cache中的数据。
 * 1. 执行前置 DSB，确保共享请求写入已经提交；
 * 2. D-Cache 启用时清理请求区域，把脏数据写回 SRAM；
 * 3. 执行后置 DSB，确保 Cache 清理在系统复位前完成。
 * @return 无返回值。
 */
static void BootRequest_CleanCache(void)
{
  __DSB();
  if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U)
  {
    SCB_CleanDCache_by_Addr((uint32_t *)&g_boot_request,
                           (int32_t)sizeof(g_boot_request));
  }
  __DSB();
}

/**
 * @brief 把volatile共享请求复制到普通RAM快照。
 * @Pro 校验多个字段时应针对同一时刻的数据。本函数先同步Cache，再按32位复制整个结构到局部对象，
 * 后续CRC和字段判断只访问稳定快照，避免直接对volatile对象反复读取造成不一致。
 * 1. 建立 volatile 共享源指针和普通 RAM 目标指针；
 * 2. 使共享请求对应的 Cache line 失效；
 * 3. 按 32 位遍历完整结构并复制到调用者快照。
 * @param copy 接收请求快照的普通RAM结构，调用者必须提供有效地址。
 * @return 无返回值。
 */
static void BootRequest_Read(boot_request_t *copy)
{
  const volatile uint32_t *source = (const volatile uint32_t *)&g_boot_request;
  uint32_t *destination = (uint32_t *)copy;
  size_t index;

  BootRequest_InvalidateCache();
  for (index = 0U; index < (sizeof(*copy) / sizeof(uint32_t)); ++index)
  {
    destination[index] = source[index];
  }
}

/**
 * @brief 判断一份BootRequest快照是否满足完整性合同。
 * @Pro 固定magic只能识别结构类型，无法可靠发现局部损坏。本函数同时核对magic、逐位反码和主体CRC，
 * 只有三者全部匹配才接受请求，从而降低随机RAM值或中断写入被误判为升级命令的风险。
 * 1. 对 crc32 字段之前的请求主体重新计算 CRC；
 * 2. 比较固定 magic 与逐位反码；
 * 3. 比较保存 CRC 与计算 CRC，三项全部通过才返回 true。
 * @param request 待校验的普通RAM快照。
 * @return 请求完整有效时返回true，否则返回false。
 */
static bool BootRequest_CopyIsValid(const boot_request_t *request)
{
  const uint32_t calculated = BootRequest_Crc32(
      (const uint8_t *)request, offsetof(boot_request_t, crc32));

  return (request->magic == BOOT_REQUEST_MAGIC) &&
         (request->magic_inverse == ~BOOT_REQUEST_MAGIC) &&
         (request->crc32 == calculated);
}

/**
 * @brief 查询共享BootRequest是否有效，但不改变其内容。
 * @Pro 该接口用于只读诊断或调试场景：读取快照并执行完整校验，同时保留共享RAM中的请求，使真正的
 * 消费者仍能在稍后读取reason并完成一次性清除。
 * 1. 创建普通 RAM 请求快照；
 * 2. 从共享区复制完整内容；
 * 3. 调用统一完整性校验并返回结果，不清除共享请求。
 * @return 当前共享请求有效时返回true。
 */
bool BootRequest_IsValid(void)
{
  boot_request_t request;
  BootRequest_Read(&request);
  return BootRequest_CopyIsValid(&request);
}

/**
 * @brief 读取有效请求的原因码并立即清除共享请求。
 * @Pro BootRequest只应影响紧随其后的一次启动。本函数验证成功后可选输出reason，然后调用Clear破坏
 * magic和CRC，防止旧请求在后续普通复位时重复生效；校验失败时不修改调用者输出。
 * 1. 读取共享请求的稳定快照；
 * 2. 校验失败时返回 false，且不改写 reason；
 * 3. reason 有效时输出原因码；
 * 4. 清除共享请求并同步 Cache；
 * 5. 返回 true 表示一次性消费完成。
 * @param reason 可选输出地址，非NULL时接收BOOT_REASON_*原因码。
 * @return 成功取得并消费请求时返回true，否则返回false。
 */
bool BootRequest_Consume(uint32_t *reason)
{
  boot_request_t request;
  BootRequest_Read(&request);
  if (!BootRequest_CopyIsValid(&request))
  {
    return false;
  }

  if (reason != NULL)
  {
    *reason = request.reason;
  }
  BootRequest_Clear();
  return true;
}

/**
 * @brief 在APP侧构造并发布一份可跨软复位校验的Bootloader请求。
 * @Pro 在 APP 请求进入 Bootloader 时，先在普通 RAM 中制作一份完整、可校验的请求，再把它写到共享
 * RAM `g_boot_request` 中。本函数读取旧请求决定递增sequence，填写magic、反码、reason和CRC，完整
 * 复制结束后才清理D-Cache，使Bootloader不会读取到只更新了一部分字段的结构。
 * 1. 创建全零临时请求，并读取旧共享请求快照；
 * 2. 填写 magic、反码和调用者原因码；
 * 3. 旧请求有效时递增 sequence，否则从 1 开始；
 * 4. 对 crc32 之前的完整主体计算 CRC；
 * 5. 按 32 位把完整请求复制到共享 RAM；
 * 6. 清理 D-Cache，确保数据在随后系统复位前到达物理 SRAM。
 * @param reason BOOT_REASON_*请求原因码。
 * @return 无返回值；调用者应在本函数完成后执行安全系统复位。
 */
void BootRequest_Set(uint32_t reason)
{
  boot_request_t request = {0};
  boot_request_t previous;
  volatile uint32_t *destination = (volatile uint32_t *)&g_boot_request;
  const uint32_t *source = (const uint32_t *)&request;
  size_t index;

  BootRequest_Read(&previous);
  request.magic = BOOT_REQUEST_MAGIC;
  request.magic_inverse = ~BOOT_REQUEST_MAGIC;
  request.reason = reason;
  request.sequence = BootRequest_CopyIsValid(&previous) ? previous.sequence + 1U : 1U;
  request.crc32 = BootRequest_Crc32((const uint8_t *)&request,
                                   offsetof(boot_request_t, crc32));

  for (index = 0U; index < (sizeof(request) / sizeof(uint32_t)); ++index)
  {
    destination[index] = source[index];
  }
  BootRequest_CleanCache();
}

/**
 * @brief 清空共享BootRequest并把清零结果同步到物理SRAM。
 * @Pro 仅清除局部变量不能取消跨复位请求。本函数逐字清零NOLOAD区域并执行Cache clean，使magic、反码
 * 和CRC同时失效，建立明确的“当前没有待处理请求”状态。
 * 1. 建立指向共享对象的 volatile 32 位目标指针；
 * 2. 遍历并清零 BootRequest 的全部存储单元；
 * 3. 清理 D-Cache，把无请求状态同步到物理 SRAM。
 * @return 无返回值。
 */
void BootRequest_Clear(void)
{
  volatile uint32_t *destination = (volatile uint32_t *)&g_boot_request;
  size_t index;

  for (index = 0U; index < (sizeof(g_boot_request) / sizeof(uint32_t)); ++index)
  {
    destination[index] = 0U;
  }
  BootRequest_CleanCache();
}
