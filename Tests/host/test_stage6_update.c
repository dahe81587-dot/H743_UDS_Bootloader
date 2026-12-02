#include "stage6_update_fixture.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */

/**
 * @brief 确认未提交首Word始终保持擦除值。
 * @Pro 状态机说未提交还不够，必须直接观察模拟Flash的启动向量字节。
 * 1. 检查首Word全部32字节；
 * 2. 检查没有成功提交记录。
 * @return 无返回值；不模拟真实Flash撕裂写入。
 */
static void Stage6_AssertNoVector(void) /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
{
  size_t i; /**< 首Word字节下标。 */
  for (i = 0U; i < 32U; ++i) assert(s_fake_app[i] == 0xFFU); /* 没有可启动向量。 */
  assert(!s_commit_called); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
}

/**
 * @brief 枚举下载的70个断点及验证后重启的RAM丢失。
 * @Pro 单槽不保存断点续传；重启必须丢弃旧RAM进度，并通过重新擦除刷写恢复。
 * 1. 对0..69个已收到字节分别建立事务；
 * 2. 检查首Word未写入，再用Init模拟RAM上下文丢失；
 * 3. 确认不能从IDLE直接Finish或续写；
 * 4. 重新擦除、完整下载并成功提交，证明每个断点可恢复；
 * 5. 对已Verify但未Finish的断点重复重启检查。
 * @return 无返回值；此处验证软件不变量，不替代物理掉电试验。
 */
static void Stage6_TestRestartCuts(void) /* 逐个丢弃升级RAM状态，检查重新擦除才可恢复下载。 */
{
  uint8_t image[70]; /**< 带合法向量的70字节测试镜像。 */
  uint32_t crc;     /**< PC侧期望CRC。 */
  size_t cut;       /**< 下载已经接管的字节断点。 */
  BuildTestImage(image); crc = Crc32_Calculate(image, sizeof(image)); /* 按原夹具生成含合法向量的确定性镜像。 */
  for (cut = 0U; cut < sizeof(image); ++cut) /* 逐个遍历确定性升级中断点，每次重新建立相同前置条件。 */
  {
    Stage6_StartDownload(); /* 建立干净的70字节事务，仅后续语句注入本用例故障。 */
    if (cut != 0U) assert(UpdateManager_Write(image, cut) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
    Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
    UpdateManager_Init(); /* 只丢失RAM上下文，保留模拟Flash。 */
    assert(UpdateManager_GetState() == UPDATE_STATE_IDLE); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
    assert(UpdateManager_Write(image, 1U) == UPDATE_RESULT_INVALID_STATE); /* 缺少有效下载上下文时拒绝续写/完成，防止复位后的旧RAM进度被继续使用。 */
    assert(UpdateManager_Finish(crc, true, 0U) == UPDATE_RESULT_INVALID_STATE); /* 缺少有效下载上下文时拒绝续写/完成，防止复位后的旧RAM进度被继续使用。 */
    Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
    Stage6_CompleteErase(); /* 用生产公开接口完成下载前置的异步擦除。 */
    assert(UpdateManager_BeginDownload(APP_FLASH_BASE_ADDRESS, sizeof(image)) == UPDATE_RESULT_OK); /* 检查下载入口的地址/尺寸合同，再由公开接口进入合法事务。 */
    assert(UpdateManager_Write(image, sizeof(image)) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
    assert(UpdateManager_Finish(crc, true, 0U) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
    assert(memcmp(image, s_fake_app, sizeof(image)) == 0); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
  }
  Stage6_StartDownload(); /* 建立干净的70字节事务，仅后续语句注入本用例故障。 */
  assert(UpdateManager_Write(image, sizeof(image)) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
  assert(UpdateManager_Verify(crc) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
  Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
  UpdateManager_Init(); /* 模拟丢失升级RAM上下文；不会自动擦除已写Flash。 */
  assert(UpdateManager_Finish(0U, false, 0U) == UPDATE_RESULT_INVALID_STATE); /* 缺少有效下载上下文时拒绝续写/完成，防止复位后的旧RAM进度被继续使用。 */
  Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
}

/**
 * @brief 验证15个擦除故障点及编程、CRC读回和提交失败。
 * @Pro 任一步失败都必须停止事务、保存失败阶段和HAL原因，不能写出启动向量。
 * 1. 枚举14个APP扇区和元数据擦除失败，检查ERROR与失败快照；
 * 2. 分别注入普通Word编程及CRC读回失败；
 * 3. 分别注入向量非法和最终Flash提交失败；
 * 4. 每种情况检查后续Write/Finish被拒绝以及首Word未提交。
 * @return 无返回值。
 */
static void Stage6_TestFlashFailures(void) /* 覆盖逐步擦除、普通编程、CRC读回和最终提交故障。 */
{
  uint8_t image[70]; /**< 完整测试镜像。 */
  update_status_t status; /**< 生产接口返回的失败诊断快照。 */
  uint32_t crc; /**< 镜像期望CRC。 */
  unsigned fault, step; /**< 故障点与擦除步骤下标。 */
  BuildTestImage(image); crc = Crc32_Calculate(image, sizeof(image)); /* 按原夹具生成含合法向量的确定性镜像。 */
  for (fault = 0U; fault < 15U; ++fault) /* 遍历限定故障阶段，避免遗漏擦除或初始化中的中间步骤。 */
  {
    Stage6_ClearFaults(); memset(s_fake_app, 0xFF, sizeof(s_fake_app)); /* 撤销上一个故障开关与统计，但保留Flash模型字节。 */
    UpdateManager_Init(); /* 模拟丢失升级RAM上下文；不会自动擦除已写Flash。 */
    s_stage6_erase_failure = (fault < 14U) ? (int)fault : -1; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
    s_stage6_metadata_failure = (fault == 14U); /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
    assert(UpdateManager_StartErase() == UPDATE_RESULT_PENDING); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
    for (step = 0U; step < 15U; ++step) UpdateManager_Task(); /* 遍历限定故障阶段，避免遗漏擦除或初始化中的中间步骤。 */
    UpdateManager_GetStatus(&status); /* 读取生产诊断快照，核对失败阶段和已接收字节。 */
    assert(status.state == UPDATE_STATE_ERROR && status.last_result == UPDATE_RESULT_FLASH_ERROR); /* 失败必须转入约定结果或ERROR，不能继续到最终有效提交。 */
    assert(status.last_failure_state == UPDATE_STATE_ERASING && status.flash_hal_error == 0x1234U); /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
    Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
  }
  Stage6_StartDownload(); s_stage6_program_failure = true; /* 建立干净的70字节事务，仅后续语句注入本用例故障。 */
  assert(UpdateManager_Write(image, sizeof(image)) == UPDATE_RESULT_FLASH_ERROR); /* 失败必须转入约定结果或ERROR，不能继续到最终有效提交。 */
  assert(s_stage6_program_calls == 1U && s_stage6_commit_calls == 0U); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
  Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
  Stage6_StartDownload(); /* 建立干净的70字节事务，仅后续语句注入本用例故障。 */
  assert(UpdateManager_Write(image, sizeof(image)) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
  s_stage6_crc_failure = true; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
  assert(UpdateManager_Verify(crc) == UPDATE_RESULT_FLASH_ERROR); /* 失败必须转入约定结果或ERROR，不能继续到最终有效提交。 */
  Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
  for (fault = 0U; fault < 2U; ++fault) /* 遍历限定故障阶段，避免遗漏擦除或初始化中的中间步骤。 */
  {
    Stage6_StartDownload(); /* 建立干净的70字节事务，仅后续语句注入本用例故障。 */
    assert(UpdateManager_Write(image, sizeof(image)) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
    s_stage6_commit_result = (fault == 0U) ? IMAGE_MANAGER_VECTOR_INVALID : IMAGE_MANAGER_FLASH_FAILED; /* 设置本用例独立故障或统计状态，不把旧事务结果带入下一次请求。 */
    assert(UpdateManager_Finish(crc, true, 0U) == /* 检查当前公开接口结果或模型不变量；不符合预期即终止，不继续输出PASS。 */
           ((fault == 0U) ? UPDATE_RESULT_VECTOR_ERROR : UPDATE_RESULT_FLASH_ERROR));
    assert(UpdateManager_GetState() == UPDATE_STATE_ERROR && s_stage6_commit_calls == 1U); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
    assert(UpdateManager_Write(image, 1U) == UPDATE_RESULT_INVALID_STATE); /* 缺少有效下载上下文时拒绝续写/完成，防止复位后的旧RAM进度被继续使用。 */
    assert(UpdateManager_Finish(crc, true, 0U) == UPDATE_RESULT_INVALID_STATE); /* 缺少有效下载上下文时拒绝续写/完成，防止复位后的旧RAM进度被继续使用。 */
    Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
  }
}

/**
 * @brief 覆盖Boot/元数据地址、尺寸溢出、空数据和超量写入。
 * @Pro 地址拒绝必须发生在Flash调用之前，长度溢出必须终止当前事务。
 * 1. 枚举非APP首地址和非法镜像长度，检查仍处于ERASED且没有编程副作用；
 * 2. 建立合法下载并验证NULL、零长度及提前Finish拒绝；
 * 3. 注入超出声明长度的数据块，要求ERROR、无提交；
 * 4. 检查错误CRC不能调用最终提交。
 * @return 无返回值。
 */
static void Stage6_TestBounds(void) /* 先覆盖地址与长度拒绝，确认非法输入尚未到达Flash编程。 */
{
  uint8_t image[71] = {0}; /**< 比声明的70字节多一个字节的输入。 */
  const uint32_t addresses[] = {0U, 0x08000000U, APP_FLASH_BASE_ADDRESS - 1U,
      APP_FLASH_BASE_ADDRESS + 32U, IMAGE_METADATA_ADDRESS, UINT32_MAX}; /**< 禁止目标。 */
  const size_t sizes[] = {0U, 1U, 31U, (size_t)APP_FLASH_SIZE_BYTES + 1U, SIZE_MAX}; /**< 尺寸边界。 */
  size_t i; /**< 边界枚举下标。 */
  Stage6_ClearFaults(); UpdateManager_Init(); Stage6_CompleteErase(); /* 撤销上一个故障开关与统计，但保留Flash模型字节。 */
  for (i = 0U; i < sizeof(addresses) / sizeof(addresses[0]); ++i) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
    assert(UpdateManager_BeginDownload(addresses[i], 70U) == UPDATE_RESULT_RANGE_ERROR); /* 失败必须转入约定结果或ERROR，不能继续到最终有效提交。 */
  for (i = 0U; i < sizeof(sizes) / sizeof(sizes[0]); ++i) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
    assert(UpdateManager_BeginDownload(APP_FLASH_BASE_ADDRESS, sizes[i]) == UPDATE_RESULT_RANGE_ERROR); /* 失败必须转入约定结果或ERROR，不能继续到最终有效提交。 */
  assert(UpdateManager_GetState() == UPDATE_STATE_ERASED && s_stage6_program_calls == 0U); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
  assert(UpdateManager_BeginDownload(APP_FLASH_BASE_ADDRESS, 70U) == UPDATE_RESULT_OK); /* 检查下载入口的地址/尺寸合同，再由公开接口进入合法事务。 */
  assert(UpdateManager_Write(NULL, 1U) == UPDATE_RESULT_INVALID_ARG); /* NULL或零长度数据不得进入拼包与Flash编程。 */
  assert(UpdateManager_Write(image, 0U) == UPDATE_RESULT_INVALID_ARG); /* NULL或零长度数据不得进入拼包与Flash编程。 */
  assert(UpdateManager_Finish(0U, false, 0U) == UPDATE_RESULT_INVALID_STATE); /* 缺少有效下载上下文时拒绝续写/完成，防止复位后的旧RAM进度被继续使用。 */
  assert(UpdateManager_Write(image, sizeof(image)) == UPDATE_RESULT_LENGTH_ERROR); /* 失败必须转入约定结果或ERROR，不能继续到最终有效提交。 */
  assert(UpdateManager_GetState() == UPDATE_STATE_ERROR && s_stage6_program_calls == 0U); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
  Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
  Stage6_StartDownload(); BuildTestImage(image); /* 建立干净的70字节事务，仅后续语句注入本用例故障。 */
  assert(UpdateManager_Write(image, 70U) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
  assert(UpdateManager_Finish(Crc32_Calculate(image, 70U) ^ 1U, true, 0U) == UPDATE_RESULT_CRC_ERROR); /* 失败必须转入约定结果或ERROR，不能继续到最终有效提交。 */
  assert(s_stage6_commit_calls == 0U); Stage6_AssertNoVector(); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
}

/**
 * @brief 连续执行20轮不同分块下载与CRC提交。
 * @Pro 改变分块长度能检测首块、普通拼包和尾块残留；每轮仍必须得到原始镜像。
 * 1. 每轮重新擦除，按变化的1..23字节块接管镜像；
 * 2. 最后提交前检查首向量仍未写入；
 * 3. 通过CRC门禁提交并逐字节比较，检查恰好一次提交。
 * @return 无返回值；这里是主机重复刷写，不是20次板级刷写。
 */
static void Stage6_TestRepeat(void) /* 改变分块及镜像尾部，检查多轮事务之间没有拼包残留。 */
{
  uint8_t image[70]; /**< 每轮改变内容的镜像缓冲。 */
  unsigned round;   /**< 重复事务计数。 */
  size_t offset, chunk; /**< 分块进度和当前块长度。 */
  for (round = 0U; round < 20U; ++round) /* 重复建立独立事务，用变化分块检测上轮缓存残留。 */
  {
    Stage6_StartDownload(); BuildTestImage(image); /* 建立干净的70字节事务，仅后续语句注入本用例故障。 */
    image[69] ^= (uint8_t)round; /* 向量不变，尾部内容改变以暴露旧数据残留。 */
    offset = 0U; /* 推进分块进度并限制当前长度，不允许越过有效镜像尾部。 */
    while (offset < sizeof(image)) /* 限定枚举范围，只操作当前模型或数组中的合法元素。 */
    {
      chunk = ((round + offset) % 23U) + 1U; /* 推进分块进度并限制当前长度，不允许越过有效镜像尾部。 */
      if (chunk > sizeof(image) - offset) chunk = sizeof(image) - offset; /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
      assert(UpdateManager_Write(&image[offset], chunk) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
      offset += chunk; /* 推进分块进度并限制当前长度，不允许越过有效镜像尾部。 */
    }
    Stage6_AssertNoVector(); /* 直接观察首32字节与提交记录，检查未建立启动入口。 */
    assert(UpdateManager_Finish(Crc32_Calculate(image, sizeof(image)), true, round) == UPDATE_RESULT_OK); /* 检查生产接口在当前合法前置条件下成功；失败立即终止本用例。 */
    assert(s_stage6_commit_calls == 1U && memcmp(image, s_fake_app, sizeof(image)) == 0); /* 用实际接口调用计数检查Flash副作用，状态枚举不能替代调用证据。 */
  }
}

/**
 * @brief 执行阶段六单槽鲁棒性回归。
 * @Pro 把范围、失败、重启和连续事务组合成固定软件验收集合。
 * 1. 执行地址长度及故障注入用例；
 * 2. 执行70个下载断点、验证后重启和20轮连续事务；
 * 3. 所有断言成功后打印PASS。
 * @return 成功返回0。
 */
int main(void)
{
  Stage6_TestBounds(); /* 先覆盖地址与长度拒绝，确认非法输入尚未到达Flash编程。 */
  Stage6_TestFlashFailures(); /* 覆盖逐步擦除、普通编程、CRC读回和最终提交故障。 */
  Stage6_TestRestartCuts(); /* 逐个丢弃升级RAM状态，检查重新擦除才可恢复下载。 */
  Stage6_TestRepeat(); /* 改变分块及镜像尾部，检查多轮事务之间没有拼包残留。 */
  puts("Stage6 update robustness: PASS (71 RAM-loss cuts, 15 erase failures, 20 updates)"); /* 全部前置断言已通过后才打印PASS，不能以该文本代替进程退出码。 */
  return 0; /* 只有本入口此前全部断言通过才返回成功退出码。 */
}
