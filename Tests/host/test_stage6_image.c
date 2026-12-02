/**
 * @file test_stage6_image.c
 * @brief 用地址转换模型执行真实 ImageManager，验证提交中断后的启动准入。
 * @note 只替换 Flash 地址读取/编程；不替换元数据、向量、CRC 与启动判断算法。
 *       该模型无法验证 H743 ECC、Cache、实际复位或 Flash 电气行为。
 */
#include <assert.h> /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include <stdio.h> /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include <string.h> /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include "boot_contract.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include "image_manager.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
#include "crc32.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */

static uint8_t s_flash[0x200000U]; /**< 模拟 2 MiB Flash；复位模型仅清软件状态，不自动清除该数组。 */
static uint8_t s_image[70U];       /**< 含合法 MSP/Thumb 入口和非整 Flash Word 尾部的测试镜像。 */
static size_t s_meta_prefix = 32U; /**< 本次元数据写入成功的前缀长度，用于模拟半写入中断。 */
static size_t s_app_prefix = 32U;  /**< 本次首 Flash Word 写入成功的前缀长度。 */
static unsigned s_write_order;    /**< 编程顺序：0 为未提交，1 为已写元数据，2 为已写首块。 */

/**
 * @brief 将目标 Flash 指针转换为主机数组地址，普通 RAM 指针保持不变。
 * @Pro 真实 ImageManager 使用固定 Flash 地址，主机不能直接解引用这些地址。
 * 1. 将输入指针仅转换为整数，不读取该地址。
 * 2. 若处于 H743 Flash 区间，检查完整读取长度没有越过模型边界。
 * 3. 返回相同偏移的模型地址；非 Flash 输入作为普通 RAM 原样返回。
 * @param source 原始 RAM 或目标 Flash 指针。
 * @param length 即将读取的字节数。
 * @return 可安全读取的主机内存指针。
 */
static const uint8_t *Stage6_MapRead(const void *source, size_t length)
{
  const uintptr_t address = (uintptr_t)source; /**< 指针对应的数值，仅用于识别目标地址。 */
  if ((address >= BOOT_FLASH_BASE_ADDRESS) && /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
      (address < BOOT_FLASH_BASE_ADDRESS + sizeof(s_flash)))
  {
    const size_t offset = (size_t)(address - BOOT_FLASH_BASE_ADDRESS); /**< 目标地址在模型中的偏移。 */
    assert(length <= sizeof(s_flash) - offset); /* 减法式边界检查避免 offset+length 溢出。 */
    return &s_flash[offset]; /* 固定目标地址不被实际解引用，适合普通主机及 Sanitizer。 */
  }
  return (const uint8_t *)source; /* CRC 元数据头、RAM 暂存首块仍走真实 RAM。 */
}

/**
 * @brief 为生产代码的 memcpy 提供固定地址转换，复制算法不变。
 * @Pro 启动函数读取元数据和首向量时仍执行原有生产语句，仅读取来源由主机模型提供。
 * 1. 转换源地址并校验 Flash 范围。
 * 2. 调用标准 memcpy，将真实生产函数请求的数据复制到其 RAM 缓冲。
 * @param destination 生产函数输出缓冲。
 * @param source 生产函数原始读取地址。
 * @param length 复制长度。
 * @return 标准 memcpy 返回的目标缓冲指针。
 */
static void *Stage6_ImageMemcpy(void *destination, const void *source, size_t length)
{
  return memcpy(destination, Stage6_MapRead(source, length), length); /* 不更改被测数据内容。 */
}

/**
 * @brief 对 RAM 或模型 Flash 执行真实 CRC32 累积。
 * @Pro 待提交镜像跨越 RAM 首块和 Flash 尾部，本函数只转换读取地址，不重写 CRC 算法。
 * 1. 校验并转换源地址。
 * 2. 将已有 CRC 状态和原长度交给真实 Crc32_Update。
 * @param state 之前的 CRC 内部状态。
 * @param source 参与 CRC 的源地址。
 * @param length 累积字节数。
 * @return 真实 CRC 算法输出的内部状态。
 */
static uint32_t Stage6_ImageCrcUpdate(uint32_t state, const uint8_t *source, size_t length)
{
  return Crc32_Update(state, Stage6_MapRead(source, length), length); /* 保留 RAM→Flash 的状态连续性。 */
}

/**
 * @brief 对 RAM 或模型 Flash 执行完整真实 CRC32。
 * @Pro 启动准入必须计算全部有效镜像，不能用夹具预设的“CRC 正确”绕过生产判断。
 * 1. 转换源地址。
 * 2. 调用真实 Crc32_Calculate 完成初值、累计与最终异或。
 * @param source 待校验字节。
 * @param length 有效镜像或元数据头长度。
 * @return 实际计算得到的 CRC32。
 */
static uint32_t Stage6_ImageCrcCalculate(const uint8_t *source, size_t length)
{
  return Crc32_Calculate(Stage6_MapRead(source, length), length); /* 损坏模型字节必须改变结果。 */
}

/* 仅本测试翻译单元替换读地址；生产文件以及已有注释保持原样。 */
#define memcpy Stage6_ImageMemcpy /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#define Crc32_Update Stage6_ImageCrcUpdate /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#define Crc32_Calculate Stage6_ImageCrcCalculate /* 仅当前测试包含原源码期间重命名符号，避免成功桩与故障包装重名。 */
#include "../../H743_UDS_Boot/Core/Src/image_manager.c" /* 仅测试翻译单元复用原夹具或生产实现，原文件和注释不被改写。 */
#undef memcpy /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */
#undef Crc32_Update /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */
#undef Crc32_Calculate /* 立即撤销测试重命名，防止后续定义或标准库调用继续被替换。 */

/**
 * @brief 模拟元数据 Flash Word 编程及指定前缀处中断。
 * @Pro 用真实 Commit 调用顺序验证“先元数据、后首向量”，而不是测试程序自行规定结果。
 * 1. 断言固定地址、32 字节边界和首次写入位置。
 * 2. 只复制指定前缀，其余字节维持擦除态。
 * 3. 完整写入返回成功，半写入返回编程失败，迫使 Commit 停止后续首块提交。
 * @param address 生产 Commit 提供的元数据目标地址。
 * @param data 完整元数据 Flash Word。
 * @return 完整写入成功，否则 FLASH_IF_PROGRAM_FAILED。
 */
flash_if_result_t FlashIf_ProgramMetadataFlashWord(uint32_t address, const uint8_t data[32])
{
  assert(address == IMAGE_METADATA_ADDRESS); /* 验证实际生产调用没有落入 Boot 或 APP 区。 */
  assert(s_meta_prefix <= 32U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(s_write_order == 0U); /* 元数据必须是提交阶段的第一次编程。 */
  s_write_order = 1U; /* 记录真实调用，不预先模拟首块已成功。 */
  memcpy(&s_flash[address - BOOT_FLASH_BASE_ADDRESS], data, s_meta_prefix); /* 按有效长度复制模型数据，不使用可能未对齐的整数指针强转。 */
  return (s_meta_prefix == 32U) ? FLASH_IF_OK : FLASH_IF_PROGRAM_FAILED; /* 返回当前接口约定结果，控制权交回真实上层流程。 */
}

/**
 * @brief 模拟最终 APP 首 Flash Word 编程及中断。
 * @Pro 元数据已成功并不代表 APP 可以启动；本函数让启动算法面对不同长度的真实半写入字节。
 * 1. 断言首块地址且元数据调用已成功发生。
 * 2. 仅写指定前缀，保持剩余字节为 0xFF。
 * 3. 根据是否完整写入返回实际模型结果。
 * @param address 首向量所在 APP 地址。
 * @param data 被验证后的镜像首 Flash Word。
 * @return 完整写入成功，否则 FLASH_IF_PROGRAM_FAILED。
 */
flash_if_result_t FlashIf_ProgramAppFlashWord(uint32_t address, const uint8_t data[32])
{
  assert(address == APP_FLASH_BASE_ADDRESS); /* 只允许最终提交首向量。 */
  assert(s_app_prefix <= 32U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(s_write_order == 1U); /* 强制验证生产 Commit 的元数据优先顺序。 */
  s_write_order = 2U; /* 留下实际编程时序证据。 */
  memcpy(&s_flash[address - BOOT_FLASH_BASE_ADDRESS], data, s_app_prefix); /* 按有效长度复制模型数据，不使用可能未对齐的整数指针强转。 */
  return (s_app_prefix == 32U) ? FLASH_IF_OK : FLASH_IF_PROGRAM_FAILED; /* 返回当前接口约定结果，控制权交回真实上层流程。 */
}

/**
 * @brief 校验生产代码要求同步的读取范围，不模拟硬件 Cache。
 * @Pro 主机没有 H743 Cache，不能把此函数当作 Cache 验证；这里只检查同步请求的范围安全。
 * 1. 检查地址属于 Flash，长度不超出模型。
 * 2. 不修改模型字节，让生产读取面对当前已写入内容。
 * @param address 同步起始地址。
 * @param length 同步长度。
 * @return 无返回值。
 */
void FlashIf_SynchronizeRead(uint32_t address, size_t length)
{
  assert(address >= BOOT_FLASH_BASE_ADDRESS); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert((size_t)(address - BOOT_FLASH_BASE_ADDRESS) <= sizeof(s_flash)); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(length <= sizeof(s_flash) - (size_t)(address - BOOT_FLASH_BASE_ADDRESS)); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
}

/**
 * @brief 准备“尾部已下载、首块和元数据仍擦除”的待提交模型。
 * @Pro 每个中断点必须从相同前置状态开始，避免上次成功提交的向量影响本次失败判断。
 * 1. 把模拟 Flash 擦除为 0xFF。
 * 2. 只写镜像第 32 字节之后的尾部，首块继续留在普通 RAM。
 * 3. 恢复默认完整提交参数与顺序计数。
 * @return 无返回值。
 */
static void Stage6_PreparePending(void)
{
  memset(s_flash, 0xFF, sizeof(s_flash)); /* 仅模型复位前置条件；不是把实际重启等同于擦除。 */
  memcpy(&s_flash[APP_FLASH_BASE_ADDRESS - BOOT_FLASH_BASE_ADDRESS + 32U], /* 按有效长度复制模型数据，不使用可能未对齐的整数指针强转。 */
         &s_image[32U], sizeof(s_image) - 32U); /* 与真实单槽“首块延迟提交”布局一致。 */
  s_meta_prefix = 32U; /* 默认不注入元数据失败。 */
  s_app_prefix = 32U; /* 默认不注入首块失败。 */
  s_write_order = 0U; /* 本次提交尚未调用任何编程接口。 */
}

/**
 * @brief 验证真实镜像启动准入、64 个提交中断点及最终成功状态。
 * @Pro UpdateManager 状态测试还不足以证明启动安全，本入口直接执行真实 ImageManager 判断。
 * 1. 生成合法向量及 70 字节镜像，计算真实 CRC。
 * 2. 验证首块未提交不可启动，RAM 首块加 Flash 尾部的 CRC 与完整镜像一致。
 * 3. 分别遍历元数据与首块的 0..31 字节半写入点，断言 Commit 失败且启动被拒绝。
 * 4. 完整提交后必须允许启动，再破坏镜像尾部，确认整镜像 CRC 拒绝损坏 APP。
 * 5. 检查非法向量和损坏元数据的拒绝路径，输出实际通过记录。
 * @return 0 表示全部断言通过；失败由 assert 终止。
 */
int main(void)
{
  const uint32_t msp = 0x24080000U; /**< 合法空栈顶端，8 字节对齐。 */
  const uint32_t entry = APP_FLASH_BASE_ADDRESS + 33U; /**< 镜像内 Thumb 入口。 */
  uint32_t crc; /**< 原始完整镜像 CRC。 */
  uint32_t pending_crc = 0U; /**< 生产算法计算的 RAM+Flash 待提交 CRC。 */
  image_metadata_t metadata; /**< 生产元数据读取快照。 */
  for (size_t index = 0U; index < sizeof(s_image); ++index) /* 每字节非 0xFF，保证半写入会影响 CRC。 */
  {
    s_image[index] = (uint8_t)(index ^ 0x5AU); /* 固定确定性模式，便于重放失败。 */
  }
  memcpy(&s_image[0], &msp, sizeof(msp)); /* 不用未对齐 uint32_t 强转写向量。 */
  memcpy(&s_image[4], &entry, sizeof(entry)); /* 按有效长度复制模型数据，不使用可能未对齐的整数指针强转。 */
  crc = Crc32_Calculate(s_image, sizeof(s_image)); /* 真实算法，不使用预设常数。 */
  Stage6_PreparePending();
  assert(!ImageManager_IsApplicationValid()); /* 擦除态首向量和元数据不能启动。 */
  assert(ImageManager_CalculatePendingImageCrc(s_image, sizeof(s_image), &pending_crc) == IMAGE_MANAGER_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
  assert(pending_crc == crc); /* 验证跨 RAM 与 Flash 的累计口径。 */
  for (unsigned phase = 0U; phase < 2U; ++phase) /* phase=0 元数据，phase=1 最终首块。 */
  {
    for (size_t prefix = 0U; prefix < 32U; ++prefix) /* 共 64 个确定性提交中断位置。 */
    {
      Stage6_PreparePending();
      if (phase == 0U) { s_meta_prefix = prefix; } /* 注入元数据半写入。 */
      else { s_app_prefix = prefix; } /* 元数据完整，最终首块半写入。 */
      assert(ImageManager_Commit(sizeof(s_image), crc, 1U, 1U, s_image) == IMAGE_MANAGER_FLASH_FAILED); /* 失败必须转入约定结果或ERROR，不能继续到最终有效提交。 */
      assert(!ImageManager_IsApplicationValid()); /* 不改变 Flash 再调用启动检查，模拟软件重新启动。 */
      assert(s_write_order == phase + 1U); /* 元数据失败时不能继续调用 APP 首块编程。 */
    }
  }
  Stage6_PreparePending();
  assert(ImageManager_Commit(sizeof(s_image), crc, 1U, 1U, s_image) == IMAGE_MANAGER_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
  assert(ImageManager_IsApplicationValid()); /* 只有完整元数据、向量与镜像 CRC 都通过才启动。 */
  assert(ImageManager_ReadMetadata(&metadata) == IMAGE_MANAGER_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
  assert(ImageManager_ValidateMetadata(&metadata) == IMAGE_MANAGER_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
  metadata.magic ^= 1U; /* 损坏固定格式字段。 */
  assert(ImageManager_ValidateMetadata(&metadata) == IMAGE_MANAGER_METADATA_INVALID); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  s_flash[APP_FLASH_BASE_ADDRESS - BOOT_FLASH_BASE_ADDRESS + 69U] ^= 1U; /* 破坏尾部而不改元数据。 */
  assert(!ImageManager_IsApplicationValid()); /* 整镜像校验必须检测到单字节损坏。 */
  Stage6_PreparePending();
  s_image[4] &= 0xFEU; /* 清除 Reset_Handler Thumb 位，构造非法入口。 */
  assert(ImageManager_Commit(sizeof(s_image), crc, 1U, 1U, s_image) == IMAGE_MANAGER_VECTOR_INVALID); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  assert(s_write_order == 0U); /* 非法向量不得写入任何提交信息。 */
  assert(ImageManager_ValidateMetadata(NULL) == IMAGE_MANAGER_INVALID_ARGUMENT); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  puts("Stage6 real ImageManager: PASS (64 commit cuts, pending CRC, boot admission, corruption)"); /* 全部前置断言已通过后才打印PASS，不能以该文本代替进程退出码。 */
  return 0; /* 只有本入口此前全部断言通过才返回成功退出码。 */
}
