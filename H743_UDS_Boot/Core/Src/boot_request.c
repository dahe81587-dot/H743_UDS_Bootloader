#include "boot_request.h"
#include "stm32h7xx_hal.h"
#include <stddef.h>

__attribute__((section(".boot_request"), used, aligned(32)))
volatile boot_request_t g_boot_request;

/**
 * @brief 计算 BootRequest 使用的 CRC-32/ISO-HDLC。
 * @Pro 共享请求可能在复位边界遭遇半写入或 RAM 数据破坏，仅检查 magic 不能证明全部字段一致。本函数
 * 对调用者指定的请求主体逐字节、逐位计算 CRC-32/ISO-HDLC，结果由写入端保存并由消费端重新计算。
 * 1. 使用 0xFFFFFFFF 初始化 CRC 状态；
 * 2. 逐字节把输入异或到 CRC 低位；
 * 3. 每个字节执行 8 次反射移位及条件多项式异或；
 * 4. 对最终状态执行异或并返回标准 CRC 值。
 * @param data 输入字节数组。
 * @param length 输入长度，不包含 crc32 字段自身。
 * @return 最终 CRC32。
 */
static uint32_t BootRequest_Crc32(const uint8_t *data, size_t length)
{
  uint32_t crc = 0xFFFFFFFFUL; /**< 尚未执行最终异或的 CRC 内部状态。 */
  size_t index;                /**< 当前处理的输入字节下标。 */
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
 * @brief 写 RAM 前使 BootRequest 地址对应的 D-Cache line 失效。
 * @return 无返回值。
 * @Pro Boot 读取请求前，丢弃 Cache 中可能过期的旧副本，强制从真实 RAM 重新读。
 * 1. 查询 Cortex-M7 D-Cache 是否处于启用状态；
 * 2. 启用时使 g_boot_request 覆盖的 Cache line 失效，关闭时无需执行维护；
 * 3. 返回后由读取函数从物理 SRAM 获取最新请求内容。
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
 * @brief 写 RAM 后把 BootRequest 对应 D-Cache line 清理到物理 SRAM。
 * @return 无返回值。
 * @note DSB 保证跨复位请求在 NVIC_SystemReset() 前真正可见。
 * @Pro APP 写 g_boot_request 时，数据有可能先只写到 CPU 的高速 Cache 中
 * 		把 D-Cache 中最新的数据，强制写回真实 RAM
 * 1. 先执行 DSB，确保此前对共享请求的所有写操作已经提交；
 * 2. D-Cache 启用时清理 g_boot_request 对应 Cache line，把脏数据写回 SRAM；
 * 3. 再执行一次 DSB，保证 Cache 清理在后续系统复位或读取前完成。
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
 * @brief 从 volatile NOLOAD RAM 按 32 位复制一份稳定快照。
 * @Pro 多字段完整性检查必须基于同一份稳定数据，不能在计算过程中反复读取可变的共享对象。本函数先
 * 同步 Cache，再按结构的 32 位存储单元复制到普通 RAM，供后续 magic、反码和 CRC 统一校验。
 * 1. 建立共享源指针、普通 RAM 目标指针和循环下标；
 * 2. 使共享请求对应的 D-Cache 内容失效；
 * 3. 按 32 位遍历整个结构并复制，得到调用者可稳定检查的快照。
 * @param copy 普通 RAM 输出结构。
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
 * @brief 校验一份普通 RAM BootRequest 快照。
 * @Pro 只有完整合同通过才能把 RAM 内容解释为 APP 的升级请求。本函数重新计算 crc32 字段之前的主体
 * 校验值，并联合检查固定 magic 与其逐位反码，降低随机数据和局部破坏被误接受的风险。
 * 1. 对请求主体重新计算 CRC-32/ISO-HDLC；
 * 2. 依次比较 magic、magic 反码和保存的 CRC；
 * 3. 三项全部一致时返回 true，任一不符时返回 false。
 * @param request 待验证结构。
 * @return magic、反码和 CRC 全部正确时返回 true。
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
 * @brief 查询共享 BootRequest 是否有效但不消费。
 * @Pro 调试或启动预检查有时只需要了解请求是否存在，不能提前破坏一次性消息。本函数读取稳定快照并
 * 复用统一完整性检查，整个查询过程不清除共享 RAM。
 * 1. 在普通 RAM 中创建请求快照；
 * 2. 从共享 NOLOAD 区读取完整内容；
 * 3. 调用统一校验函数并直接返回有效性结果。
 * @return 有效返回 true。
 */
bool BootRequest_IsValid(void)
{
  boot_request_t request;
  BootRequest_Read(&request);
  return BootRequest_CopyIsValid(&request);
}

/**
 * @brief 校验、输出原因并立即清除一次性 BootRequest。
 * 1. 获取reason，并清除本次请求
 * @param reason 可选原因输出指针。
 * @return 成功消费返回 true，无有效请求返回 false。
 * @Pro 输出reason，来源共享RAM；输出true或false，校验是否copy成功，影响reason；
 * 1. 从共享 RAM 读取一份稳定请求快照；
 * 2. 校验 magic、反码和 CRC，失败时立即返回 false 且不改写 reason；
 * 3. reason 指针有效时输出请求中的原因码；
 * 4. 清除共享请求，使同一请求不能被后续复位再次消费；
 * 5. 返回 true 表示原因读取与一次性消费已经完成。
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
 * @brief 构造带反码、递增序号和 CRC 的跨复位请求。
 * 1.输入reason，写入一份新的 Boot 请求
 * @param reason BOOT_REASON_* 原因码。
 * @return 无返回值。
 * @pro
 * 1. 创建全 0 的临时请求
 * 2. 读取旧请求，得到旧序号
 * 3. 填写 Magic、反码、原因码、序号
 * 4. 对已填写内容计算 CRC32
 * 5. 将完整请求复制到共享 RAM
 * 6. 清理 D-Cache，确保数据可被 Bootloader 看见
 * 7. 调用者随后执行系统复位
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
  /* 三目运算符：旧请求有效则序号+1，否则从1开始。 */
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
 * @brief 清零共享请求并同步 D-Cache，保证请求只消费一次。
 * 1. 删除/失效当前 Boot 请求
 * @Pro 已处理或不可信的 BootRequest 必须同时破坏 magic、反码和 CRC，才能阻止后续普通复位重复留守。
 * 本函数按 32 位清空整个 NOLOAD 对象，再把结果强制写回物理 SRAM。
 * 1. 建立指向共享对象的 volatile 32 位目标指针；
 * 2. 遍历结构全部存储单元并写零；
 * 3. 清理 D-Cache，确保清零结果跨复位可见。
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
