#include "boot_manager.h"
#include "boot_jump.h"
#include "boot_request.h"
#include "image_manager.h"
#include "stm32h7xx_hal.h"

#define BOOT_ENTRY_WINDOW_MS (1000U)

static uint32_t s_jump_deadline_ms;          /**< 诊断入口窗口的绝对截止 Tick。 */
volatile boot_state_t g_boot_state;          /**< 当前启动决策状态，供调试器和诊断只读观察。 */
volatile uint32_t g_boot_request_reason;     /**< 最近一次留守 Bootloader 的原因码。 */
/* RCC复位标志在清除前保存，调试器可直接观察。 */
volatile uint32_t g_boot_reset_status;       /**< 清除 RCC 标志前保存的本次原始复位原因寄存器 RSR。 */

/**
 * @brief 根据复位来源、一次性请求及镜像完整性建立启动状态。
 * @Pro RAM可能跨外部复位保留，故先保存RCC复位标志，只允许软件复位消费APP请求。
 * POR/BOR或其他复位先清除共享请求，防止残留请求生效；随后清除硬件标志，为下次判别建立新基准。
 * 合法请求优先留守，否则完整校验镜像，只有可启动镜像才开启一秒诊断窗口。
 * 1. 读取并保存 RCC 复位状态，判断本次是否为不伴随 POR/BOR 的软件复位；
 * 2. 清除硬件复位标志，非软件复位时同时清除可能残留的共享 RAM 请求；
 * 3. 尝试消费一次性 BootRequest，成功时保存原因并锁定留守状态后返回；
 * 4. 未收到有效请求时完整校验 APP，镜像无效则记录坏镜像原因并留守；
 * 5. 镜像有效时清空留守原因，计算一秒入口窗口截止时间并进入等待状态。
 * @return 无返回值，结果保存在启动状态与复位快照中。
 */
void BootManager_Init(void)
{
  uint32_t request_reason = BOOT_REASON_NONE;
  //只有"当前发生复位+不是接通电源复位+不是欠压复位”时，即软件主动复位+非电源复位+非欠压复位时，software_reset才为1
  const bool software_reset = (__HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST) != 0U) &&//软件复位标志，例如程序调用 NVIC_SystemReset() 后会置位。
                              (__HAL_RCC_GET_FLAG(RCC_FLAG_PORRST) == 0U) &&//RCC_FLAG_PORRST：上电复位标志。
                              (__HAL_RCC_GET_FLAG(RCC_FLAG_BORRST) == 0U);//RCC_FLAG_BORRST：掉电/欠压复位标志。
  g_boot_reset_status = RCC->RSR;//保存 MCU 的原始复位原因寄存器 RSR，便于后续诊断、打印或判断启动路径。
  __HAL_RCC_CLEAR_RESET_FLAGS();//读取之后立即清掉硬件复位标志，避免这些“本次复位原因”残留到下次启动。
  if (!software_reset) BootRequest_Clear();//如果非软件主动复位，清除bootrequest

  if (BootRequest_Consume(&request_reason))//Consume会清除Request内容，只有有新的内容写入Request后，BootRequest_CopyIsValid()才会校验成功
  {
    g_boot_request_reason = request_reason;//进入boot原因：来源BootRequest_Consume（）函数
    g_boot_state = BOOT_STATE_STAY_REQUESTED;//BOOT状态：收到有效的Requset，留在boot
    return;
  }

  if (!ImageManager_IsApplicationValid())//检查APP是否合法
  {
    g_boot_request_reason = BOOT_REASON_APPLICATION_BAD;//进入boot原因：APP不合法
    g_boot_state = BOOT_STATE_STAY_INVALID_APP;//当前boot状态：APP镜像无效
    return;
  }

  g_boot_request_reason = BOOT_REASON_NONE;
  s_jump_deadline_ms = HAL_GetTick() + BOOT_ENTRY_WINDOW_MS; //跳转截止时刻 = 当前系统已经运行的ms + 等待ms
  g_boot_state = BOOT_STATE_WAIT_ENTRY_WINDOW;//BOOT状态：等待窗口期间
}

/**
 * @brief 在诊断入口窗口到期后执行一次APP跳转决策。
 * @Pro 有效APP不能在Boot初始化结束后立即跳转，否则Tester没有机会通过CAN请求留在Boot。本函数由主
 * 循环反复调用，只在WAIT_ENTRY_WINDOW状态且一秒截止时间到达时把状态先改为JUMPING，再调用
 * BootJump_ToApplication；先改状态可防止跳转函数异常返回后下一轮重复进入。其他留守状态不做任何
 * 动作，使无效APP或明确升级请求始终停在可诊断Boot中。
 * 1. 检查当前状态必须仍为 WAIT_ENTRY_WINDOW；
 * 2. 用有符号差值判断当前 Tick 是否已经越过入口窗口截止时间；
 * 3. 条件满足时先把状态改为 JUMPING，再调用不可返回的 APP 跳转函数；
 * 4. 其他状态或窗口未到期时不修改任何启动决策。
 * @return 无返回值；成功跳转时控制流不再返回，跳转失败时状态保持JUMPING供调试定位。
 */
void BootManager_Task(void)
{
  if ((g_boot_state == BOOT_STATE_WAIT_ENTRY_WINDOW) &&
      ((int32_t)(HAL_GetTick() - s_jump_deadline_ms) >= 0))
  {
    g_boot_state = BOOT_STATE_JUMPING;//BOOT状态：正在跳转APP
    BootJump_ToApplication();
  }
}

/**
 * @brief 在一秒入口窗口内把启动决策锁定为留在Bootloader。
 * 1. 在CAN识别到有效诊断活动后，阻止窗口计时
 * @Pro CAN/UDS层识别到有效诊断活动后需要阻止即将发生的APP跳转，但它不应直接修改启动状态变量。本
 * 函数只接受WAIT_ENTRY_WINDOW状态，先保存请求来源再切换到STAY_REQUESTED；窗口已结束或本来因坏
 * APP留守时忽略请求，避免迟到帧覆盖更早、更准确的启动原因。
 * 1. 判断启动状态是否仍处在允许截获的诊断入口窗口；
 * 2. 窗口有效时先保存留守原因，再切换为 STAY_REQUESTED；
 * 3. 窗口外调用直接忽略，保持既有状态和原因不变。
 * @param reason `BOOT_REASON_*`原因码，用于F1A1诊断和调试追溯。
 * @return 无返回值；不在入口窗口时状态与原因均保持原值。
 */
void BootManager_RequestStay(uint32_t reason)
{
  if (g_boot_state == BOOT_STATE_WAIT_ENTRY_WINDOW)
  {
    g_boot_request_reason = reason;
    g_boot_state = BOOT_STATE_STAY_REQUESTED;
  }
}

/**
 * @brief 返回当前Boot启动决策状态。
 * @Pro 主循环、UDS诊断和调试器都需要观察启动状态，但不应直接依赖可写全局变量。本函数提供统一只读
 * 入口，阶段5的F1A1通过它编码状态；返回的是调用瞬间快照，状态转换仍只能由BootManager内部函数完成。
 * 1. 读取当前 volatile 启动状态快照；
 * 2. 原样返回枚举值，不在查询函数中触发任何状态转换。
 * @return 当前`boot_state_t`枚举值。
 */
boot_state_t BootManager_GetState(void)
{
  return g_boot_state;
}

/**
 * @brief 返回最近一次决定留在Bootloader的原因码。
 * @Pro BootRequest、APP无效和CAN诊断活动可能从不同路径改变留守原因。该函数把原因作为只读信息提供
 * 给F1A1和调试工具，使上层无需访问volatile全局；没有留守原因时返回BOOT_REASON_NONE，不会自行清除
 * 记录，因此读取诊断信息不会改变后续启动决策。
 * 1. 读取最近一次保存的 Boot 留守原因码；
 * 2. 原样返回该快照，不清除或覆盖原因记录。
 * @return 当前保存的`BOOT_REASON_*`值。
 */
uint32_t BootManager_GetRequestReason(void)
{
  return g_boot_request_reason;
}

/**
 * @brief 返回本次启动最初读取到的RCC复位状态寄存器快照。
 * @Pro STM32的复位标志必须在Boot初始化中清除，否则下一次复位会把旧原因混入新原因；但清除后诊断层
 * 又无法直接读取现场。因此BootManager_Init先保存RCC->RSR，本函数再以只读API提供给0x22 DID，保持
 * UDS层不直接依赖RCC寄存器。返回的是原始位图，Tester可同时识别软件、看门狗、上电等复合标志。
 * 1. 读取 BootManager_Init 在清除硬件标志前保存的 RSR 快照；
 * 2. 原样返回全部复位原因位，不访问或清除 RCC 硬件寄存器。
 * @return 清除硬件复位标志前保存的32位RCC->RSR值。
 */
uint32_t BootManager_GetResetStatus(void)
{
  return g_boot_reset_status;
}
