#include "fdcan_channel.h"

#include "fdcan.h"

/*
 * hfdcan1 和 MX_FDCAN1_Init 由当前 CubeMX 工程生成，并通过 fdcan.h 声明。
 * 当选择 CAN B 时，CubeMX 必须同时生成下面两个 FDCAN2 符号；在完成
 * FDCAN2 配置前，默认 CAN A 构建不会引用这些符号。
 */
#if (UDS_FDCAN_CHANNEL == FDCAN_CHANNEL_B)
extern FDCAN_HandleTypeDef hfdcan2; /**< CubeMX 为 CAN B 生成的 FDCAN2 句柄。 */
extern void MX_FDCAN2_Init(void);   /**< CubeMX 为 CAN B 生成的初始化入口。 */
#endif

/**
 * @brief 初始化编译期选择的诊断 FDCAN 外设。
 *
 * @Pro 阶段 6 要求 CAN A 与 CAN B 仅通过编译配置切换，不能在 UDS 或
 * ISO-TP 内复制两套条件分支。本函数把 CubeMX 生成的两个初始化入口收敛
 * 为一个平台接口，使系统启动代码只调用统一名称。
 *
 * 1. 在预处理阶段检查 `UDS_FDCAN_CHANNEL` 的固定选择结果；
 * 2. CAN A 构建调用 `MX_FDCAN1_Init()`，配置 PA11/PA12 对应的 FDCAN1；
 * 3. CAN B 构建调用 `MX_FDCAN2_Init()`，配置 PB12/PB13 对应的 FDCAN2；
 * 4. 初始化失败继续使用 CubeMX 生成函数内部的 `Error_Handler()`，本层
 *    不吞掉硬件初始化错误，也不自行制造第二套错误策略。
 *
 * @return 无返回值；硬件初始化错误由 CubeMX 生成代码处理。
 * @note 本函数只能在系统启动阶段调用一次，不能在总线运行过程中切换通道。
 */
void FdcanChannel_InitializeSelected(void)
{
#if (UDS_FDCAN_CHANNEL == FDCAN_CHANNEL_A)
  MX_FDCAN1_Init();
#else
  MX_FDCAN2_Init();
#endif
}

/**
 * @brief 取得当前诊断链唯一允许使用的 FDCAN 句柄。
 *
 * @Pro CanIf 的过滤器、收发 FIFO、错误回调和 Tx Complete 查询必须作用
 * 于同一个硬件实例。如果各函数分别判断 FDCAN1/FDCAN2，后续维护容易出现
 * 初始化使用通道 B、发送仍访问通道 A 的交叉错误。本函数提供唯一句柄出口。
 *
 * 1. 在编译期判断当前选择的逻辑 CAN 通道；
 * 2. CAN A 构建返回 `hfdcan1` 的地址；
 * 3. CAN B 构建返回 `hfdcan2` 的地址；
 * 4. 返回的是 CubeMX 全局句柄本体地址，不创建副本，因此 HAL 状态、
 *    Message RAM 和错误信息始终保持一致。
 *
 * @return 当前编译选择的非 NULL FDCAN 句柄地址。
 */
FDCAN_HandleTypeDef *FdcanChannel_GetHandle(void)
{
#if (UDS_FDCAN_CHANNEL == FDCAN_CHANNEL_A)
  return &hfdcan1;
#else
  return &hfdcan2;
#endif
}

/**
 * @brief 检查一个 HAL 回调是否来自当前诊断 FDCAN 实例。
 *
 * @Pro FDCAN1 和 FDCAN2 的 HAL 回调使用相同函数名。启用第二通道后，如果
 * 仅判断回调非 NULL，非诊断通道的报文或错误也可能进入 UDS 统计和 ISO-TP
 * 队列。本函数集中完成严格的句柄身份比较，供全部回调使用同一规则。
 *
 * 1. 调用 `FdcanChannel_GetHandle()` 取得当前诊断通道句柄；
 * 2. 将回调传入地址与选中句柄地址直接比较；
 * 3. 两者完全相同时返回 true；
 * 4. NULL 或其他 FDCAN 实例均返回 false，且不修改任何驱动状态。
 *
 * @param handle HAL 回调传入的只读句柄地址，允许为 NULL。
 * @return 回调来自当前诊断通道时返回 true，否则返回 false。
 */
bool FdcanChannel_IsSelectedHandle(const FDCAN_HandleTypeDef *handle)
{
  return handle == FdcanChannel_GetHandle();
}

/**
 * @brief 停止并反初始化当前诊断 FDCAN 外设。
 *
 * @Pro Bootloader 跳转 APP 前必须清除自己留下的 FDCAN 状态。通道可配置后，
 * 跳转层不应继续写死 `hfdcan1`。本函数针对当前选中句柄执行 Stop 和 DeInit，
 * 并保留两个 HAL 调用各自的失败信息，使上层能够阻止不完整的硬件交接。
 *
 * 1. 取得当前编译选择的 FDCAN 句柄；
 * 2. 调用 `HAL_FDCAN_Stop()` 停止协议控制器和新的总线收发；
 * 3. 调用 `HAL_FDCAN_DeInit()` 释放中断、GPIO和底层硬件资源；
 * 4. 分别保存两个 HAL 返回值，保证 DeInit 即使在 Stop 失败后仍会执行；
 * 5. 只有 Stop 与 DeInit 都返回 `HAL_OK` 时才返回 true；
 * 6. 任一步失败返回 false，由后续跳转集成代码决定保持在 Bootloader。
 *
 * @return 两个硬件清理步骤均成功时返回 true，否则返回 false。
 */
bool FdcanChannel_StopAndDeInit(void)
{
  FDCAN_HandleTypeDef *const handle = FdcanChannel_GetHandle(); /**< 当前诊断 FDCAN 的唯一 HAL 句柄。 */
  const HAL_StatusTypeDef stop_result = HAL_FDCAN_Stop(handle); /**< 停止协议控制器的执行结果。 */
  const HAL_StatusTypeDef deinit_result = HAL_FDCAN_DeInit(handle); /**< 释放硬件资源的执行结果。 */

  return (stop_result == HAL_OK) && (deinit_result == HAL_OK);
}

/**
 * @brief 查询固件当前选择的逻辑 CAN 通道。
 *
 * @Pro 阶段 6 的构建、诊断 DID 和台架记录需要明确区分 CAN A 与 CAN B
 * 固件，但外部模块不应重复读取预处理宏。本函数把编译配置转换成稳定的
 * 只读运行时数值，后续可以直接加入版本或运行状态响应。
 *
 * 1. 读取编译期常量 `UDS_FDCAN_CHANNEL`；
 * 2. 转换为固定宽度的 `uint32_t`；
 * 3. 原样返回通道编号，不访问或改变 FDCAN 硬件状态。
 *
 * @return `FDCAN_CHANNEL_A` 或 `FDCAN_CHANNEL_B`。
 */
uint32_t FdcanChannel_GetSelectedChannel(void)
{
  return (uint32_t)UDS_FDCAN_CHANNEL;
}
