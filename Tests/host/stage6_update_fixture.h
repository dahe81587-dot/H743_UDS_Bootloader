#ifndef STAGE6_UPDATE_FIXTURE_H /* 头文件保护：同一翻译单元重复包含时不重复定义模型类型。 */
#define STAGE6_UPDATE_FIXTURE_H /* 头文件/测试宏在本翻译单元生效，不改变实际目标工程的配置。 */
/* 只重命名原阶段3夹具中的可注入接口；原文件和原注释不发生修改。
 * 原实现保留为成功路径基线，生产UpdateManager仍通过真实公开接口被调用。 */
#define main Stage6_BaseUpdateTests /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#define FlashIf_EraseAppSector Stage6_BaseEraseApp /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#define FlashIf_EraseMetadataSector Stage6_BaseEraseMetadata /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#define FlashIf_ProgramAppFlashWord Stage6_BaseProgram /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#define FlashIf_GetLastHalError Stage6_BaseHalError /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#define ImageManager_CalculatePendingImageCrc Stage6_BasePendingCrc /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#define ImageManager_Commit Stage6_BaseCommit /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#include "test_update_manager.c" /* 仅测试翻译单元复用原夹具或生产实现，原文件和注释不被改写。 */
#undef ImageManager_Commit /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */
#undef ImageManager_CalculatePendingImageCrc /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */
#undef FlashIf_GetLastHalError /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */
#undef FlashIf_ProgramAppFlashWord /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */
#undef FlashIf_EraseMetadataSector /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */
#undef FlashIf_EraseAppSector /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */
#undef main /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */

static int s_stage6_erase_failure = -1; /**< 指定失败APP扇区；-1代表不注入。 */
static bool s_stage6_metadata_failure; /**< 元数据擦除失败开关。 */
static bool s_stage6_program_failure;  /**< 普通Flash Word编程失败开关。 */
static bool s_stage6_crc_failure;      /**< 待读回CRC接口失败开关。 */
static image_manager_result_t s_stage6_commit_result; /**< 最终提交的注入结果。 */
static unsigned s_stage6_program_calls; /**< 普通Flash编程尝试次数，检测错误路径副作用。 */
static unsigned s_stage6_commit_calls;  /**< 最终提交尝试次数，检测提前提交。 */

/**
 * @brief 模拟APP扇区擦除并在第一扇区失效旧入口。
 * @Pro 旧夹具只在擦完元数据时清空数组，不能覆盖中途重启；本包装补充第一扇区失效语义。
 * 1. 指定扇区失败时返回ERASE_FAILED，完全不模拟成功写入；
 * 2. 正常路径调用原计数桩；
 * 3. 第一APP扇区成功擦除后把当前小数组全部设为擦除值。
 * @param sector APP逻辑扇区号。
 * @return 注入错误或原成功结果。
 */
flash_if_result_t FlashIf_EraseAppSector(uint32_t sector)
{
  if ((int)sector == s_stage6_erase_failure) return FLASH_IF_ERASE_FAILED; /* 精确故障点。 */
  (void)Stage6_BaseEraseApp(sector); /* 保留原边界断言与计数。 */
  if (sector == 0U) memset(s_fake_app, 0xFF, sizeof(s_fake_app)); /* 数组全位于首扇区。 */
  return FLASH_IF_OK; /* 返回当前接口约定结果，控制权交回真实上层流程。 */
}

/**
 * @brief 包装元数据擦除失败注入。
 * @Pro 最后擦除步骤也必须能失败而不是虚假进入ERASED。
 * 1. 检查失败开关；
 * 2. 失败时返回错误，成功时委托原桩。
 * @return 元数据擦除结果。
 */
flash_if_result_t FlashIf_EraseMetadataSector(void)
{
  return s_stage6_metadata_failure ? FLASH_IF_ERASE_FAILED : Stage6_BaseEraseMetadata(); /* 注入开关决定本次接口结果；关闭时委托原成功路径，不预设后续状态。 */
}

/**
 * @brief 包装普通Flash Word编程并记录尝试。
 * @Pro 测试既需要实际数组写入，也需要确认失败发生后不再继续编程。
 * 1. 累计尝试次数；
 * 2. 开关置位则拒绝编程，否则调用原有地址边界检查及数组写入。
 * @param address MCU APP地址。
 * @param data 完整32字节Word。
 * @return PROGRAM_FAILED或原写入结果。
 */
flash_if_result_t FlashIf_ProgramAppFlashWord(uint32_t address, const uint8_t data[32])
{
  ++s_stage6_program_calls; /* 所有编程尝试必须可观察。 */
  return s_stage6_program_failure ? FLASH_IF_PROGRAM_FAILED : Stage6_BaseProgram(address, data); /* 注入开关决定本次接口结果；关闭时委托原成功路径，不预设后续状态。 */
}

/**
 * @brief 给注入的Flash故障提供确定HAL错误快照。
 * @Pro 失败状态DID必须能保存原因，而不只是ERROR枚举。
 * 1. 汇总当前失败注入开关；
 * 2. 存在底层错误时返回固定非零快照，否则保持原零快照。
 * @return 测试HAL错误位或0。
 */
uint32_t FlashIf_GetLastHalError(void)
{
  return ((s_stage6_erase_failure >= 0) || s_stage6_metadata_failure || /* 注入开关决定本次接口结果；关闭时委托原成功路径，不预设后续状态。 */
          s_stage6_program_failure || s_stage6_crc_failure ||
          (s_stage6_commit_result == IMAGE_MANAGER_FLASH_FAILED)) ? 0x1234U : 0U; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
}

/**
 * @brief 包装待提交镜像CRC读回失败。
 * @Pro CRC值不匹配和CRC接口失败应成为不同内部结果。
 * 1. 检查读回失败开关；
 * 2. 失败返回FLASH_FAILED，正常则调用原真实流式CRC桩。
 * @param first 延迟首块。
 * @param size 镜像有效大小。
 * @param crc 实际CRC输出。
 * @return CRC接口结果。
 */
image_manager_result_t ImageManager_CalculatePendingImageCrc(
    const uint8_t first[32], size_t size, uint32_t *crc)
{
  return s_stage6_crc_failure ? IMAGE_MANAGER_FLASH_FAILED : Stage6_BasePendingCrc(first, size, crc); /* 注入开关决定本次接口结果；关闭时委托原成功路径，不预设后续状态。 */
}

/**
 * @brief 包装最终提交并注入向量或Flash拒绝。
 * @Pro 在本夹具中最终提交是唯一写入首Word的出口，能够检测是否绕过CRC门禁。
 * 1. 累计提交尝试；
 * 2. 注入非OK结果时保持首Word不变；
 * 3. 正常路径调用原提交桩写入首Word。
 * @param size 镜像长度。
 * @param crc 实际镜像CRC。
 * @param version APP版本。
 * @param counter 升级计数。
 * @param first 延迟首Word。
 * @return 注入结果或原提交结果。
 */
image_manager_result_t ImageManager_Commit(size_t size, uint32_t crc, uint32_t version,
                                           uint32_t counter, const uint8_t first[32])
{
  ++s_stage6_commit_calls; /* 比较尝试计数，不以状态枚举代替真实调用观察。 */
  if (s_stage6_commit_result != IMAGE_MANAGER_OK) return s_stage6_commit_result; /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
  return Stage6_BaseCommit(size, crc, version, counter, first); /* 转调未修改的原夹具成功实现，保留其地址边界与实际数组写入。 */
}

/**
 * @brief 清除当前测试的故障开关和调用记录。
 * @Pro 失败用例必须互不污染；该函数故意不擦除APP数组，以便模拟复位保留Flash。
 * 1. 禁用全部失败注入；
 * 2. 清除编程、提交及原夹具统计；
 * 3. 保留当前模拟Flash字节不变。
 * @return 无返回值。
 */
static void Stage6_ClearFaults(void) /* 撤销上一个故障开关与统计，但保留Flash模型字节。 */
{
  s_stage6_erase_failure = -1; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
  s_stage6_metadata_failure = s_stage6_program_failure = s_stage6_crc_failure = false; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
  s_stage6_commit_result = IMAGE_MANAGER_OK; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
  s_stage6_program_calls = s_stage6_commit_calls = 0U; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
  s_erase_calls = 0U; s_commit_called = false; /* 当前用例工作对象；只用于构造输入或保存实际接口结果。 */
}

/**
 * @brief 完成生产状态机的15步异步擦除。
 * @Pro 用公开API建立下载前置条件，不直接篡改内部状态。
 * 1. 请求擦除并检查PENDING；
 * 2. 调用Task推进14个APP扇区及1个元数据扇区；
 * 3. 检查最终ERASED状态。
 * @return 无返回值。
 */
static void Stage6_CompleteErase(void) /* 用生产公开接口完成下载前置的异步擦除。 */
{
  uint32_t step; /**< 异步步骤下标。 */
  assert(UpdateManager_StartErase() == UPDATE_RESULT_PENDING); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  for (step = 0U; step < 15U; ++step) UpdateManager_Task(); /* 遍历限定故障阶段，避免遗漏擦除或初始化中的中间步骤。 */
  assert(UpdateManager_GetState() == UPDATE_STATE_ERASED); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
}

/**
 * @brief 建立一个干净的70字节下载事务。
 * @Pro 统一夹具入口保证失败用例只改变故障点，不改变初始下载条件。
 * 1. 清除故障及调用记录；
 * 2. 初始化生产状态机并完成擦除；
 * 3. 建立APP基址、70字节长度的下载上下文。
 * @return 无返回值。
 */
static inline void Stage6_StartDownload(void) /* 建立干净的70字节事务，仅后续语句注入本用例故障。 */
{
  Stage6_ClearFaults(); /* 撤销上一个故障开关与统计，但保留Flash模型字节。 */
  UpdateManager_Init(); /* 模拟丢失升级RAM上下文；不会自动擦除已写Flash。 */
  Stage6_CompleteErase(); /* 用生产公开接口完成下载前置的异步擦除。 */
  assert(UpdateManager_BeginDownload(APP_FLASH_BASE_ADDRESS, 70U) == UPDATE_RESULT_OK); /* 检查下载入口的地址/尺寸合同，再由公开接口进入合法事务。 */
}
#endif /* 结束本头文件或条件分支的编译保护。 */
