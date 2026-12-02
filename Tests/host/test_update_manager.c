#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "boot_contract.h"
#include "crc32.h"
#include "flash_if.h"
#include "image_manager.h"
#include "update_manager.h"

/** 主机测试只模拟前 256 字节 APP，足以覆盖跨 Flash Word 拼包。 */
static uint8_t s_fake_app[256];

/** 记录逻辑擦除调用次数，验证 APP 14 扇区加元数据 1 扇区。 */
static uint32_t s_erase_calls;

/** 记录最终提交是否发生。 */
static bool s_commit_called;

/**
 * @brief 主机桩：擦除一个 APP 逻辑扇区。
 * @Pro 测试不应访问真实H743 Flash，但必须确认UpdateManager准确推进14个APP擦除步骤。本桩断言逻辑
 * 扇区没有越界并累计调用次数，以可观察方式替代HAL擦除成功结果。
 * 1. 断言逻辑扇区号位于 APP 允许范围；
 * 2. 累计 APP 擦除调用次数；
 * 3. 返回模拟成功结果。
 * @param logical_sector 预期为 0..13。
 * @return 始终成功。
 */
flash_if_result_t FlashIf_EraseAppSector(uint32_t logical_sector)
{
  assert(logical_sector < FLASH_IF_APP_SECTOR_COUNT);
  ++s_erase_calls;
  return FLASH_IF_OK;
}

/**
 * @brief 主机桩：擦除元数据并把模拟 APP 恢复为擦除值。
 * @Pro UpdateManager的第15步应擦除元数据。本桩增加同一擦除计数并把模拟APP数组填成0xFF，既建立
 * 后续写入测试的真实擦除初态，也证明元数据步骤确实在APP扇区之后执行。
 * 1. 累计元数据擦除调用；
 * 2. 把模拟 APP 数组全部恢复为 0xFF；
 * 3. 返回模拟成功结果。
 * @return 始终成功。
 */
flash_if_result_t FlashIf_EraseMetadataSector(void)
{
  ++s_erase_calls;
  memset(s_fake_app, 0xFF, sizeof(s_fake_app));
  return FLASH_IF_OK;
}

/**
 * @brief 主机桩：把一个 APP Flash Word 写入模拟数组。
 * @Pro 该桩保留生产Flash接口的32字节写入粒度和地址换算，先检查目标是否完整落在模拟APP范围，再
 * 复制数据；它用于验证UpdateManager跨UDS块拼包后生成的地址与内容，不模拟HAL电气行为。
 * 1. 检查 MCU 地址能完整映射到模拟 APP 数组；
 * 2. 越界时返回参数错误；
 * 3. 计算数组偏移并复制一个 32 字节 Flash Word；
 * 4. 返回模拟成功结果。
 * @param address MCU APP 地址。
 * @param data 32 字节源数据。
 * @return 越界返回参数错误，否则成功。
 */
flash_if_result_t FlashIf_ProgramAppFlashWord(
    uint32_t address,
    const uint8_t data[FLASH_IF_FLASH_WORD_SIZE_BYTES])
{
  size_t offset; /**< MCU APP 地址换算到 s_fake_app 的数组下标。 */

  if ((address < APP_FLASH_BASE_ADDRESS) ||
      ((address - APP_FLASH_BASE_ADDRESS) >
       (sizeof(s_fake_app) - FLASH_IF_FLASH_WORD_SIZE_BYTES)))
  {
    return FLASH_IF_INVALID_ARGUMENT;
  }

  offset = address - APP_FLASH_BASE_ADDRESS;
  memcpy(&s_fake_app[offset], data, FLASH_IF_FLASH_WORD_SIZE_BYTES);
  return FLASH_IF_OK;
}

/**
 * @brief 未被本测试路径直接使用的元数据编程桩。
 * @Pro ImageManager_Commit在真实工程会调用元数据写接口，但本测试用自定义Commit桩直接观察最终提交。
 * 仍提供该函数以满足链接接口，并显式忽略参数，避免测试无意中依赖未模拟的元数据存储。
 * 1. 显式忽略元数据地址和内容参数；
 * 2. 返回成功，仅用于满足链接合同。
 * @param address 被忽略的元数据地址。
 * @param data 被忽略的32字节数据。
 * @return 始终成功。
 */
flash_if_result_t FlashIf_ProgramMetadataFlashWord(
    uint32_t address,
    const uint8_t data[FLASH_IF_FLASH_WORD_SIZE_BYTES])
{
  (void)address;
  (void)data;
  return FLASH_IF_OK;
}

/**
 * @brief 模拟主机环境中的Flash Cache同步接口。
 * @Pro PC数组不存在Cortex-M7 D/I-Cache一致性问题，因此本桩不执行动作，只保留与生产代码相同的调用
 * 签名，使ImageManager和UpdateManager无需测试专用条件编译。
 * 1. 显式忽略模拟地址；
 * 2. 显式忽略同步长度并立即返回。
 * @param address 被忽略的模拟地址。
 * @param length 被忽略的同步长度。
 * @return 无返回值。
 */
void FlashIf_SynchronizeRead(uint32_t address, size_t length)
{
  (void)address;
  (void)length;
}

/**
 * @brief 返回模拟Flash驱动的最近HAL错误。
 * @Pro 当前假Flash只通过返回枚举表示失败，不模拟HAL寄存器错误位，因此固定返回0；这让ERROR状态测试
 * 能正常读取状态快照，同时明确其不覆盖真实HAL错误报告。
 * 1. 不访问主机不存在的 HAL Flash 错误寄存器；
 * 2. 固定返回零错误快照。
 * @return 始终返回0。
 */
uint32_t FlashIf_GetLastHalError(void)
{
  return 0U;
}

/**
 * @brief 为UpdateManager初始化提供擦除态元数据快照。
 * @Pro 测试要验证没有旧有效镜像时update_counter从1开始。本桩把输出填为0xFF并返回读取成功，把“可
 * 读取但内容无效”与读取接口失败区分开。
 * 1. 把输出元数据全部填为 Flash 擦除值 0xFF；
 * 2. 返回读取成功，让后续验证函数决定其无效。
 * @param metadata 元数据输出结构。
 * @return 始终返回IMAGE_MANAGER_OK。
 */
image_manager_result_t ImageManager_ReadMetadata(image_metadata_t *metadata)
{
  memset(metadata, 0xFF, sizeof(*metadata));
  return IMAGE_MANAGER_OK;
}

/**
 * @brief 模拟擦除态元数据验证失败。
 * @Pro 与ReadMetadata桩配合，本函数固定报告METADATA_INVALID，使UpdateManager走首次升级分支并把下一
 * 计数设为1，而不是从随机旧数据递增。
 * 1. 显式忽略擦除态元数据内容；
 * 2. 固定返回 METADATA_INVALID，驱动首次升级分支。
 * @param metadata 被忽略的元数据快照。
 * @return 始终返回IMAGE_MANAGER_METADATA_INVALID。
 */
image_manager_result_t ImageManager_ValidateMetadata(const image_metadata_t *metadata)
{
  (void)metadata;
  return IMAGE_MANAGER_METADATA_INVALID;
}

/**
 * @brief 为未覆盖的已提交镜像CRC接口提供链接桩。
 * @Pro 本测试关注“RAM首块+模拟Flash尾部”的待提交CRC，不应误走完整Flash镜像接口。本桩固定返回参数
 * 错误；若未来代码意外调用它，测试会通过上层结果暴露路径变化。
 * 1. 显式忽略镜像长度和输出指针；
 * 2. 返回参数错误，标记该路径不属于本测试范围。
 * @param image_size 被忽略的镜像长度。
 * @param calculated_crc 被忽略的输出地址。
 * @return 始终返回IMAGE_MANAGER_INVALID_ARGUMENT。
 */
image_manager_result_t ImageManager_CalculateApplicationCrc(size_t image_size,
                                                            uint32_t *calculated_crc)
{
  (void)image_size;
  (void)calculated_crc;
  return IMAGE_MANAGER_INVALID_ARGUMENT;
}

/**
 * @brief 主机桩：按真实算法组合 RAM 首块和模拟 Flash 尾部计算 CRC。
 * @Pro 单槽设计在提交前故意把前32字节留在RAM。本桩使用与生产代码相同的流式CRC顺序，先累加调用者
 * 首块，再累加模拟数组尾部，使测试能够验证不同0x36分块方式最终得到同一完整镜像CRC。
 * 1. 断言完整镜像长度未超过模拟 APP 容量；
 * 2. 用标准初值累计 RAM 中的首 32 字节；
 * 3. 从中间状态继续累计模拟 Flash 尾部；
 * 4. 执行最终异或并写入输出参数；
 * 5. 返回模拟计算成功。
 * @param first_flash_word RAM中的前32字节。
 * @param image_size 完整有效镜像长度。
 * @param calculated_crc CRC输出地址。
 * @return 始终返回IMAGE_MANAGER_OK。
 */
image_manager_result_t ImageManager_CalculatePendingImageCrc(
    const uint8_t first_flash_word[FLASH_IF_FLASH_WORD_SIZE_BYTES],
    size_t image_size,
    uint32_t *calculated_crc)
{
  uint32_t state; /**< 跨首块和尾部连续传递的 CRC 内部状态。 */

  assert(image_size <= sizeof(s_fake_app));
  state = Crc32_Update(CRC32_ISO_HDLC_INITIAL_VALUE,
                       first_flash_word,
                       FLASH_IF_FLASH_WORD_SIZE_BYTES);
  state = Crc32_Update(state,
                       &s_fake_app[FLASH_IF_FLASH_WORD_SIZE_BYTES],
                       image_size - FLASH_IF_FLASH_WORD_SIZE_BYTES);
  *calculated_crc = Crc32_Finalize(state);
  return IMAGE_MANAGER_OK;
}

/**
 * @brief 主机桩：模拟最终提交，把首 Flash Word 写入数组。
 * @Pro 真正ImageManager会先写元数据再写首块；状态机测试只需证明Commit在验证成功后被调用一次。
 * 本桩断言升级计数、复制首块并置s_commit_called，使正确CRC和错误CRC两条路径都能检查是否发生提交。
 * 1. 忽略本用例不重复验证的长度、CRC 和版本参数；
 * 2. 断言首次升级计数为 1；
 * 3. 把延迟首块复制到模拟 APP 起始位置；
 * 4. 置位提交观察标志并返回成功。
 * @param image_size 被测状态机提交的镜像长度，本桩不重复验证。
 * @param image_crc32 被测状态机提交的CRC，本桩不重复验证。
 * @param app_version 被测状态机提交的版本，本桩不重复验证。
 * @param update_counter 预期为首次升级计数1。
 * @param first_flash_word 待最终写入的APP前32字节。
 * @return 始终返回IMAGE_MANAGER_OK。
 */
image_manager_result_t ImageManager_Commit(
    size_t image_size,
    uint32_t image_crc32,
    uint32_t app_version,
    uint32_t update_counter,
    const uint8_t first_flash_word[FLASH_IF_FLASH_WORD_SIZE_BYTES])
{
  (void)image_size;
  (void)image_crc32;
  (void)app_version;
  assert(update_counter == 1U);
  memcpy(s_fake_app, first_flash_word, FLASH_IF_FLASH_WORD_SIZE_BYTES);
  s_commit_called = true;
  return IMAGE_MANAGER_OK;
}

/**
 * @brief 为未使用的APP启动有效性接口提供链接桩。
 * @Pro UpdateManager测试不负责启动判定，因此固定返回false，确保测试不会把模拟数组误认为已提交镜像。
 * 1. 不读取模拟 APP 或元数据；
 * 2. 固定返回 false 以满足链接合同。
 * @return 始终返回false。
 */
bool ImageManager_IsApplicationValid(void)
{
  return false;
}

/**
 * @brief 构造一个带合法 H743 MSP/Reset_Handler 的 70 字节测试镜像。
 * @Pro 70字节镜像同时跨越两个完整Flash Word并留下6字节尾块，能够覆盖首块延迟、整块写入和0xFF填充。
 * 本函数先生成可预测payload，再覆盖合法MSP和带Thumb位的Reset_Handler，使最终Commit不会因向量格式
 * 与被测拼包行为无关地失败。
 * 1. 生成长度固定、内容可预测的 70 字节 payload；
 * 2. 在前四字节写入合法 H743 初始 MSP；
 * 3. 在第二个向量位置写入带 Thumb 位且位于镜像内的 Reset_Handler。
 * @param image 输出镜像数组。
 * @return 无返回值。
 */
static void BuildTestImage(uint8_t image[70])
{
  const uint32_t initial_msp = 0x24010000UL;
  const uint32_t reset_handler = APP_FLASH_BASE_ADDRESS + 65U;
  size_t index;

  for (index = 0U; index < 70U; ++index)
  {
    image[index] = (uint8_t)(index * 3U + 1U);
  }
  memcpy(&image[0], &initial_msp, sizeof(initial_msp));
  memcpy(&image[4], &reset_handler, sizeof(reset_handler));
}

/**
 * @brief 执行 CRC 标准向量、完整提交及错误长度/CRC 状态机测试。
 * @Pro 测试入口先用标准向量锁定CRC参数，再执行15步擦除、错误下载地址拒绝、5/37/28字节分块写入、
 * 首块未提前提交、正确CRC提交和错误CRC禁止提交。该组合直接验证单槽可恢复状态机的核心软件不变量，
 * 但不替代真实H743 Flash、Cache和掉电试验。
 * 1. 用“123456789”锁定 CRC-32/ISO-HDLC 标准参数；
 * 2. 构造测试镜像并计算期望 CRC；
 * 3. 推进 15 步擦除并验证地址范围拒绝；
 * 4. 以 5/37/28 字节分块下载，检查首块仍未提交而尾部已写入；
 * 5. 验证正确 CRC 后提交首块并比较完整镜像；
 * 6. 重建事务并注入错误 CRC，确认进入 ERROR 且禁止提交；
 * 7. 检查失败历史跨下一轮擦除保留，最后输出 PASS。
 * @return 进程成功返回 0；任何断言失败都会终止。
 */
int main(void)
{
  static const uint8_t crc_vector[] = "123456789";
  uint8_t image[70];
  uint32_t expected_crc;
  uint32_t step;
  update_status_t status;

  assert(Crc32_Calculate(crc_vector, sizeof(crc_vector) - 1U) == 0xCBF43926UL);
  BuildTestImage(image);
  expected_crc = Crc32_Calculate(image, sizeof(image));

  UpdateManager_Init();
  assert(UpdateManager_GetState() == UPDATE_STATE_IDLE);
  assert(UpdateManager_StartErase() == UPDATE_RESULT_PENDING);
  for (step = 0U; step < (FLASH_IF_APP_SECTOR_COUNT + 1U); ++step)
  {
    UpdateManager_Task();
  }
  assert(s_erase_calls == 15U);
  assert(UpdateManager_GetState() == UPDATE_STATE_ERASED);

  assert(UpdateManager_BeginDownload(APP_FLASH_BASE_ADDRESS + 32U,
                                     sizeof(image)) == UPDATE_RESULT_RANGE_ERROR);
  assert(UpdateManager_BeginDownload(APP_FLASH_BASE_ADDRESS,
                                     sizeof(image)) == UPDATE_RESULT_OK);

  assert(UpdateManager_Write(&image[0], 5U) == UPDATE_RESULT_OK);
  assert(UpdateManager_Write(&image[5], 37U) == UPDATE_RESULT_OK);
  assert(UpdateManager_Write(&image[42], 28U) == UPDATE_RESULT_OK);
  assert(UpdateManager_GetState() == UPDATE_STATE_READY);

  /* 首块尚未提交；完整凑齐的第二个 Flash Word 已写入。 */
  assert(s_fake_app[0] == 0xFFU);
  assert(memcmp(&s_fake_app[32], &image[32], 32U) == 0);

  assert(UpdateManager_Verify(expected_crc) == UPDATE_RESULT_OK);
  assert(memcmp(&s_fake_app[32], &image[32], sizeof(image) - 32U) == 0);
  assert(UpdateManager_GetState() == UPDATE_STATE_VERIFIED);
  assert(UpdateManager_Finish(0U, false, 0U) == UPDATE_RESULT_OK);
  assert(s_commit_called);
  assert(UpdateManager_GetState() == UPDATE_STATE_COMMITTED);
  assert(memcmp(s_fake_app, image, sizeof(image)) == 0);

  /* CRC 错误必须进入 ERROR，不能写首块完成提交。 */
  s_commit_called = false;
  UpdateManager_Init();
  assert(UpdateManager_StartErase() == UPDATE_RESULT_PENDING);
  for (step = 0U; step < (FLASH_IF_APP_SECTOR_COUNT + 1U); ++step)
  {
    UpdateManager_Task();
  }
  assert(UpdateManager_BeginDownload(APP_FLASH_BASE_ADDRESS,
                                     sizeof(image)) == UPDATE_RESULT_OK);
  assert(UpdateManager_Write(image, sizeof(image)) == UPDATE_RESULT_OK);
  assert(UpdateManager_Verify(expected_crc ^ 1U) == UPDATE_RESULT_CRC_ERROR);
  assert(UpdateManager_GetState() == UPDATE_STATE_ERROR);
  assert(!s_commit_called);

  /* 阶段5历史失败必须记录失败前状态，并跨下一轮StartErase保留。 */
  UpdateManager_GetStatus(&status);
  assert(status.last_failure_state == UPDATE_STATE_READY);
  assert(status.last_failure_result == UPDATE_RESULT_CRC_ERROR);
  assert(status.last_failure_flash_hal_error == 0U);
  assert(status.failure_counter == 1U);
  assert(status.last_failure_update_counter == status.update_counter);
  assert(UpdateManager_StartErase() == UPDATE_RESULT_PENDING);
  UpdateManager_GetStatus(&status);
  assert(status.state == UPDATE_STATE_ERASING);
  assert(status.last_failure_result == UPDATE_RESULT_CRC_ERROR);
  assert(status.failure_counter == 1U);

  puts("CRC32 and update-manager host tests: PASS");
  return 0;
}
