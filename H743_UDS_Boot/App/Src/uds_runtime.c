#include "uds_runtime.h"

#include <string.h>

#include "boot_manager.h"
#include "boot_request.h"
#include "can_if.h"
#include "iso14229.h"
#include "iso14229_stm32_fdcan.h"
#include "stm32h7xx_hal.h"
#include "uds_server.h"
#include "update_manager.h"

/** ISO-TP 的 STM32 FDCAN 单实例适配对象。 */
static iso14229_stm32_fdcan_t s_transport;

/** iso14229 Server 单实例。 */
static UDSServer_t s_server;

/** 只有全部初始化步骤成功后才置 true。 */
static bool s_ready;

/**
 * @brief 建立从 FDCAN 到项目 UDS 业务的完整运行链。
 * 1. 初始化CANIf、CANTP、ISO14229server和Udsserver
 * 2. tp和fn指针
 * 3. s_ready
 * @Pro 各协议层只有按依赖顺序连接后才能工作：ISO-TP对象必须先准备函数表，随后启动可能立即产生中断
 * 的CanIf，再初始化iso14229 Server并绑定transport和业务回调。本函数集中完成这条装配链，任何一步
 * 失败都保持s_ready=false，使主循环不会在半初始化对象上运行协议状态机。
 * 1. 先清除 ready 标志和 Server 对象，建立确定的失败默认状态；
 * 2. 初始化 STM32 FDCAN ISO-TP 适配对象及其函数表；
 * 3. 配置并启动 CanIf，失败时立即返回且不运行协议层；
 * 4. 初始化第三方 iso14229 Server，失败时立即返回；
 * 5. 把 transport 句柄和项目事件回调绑定到 Server；
 * 6. 初始化项目 UDS 业务上下文，全部成功后才置位 ready 并返回 true。
 * @return true 表示全部层初始化成功。
 * @callgraph IsoTpStm32Fdcan_Init -> CanIf_Init -> UDSServerInit -> UdsServer_Init
 */
bool UdsRuntime_Init(void)
{
  s_ready = false;//1. 先清除 ready 标志和 Server 对象，建立确定的失败默认状态；
  memset(&s_server, 0, sizeof(s_server));

  /* 先准备纯软件 transport 对象，再启动可能立刻产生中断的 FDCAN。 */
  IsoTpStm32Fdcan_Init(&s_transport);//2. 初始化 STM32 FDCAN ISO-TP 适配对象及其函数表；
  if (!CanIf_Init())// 3. 配置并启动 CanIf，失败时立即返回且不运行协议层；
  {
    return false;
  }

  if (UDSServerInit(&s_server) != UDS_OK)//4. 初始化第三方 iso14229 Server，失败时立即返回；
  {
    return false;
  }

  s_server.tp = IsoTpStm32Fdcan_GetHandle(&s_transport);//5. 把 transport 句柄和项目事件回调绑定到 Server；
  s_server.fn = UdsServer_HandleEvent;
  if (!UdsServer_Init(&s_server))//6. 初始化项目 UDS 业务上下文，全部成功后才置位 ready 并返回 true。
  {
    return false;
  }

  s_ready = true;
  return true;
}

/**
 * @brief 推进阶段3刷写任务和 UDS/ISO-TP 协议状态机。
 * 1. 调用业务层UdsServer_Task()函数，推进擦除、安全等待延时和擦除时更新s3等异步任务
 * 2. 调用服务层UDSServerPoll(&s_server)函数
 * 3. 收到目标帧时，阻止app跳转
 * @Pro 本项目采用无RTOS协作式主循环，擦除、UDS定时器和ISO-TP收发都需要被周期推进。
 * 擦除首轮由业务层等待首个0x78硬件发送确认，之后每轮最多擦除一个扇区，再轮询iso14229；
 * 若transport观察到目标诊断帧，则通知BootManager取消自动跳转。
 * 1. 检查完整诊断链是否就绪，未就绪时不访问半初始化对象；
 * 2. 推进一次项目业务后台任务，包括逐扇区擦除和安全延时；
 * 3. 轮询 iso14229 Server，使 UDS 定时器和 ISO-TP 收发状态机前进；
 * 4. 读取并清除 transport 的诊断活动标志；
 * 5. 检测到目标帧时请求 BootManager 锁定留守原因，阻止入口窗口跳转。
 * @return 无返回值。
 * @note 后台擦除在 UDSServerPoll() 前推进；首个0x78未完成发送前，业务层禁止进入Flash擦除。
 */
void UdsRuntime_Task(void)
{
  if (!s_ready)//1. 检查完整诊断链是否就绪，未就绪时不访问半初始化对象；
  {
    return;
  }

  UdsServer_Task();//2. 推进一次项目业务后台任务，包括逐扇区擦除管理，擦除时s3和安全等待计时；
  UDSServerPoll(&s_server);//3. 轮询 iso14229 Server；处理当前请求响应，发送响应，决定下一轮是继续处理当前请求还是接收一个新的请求；或是处理请求，执行一次新的handle函数；
  /* 协议层因错误BSC/TransferExit结束传输后，业务层也必须中止，不能保留孤立的下载上下文。 */
  if ((!s_server.xferIsActive) &&
      ((UpdateManager_GetState() == UPDATE_STATE_DOWNLOADING) ||
       (UpdateManager_GetState() == UPDATE_STATE_READY) ||
       (UpdateManager_GetState() == UPDATE_STATE_VERIFIED)))
  {
    UpdateManager_Abort();
  }
  //4. 读取并清除 transport 的诊断活动标志；
  if (IsoTpStm32Fdcan_TakeActivity(&s_transport))//5. 检测到目标帧时请求 BootManager 锁定留守原因，阻止入口窗口跳转。
  {
    /* 入口窗口内出现目标诊断活动后，BootManager 不再跳转 APP。 */
    BootManager_RequestStay(BOOT_REASON_DIAGNOSTIC);
  }
}

/**
 * @brief 查询 UDS 运行层就绪状态。
 * @Pro CAN已生成句柄并不等于完整诊断链可用。该接口只在CanIf、ISO-TP、iso14229和项目业务上下文均
 * 初始化成功后返回true，供启动诊断和故障记录使用，同时避免外部直接读取内部静态标志。
 * 1. 读取由 UdsRuntime_Init 维护的 ready 状态；
 * 2. 原样返回快照，不在查询期间重新初始化任何协议层。
 * @return true 表示 CAN、ISO-TP、iso14229 和业务层均已初始化。
 */
bool UdsRuntime_IsReady(void)
{
  return s_ready;
}

/**
 * @brief 为启用 UDS_CUSTOM_MILLIS 的 iso14229 提供毫秒时基。
 * @Pro 固定的iso14229库通过该平台钩子获得P2、P2*、S3、N_Bs和N_Cr相关计时，而不直接依赖STM32 HAL。
 * 本函数把HAL_GetTick适配为库要求的uint32_t毫秒值，保持第三方核心可移植且允许计数器自然回绕。
 * 1. 调用 STM32 HAL 获取当前系统毫秒计数；
 * 2. 以 uint32_t 原样返回给 iso14229，回绕由各状态机的差值算法处理。
 * @return HAL SysTick 累计毫秒值，允许 uint32_t 自然回绕。
 */
uint32_t UDSMillis(void)
{
  return HAL_GetTick();
}
