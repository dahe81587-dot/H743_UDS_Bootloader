#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "can_if.h"
#include "iso14229_stm32_fdcan.h"

#define FAKE_QUEUE_SIZE (80U)

static uint32_t s_now_ms;
static can_if_frame_t s_rx[FAKE_QUEUE_SIZE];
static can_if_frame_t s_tx[FAKE_QUEUE_SIZE];
static size_t s_rx_head;
static size_t s_rx_tail;
static size_t s_tx_count;

/**
 * @brief 为ISO-TP主机测试返回可人工推进的毫秒时基。
 * @Pro N_Bs、N_Cr和STmin测试需要精确跨过截止时间，使用真实系统时间会产生不稳定用例。本函数返回
 * s_now_ms，由每个测试直接设置或递增，从而确定性触发等待、发送和超时分支。
 * 1. 读取测试用例控制的模拟 Tick；
 * 2. 原样返回给被测 ISO-TP 定时器。
 * @return 当前模拟毫秒值。
 */
uint32_t UDSMillis(void)
{
  return s_now_ms;
}

/**
 * @brief 模拟iso14229公共发送包装并转调transport函数表。
 * @Pro 被测适配器通常由iso14229通过UDSTpSend调用。该桩保留同样的间接调用边界，把有符号长度转换为
 * 实现需要的size_t，使主机测试覆盖真实函数指针路径而不是直接调用静态IsoTp_Send。
 * 1. 取得 UDSTp_t 中安装的 send 函数指针；
 * 2. 把只读缓冲和有符号长度转换为实现接口类型；
 * 3. 转调被测 send 并原样返回结果。
 * @param handle 被测transport基类句柄。
 * @param buffer 待发送完整payload。
 * @param length payload字节数。
 * @param info 可选寻址信息。
 * @return transport发送函数的返回值。
 */
ssize_t UDSTpSend(UDSTp_t *handle, const uint8_t *buffer, ssize_t length, UDSSDU_t *info)
{
  return handle->send(handle, (uint8_t *)buffer, (size_t)length, info);
}

/**
 * @brief 模拟iso14229公共接收包装并转调transport函数表。
 * @Pro 静态IsoTp_Recv不能从测试文件直接访问，本桩通过UDSTp_t函数表取得完整重组报文，与真实协议栈
 * 的调用方式保持一致，并把容量和地址信息原样传递给被测实现。
 * 1. 取得 UDSTp_t 中安装的 recv 函数指针；
 * 2. 原样传递缓冲、容量和寻址信息；
 * 3. 返回被测接收实现的长度或错误。
 * @param handle 被测transport基类句柄。
 * @param buffer 接收payload的输出缓冲。
 * @param size 输出缓冲容量。
 * @param info 可选寻址信息输出。
 * @return transport接收函数返回的长度、0或负错误值。
 */
ssize_t UDSTpRecv(UDSTp_t *handle, uint8_t *buffer, size_t size, UDSSDU_t *info)
{
  return handle->recv(handle, buffer, size, info);
}

/**
 * @brief 模拟iso14229对transport轮询入口的调用。
 * @Pro 所有接收路由、超时判断和连续帧发送都由poll推进。本桩经函数表调用被测实现，使测试能够观察
 * 标准UDS_TP状态位而不破坏适配器的静态封装。
 * 1. 取得 transport 的 poll 函数指针；
 * 2. 调用被测轮询并返回状态位图。
 * @param handle 被测transport基类句柄。
 * @return transport当前状态位组合。
 */
UDSTpStatus_t UDSTpPoll(UDSTp_t *handle)
{
  return handle->poll(handle);
}

/**
 * @brief 模拟CanIf初始化成功。
 * @Pro ISO-TP单元测试不访问STM32硬件，因此固定返回true，把测试范围限制在传输状态机而非HAL初始化。
 * 1. 不访问任何 STM32 外设；
 * 2. 固定返回 true 满足被测层依赖。
 * @return 始终返回true。
 */
bool CanIf_Init(void) { return true; }

/**
 * @brief 模拟CAN控制器始终处于可运行状态。
 * @Pro 测试中的CAN错误由假队列和断言显式注入，不需要真实bus-off状态，因此该桩保持发送路径开放。
 * 1. 不读取真实 FDCAN 状态；
 * 2. 固定返回 operational=true。
 * @return 始终返回true。
 */
bool CanIf_IsOperational(void) { return true; }

/**
 * @brief 返回全零的模拟CAN统计。
 * @Pro 被测ISO-TP不依赖硬件统计，但链接时需要完整CanIf接口。本桩清零调用者结构，避免未初始化数据
 * 影响测试结果。
 * 1. 取得调用者统计输出地址；
 * 2. 清零完整结构，返回确定的无错误统计。
 * @param stats 统计输出结构。
 * @return 无返回值。
 */
void CanIf_GetStats(can_if_stats_t *stats) { memset(stats, 0, sizeof(*stats)); }

/**
 * @brief 从模拟接收队列取出下一帧。
 * @Pro 该桩复现CanIf主循环消费语义：队列为空返回false，否则按注入顺序复制一帧并推进tail，使被测
 * ProcessIncoming可以一次取尽多帧并验证重组、乱序及超时行为。
 * 1. 比较 head 与 tail，队列为空时返回 false；
 * 2. 按 tail 顺序复制下一帧；
 * 3. 循环推进 tail 并返回 true。
 * @param frame 接收帧输出地址。
 * @return 取到帧返回true，队列为空返回false。
 */
bool CanIf_Receive(can_if_frame_t *frame)
{
  if (s_rx_tail == s_rx_head) return false;
  *frame = s_rx[s_rx_tail++ % FAKE_QUEUE_SIZE];
  return true;
}

/**
 * @brief 把被测ISO-TP发出的CAN帧保存到模拟发送数组。
 * @Pro 主机没有真实CAN控制器，本桩记录每一帧及顺序，让用例检查SF、FF、CF、FC内容和SN回绕；队列
 * 容量通过断言保护，成功记录后模拟HAL已接管帧。
 * 1. 断言模拟发送数组仍有空位；
 * 2. 把完整 CAN 帧复制到下一发送槽；
 * 3. 递增发送计数并返回 true。
 * @param frame 被测代码提交的CAN帧。
 * @return 始终返回true。
 */
bool CanIf_Transmit(const can_if_frame_t *frame)
{
  assert(s_tx_count < FAKE_QUEUE_SIZE);
  s_tx[s_tx_count++] = *frame;
  return true;
}

/**
 * @brief 把假时钟和收发队列恢复到空闲初态。
 * @Pro 每个测试必须相互独立。本函数统一清零时间、队列索引、发送计数和帧存储，避免前一用例的FC、
 * 超时或已发送帧影响下一用例断言。
 * 1. 清零模拟 Tick、收发索引和发送计数；
 * 2. 清零收发帧数组；
 * 3. 返回一个完全独立的测试初态。
 * @return 无返回值。
 */
static void reset_fake(void)
{
  s_now_ms = 0U;
  s_rx_head = 0U;
  s_rx_tail = 0U;
  s_tx_count = 0U;
  memset(s_rx, 0, sizeof(s_rx));
  memset(s_tx, 0, sizeof(s_tx));
}

/**
 * @brief 向模拟CanIf接收队列注入一帧Tester报文。
 * @Pro 用例只需要描述8字节ISO-TP内容，不应重复填写固定ID和DLC。本函数创建0x7E0、长度8的接收帧并
 * 按顺序放入假队列，供下一次poll统一处理。
 * 1. 在模拟接收队列取得下一槽位；
 * 2. 填写固定请求 ID 和 8 字节长度；
 * 3. 复制调用者给出的 N_PDU 数据。
 * @param data 要注入的8字节CAN payload。
 * @return 无返回值。
 */
static void inject(const uint8_t data[8])
{
  can_if_frame_t *frame = &s_rx[s_rx_head++ % FAKE_QUEUE_SIZE];
  frame->id = CAN_IF_REQUEST_ID;
  frame->length = 8U;
  memcpy(frame->data, data, 8U);
}

/**
 * @brief 验证合法SingleFrame能够被识别、重组和交付。
 * @Pro 用例注入包含0x22请求的三字节SF，先确认poll报告接收完成，再确认recv返回精确长度及原始payload，
 * 覆盖最常用的短UDS请求路径。
 * 1. 重置假环境并初始化 transport；
 * 2. 注入三字节 0x22 SingleFrame；
 * 3. 轮询并断言接收完成状态；
 * 4. 取出完整 payload，检查长度和逐字节内容。
 * @return 无返回值；失败通过assert终止。
 */
static void test_single_frame_receive(void)
{
  iso14229_stm32_fdcan_t tp;
  uint8_t output[16];
  uint8_t input[8] = {0x03, 0x22, 0xF1, 0x90, 0, 0, 0, 0};
  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  inject(input);
  assert((UDSTpPoll(&tp.base) & UDS_TP_RECV_COMPLETE) != 0U);
  assert(UDSTpRecv(&tp.base, output, sizeof(output), NULL) == 3);
  assert(memcmp(output, &input[1], 3U) == 0);
}

/**
 * @brief 验证0、1、2字节边界在ISO-TP发送和接收中的行为。
 * @Pro 零长度必须被发送接口拒绝，而最短合法SF不能因长度判断错误被丢弃。本用例同时检查1字节发送PCI
 * 以及1、2字节接收结果，防止边界修正破坏TesterPresent和SessionControl等短服务。
 * 1. 初始化测试环境并验证零长度发送被拒绝；
 * 2. 发送一字节报文并检查 SF PCI 长度；
 * 3. 分别注入一字节与二字节 SF；
 * 4. 轮询并断言两种最短合法长度均被正确交付。
 * @return 无返回值；失败通过assert终止。
 */
static void test_small_lengths(void)
{
  iso14229_stm32_fdcan_t tp;
  uint8_t output[8];
  uint8_t sf1[8] = {0x01, 0x3E, 0, 0, 0, 0, 0, 0};
  uint8_t sf2[8] = {0x02, 0x10, 0x01, 0, 0, 0, 0, 0};
  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  assert(UDSTpSend(&tp.base, output, 0U, NULL) == -1);
  assert(UDSTpSend(&tp.base, sf1, 1U, NULL) == 1);
  assert(s_tx[0].data[0] == 0x01U);
  inject(sf1);
  (void)UDSTpPoll(&tp.base);
  assert(UDSTpRecv(&tp.base, output, sizeof(output), NULL) == 1);
  inject(sf2);
  (void)UDSTpPoll(&tp.base);
  assert(UDSTpRecv(&tp.base, output, sizeof(output), NULL) == 2);
}

/**
 * @brief 验证多帧接收、FC响应、数据拼接和错误SN拒绝。
 * @Pro 用例先以FF加两个CF重组20字节并核对每个字节，同时检查ECU返回的CTS、BS和STmin；随后重新
 * 初始化并注入错误SN，要求transport报告SEQUENCE错误，证明缺帧或乱序不会生成错误UDS报文。
 * 1. 注入 FF 并检查 ECU 返回 CTS、BlockSize 和 STmin；
 * 2. 注入两个合法 CF，重组并逐字节检查 20 字节 payload；
 * 3. 重置环境后再次注入 FF；
 * 4. 注入错误 SN 的 CF；
 * 5. 断言 transport 报告 SEQUENCE 错误。
 * @return 无返回值；失败通过assert终止。
 */
static void test_multi_frame_receive_and_sequence(void)
{
  iso14229_stm32_fdcan_t tp;
  uint8_t output[32];
  uint8_t ff[8] = {0x10, 0x14, 0, 1, 2, 3, 4, 5};
  uint8_t cf1[8] = {0x21, 6, 7, 8, 9, 10, 11, 12};
  uint8_t cf2[8] = {0x22, 13, 14, 15, 16, 17, 18, 19};
  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  inject(ff);
  assert((UDSTpPoll(&tp.base) & UDS_TP_RECV_COMPLETE) == 0U);
  assert(s_tx_count == 1U && s_tx[0].data[0] == 0x30U);
  assert(s_tx[0].data[1] == ISO_TP_BLOCK_SIZE);
  assert(s_tx[0].data[2] == ISO_TP_STMIN_MS);
  inject(cf1);
  inject(cf2);
  assert((UDSTpPoll(&tp.base) & UDS_TP_RECV_COMPLETE) != 0U);
  assert(UDSTpRecv(&tp.base, output, sizeof(output), NULL) == 20);
  for (size_t i = 0; i < 20U; i++) assert(output[i] == i);

  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  inject(ff);
  (void)UDSTpPoll(&tp.base);
  cf1[0] = 0x22U;
  inject(cf1);
  assert((UDSTpPoll(&tp.base) & UDS_TP_ERR) != 0U);
  assert(IsoTpStm32Fdcan_GetLastError(&tp) == ISO_TP_ERROR_SEQUENCE);
}

/**
 * @brief 验证N_Cr接收超时和超长FF Overflow处理。
 * @Pro 第一部分在FF后直接把假时钟推进到N_Cr截止点，确认未收到CF时报告TIMEOUT；第二部分声明257字节
 * 超出静态容量的FF，确认返回FC Overflow并进入错误状态，覆盖两类不能继续重组的异常路径。
 * 1. 注入合法 FF 后把时钟推进到 N_Cr 截止点；
 * 2. 断言未收到 CF 时报告 TIMEOUT；
 * 3. 重置环境并注入声明 257 字节的 FF；
 * 4. 断言 transport 报错且 ECU 发送 FC Overflow。
 * @return 无返回值；失败通过assert终止。
 */
static void test_receive_timeout_and_overflow(void)
{
  iso14229_stm32_fdcan_t tp;
  uint8_t ff[8] = {0x10, 0x14, 0, 1, 2, 3, 4, 5};
  uint8_t too_long[8] = {0x11, 0x01, 0, 1, 2, 3, 4, 5};
  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  inject(ff);
  (void)UDSTpPoll(&tp.base);
  s_now_ms = ISO_TP_N_CR_MS;
  assert((UDSTpPoll(&tp.base) & UDS_TP_ERR) != 0U);
  assert(IsoTpStm32Fdcan_GetLastError(&tp) == ISO_TP_ERROR_TIMEOUT);

  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  inject(too_long);
  assert((UDSTpPoll(&tp.base) & UDS_TP_ERR) != 0U);
  assert(s_tx_count == 1U && s_tx[0].data[0] == 0x32U);
}

/**
 * @brief 验证静态ISO-TP缓冲允许精确接收256字节上限。
 * @Pro 该用例生成完整FF/CF序列并让4位SN多次回绕，最终要求recv返回256且逐字节匹配；它证明上限值
 * 可用，同时与257字节拒绝用例共同锁定缓冲边界，防止off-by-one回归。
 * 1. 初始化 transport 并注入声明 256 字节的 FF；
 * 2. 按剩余长度生成全部 CF，并让 4 位 SN 自然回绕；
 * 3. 周期轮询直到报文完整；
 * 4. 取出 256 字节 payload 并逐字节核对。
 * @return 无返回值；失败通过assert终止。
 */
static void test_exact_256_receive(void)
{
  iso14229_stm32_fdcan_t tp;
  uint8_t output[256];
  uint8_t ff[8] = {0x11, 0x00, 0, 1, 2, 3, 4, 5};
  size_t offset = 6U;
  uint8_t sn = 1U;
  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  inject(ff);
  (void)UDSTpPoll(&tp.base);
  while (offset < sizeof(output))
  {
    uint8_t cf[8] = {0};
    size_t chunk = (sizeof(output) - offset < 7U) ? sizeof(output) - offset : 7U;
    cf[0] = (uint8_t)(0x20U | sn);
    for (size_t i = 0; i < chunk; i++) cf[1U + i] = (uint8_t)(offset + i);
    inject(cf);
    offset += chunk;
    sn = (uint8_t)((sn + 1U) & 0x0FU);
  }
  assert((UDSTpPoll(&tp.base) & UDS_TP_RECV_COMPLETE) != 0U);
  assert(UDSTpRecv(&tp.base, output, sizeof(output), NULL) == 256);
  for (size_t i = 0; i < sizeof(output); i++) assert(output[i] == (uint8_t)i);
}

/**
 * @brief 验证多帧发送及CF Sequence Number从0xF回绕到0。
 * @Pro 用例发送120字节响应，注入允许连续发送的FC并逐毫秒推进poll，最后检查发送帧总数以及相邻CF的
 * SN=0xF和0x0，证明长响应能在STmin约束下结束且序号回绕符合ISO-TP。
 * 1. 构造 120 字节可预测响应并启动多帧发送；
 * 2. 检查 FF 后注入允许连续发送的 CTS；
 * 3. 逐毫秒推进 poll，直到全部 CF 发完；
 * 4. 检查总帧数及 SN 从 0xF 回绕到 0x0 的相邻帧。
 * @return 无返回值；失败通过assert终止。
 */
static void test_transmit_and_sn_wrap(void)
{
  iso14229_stm32_fdcan_t tp;
  uint8_t payload[120];
  uint8_t fc[8] = {0x30, 0x00, 0x01, 0, 0, 0, 0, 0};
  for (size_t i = 0; i < sizeof(payload); i++) payload[i] = (uint8_t)i;
  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  assert(UDSTpSend(&tp.base, payload, sizeof(payload), NULL) == (ssize_t)sizeof(payload));
  assert(s_tx_count == 1U && (s_tx[0].data[0] & 0xF0U) == 0x10U);
  inject(fc);
  (void)UDSTpPoll(&tp.base);
  for (unsigned i = 0; i < 20U && tp.tx_in_progress; i++)
  {
    s_now_ms++;
    (void)UDSTpPoll(&tp.base);
  }
  assert(!tp.tx_in_progress);
  assert(s_tx_count == 18U);
  assert((s_tx[15].data[0] & 0x0FU) == 0x0FU);
  assert((s_tx[16].data[0] & 0x0FU) == 0x00U);
}

/**
 * @brief 验证发送长度上限和等待FC的N_Bs超时。
 * @Pro 用例要求257字节在产生任何CAN帧前被拒绝，256字节能够正确编码FF长度；另以8字节多帧发送但
 * 不注入FC，把时钟推进到N_Bs后检查TIMEOUT，覆盖发送方向最关键的容量和等待保护。
 * 1. 验证 257 字节发送在产生 CAN 帧前被拒绝；
 * 2. 验证 256 字节能够正确编码 12 位 FF 长度；
 * 3. 重置后发送 8 字节多帧响应但不注入 FC；
 * 4. 推进到 N_Bs 截止点并断言 TIMEOUT。
 * @return 无返回值；失败通过assert终止。
 */
static void test_send_bounds_and_fc_timeout(void)
{
  iso14229_stm32_fdcan_t tp;
  uint8_t payload[257] = {0};
  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  assert(UDSTpSend(&tp.base, payload, 257U, NULL) == -1);
  assert(s_tx_count == 0U);
  assert(UDSTpSend(&tp.base, payload, 256U, NULL) == 256);
  assert((s_tx[0].data[0] & 0xF0U) == 0x10U && s_tx[0].data[1] == 0x00U);
  reset_fake();
  IsoTpStm32Fdcan_Init(&tp);
  assert(UDSTpSend(&tp.base, payload, 8U, NULL) == 8);
  s_now_ms = ISO_TP_N_BS_MS;
  assert((UDSTpPoll(&tp.base) & UDS_TP_ERR) != 0U);
  assert(IsoTpStm32Fdcan_GetLastError(&tp) == ISO_TP_ERROR_TIMEOUT);
}

/**
 * @brief 顺序执行全部ISO-TP主机回归用例。
 * @Pro 该入口把单帧、短长度、多帧、乱序、超时、溢出、256字节上限、发送SN回绕和FC超时组成固定
 * 测试集；只有全部assert通过才打印PASS并返回0，供run_tests.ps1作为阶段验收门槛。
 * 1. 顺序运行单帧与短长度边界用例；
 * 2. 运行多帧重组、乱序、N_Cr 和 Overflow 用例；
 * 3. 运行 256 字节边界、发送 SN 回绕和 N_Bs 用例；
 * 4. 全部断言通过后输出 PASS 并返回 0。
 * @return 全部用例通过返回0。
 */
int main(void)
{
  test_single_frame_receive();
  test_small_lengths();
  test_multi_frame_receive_and_sequence();
  test_receive_timeout_and_overflow();
  test_exact_256_receive();
  test_transmit_and_sn_wrap();
  test_send_bounds_and_fc_timeout();
  puts("ISO-TP host tests: PASS");
  return 0;
}
