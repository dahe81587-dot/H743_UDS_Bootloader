<span style="background:#FF9999;">Bootmanager</span>

<span style="background:#66FF66;">结构体和宏定义：</span>

1. BOOT_REASON_xxx

   1. none、APPUpdate、Diagnostic、bad

2. boot_state_t结构体

   1. Stay
      1. 请求、非法
   2. wait_entry_window
   3. Jumping

3. boot_request_t结构体

   1. magic、magic_inverse、reason、sequence、payload、crc32

4. **__attribute__**((section(".boot_request"), used, aligned(32)))

   **volatile** boot_request_t g_boot_request;

   1. 位于共享区的boot_request_t结构体实例

<span style="background:#99CCFF;">主要函数：</span>

1. **void** **BootManager_Init**(**void**)
   1. 判断本次是否为不伴随 POR/BOR 的软件复位；非软件复位时同时清除可能残留的共享 RAM 请求；
      1. 软件、上电、欠压复位
   2. 读取并保存 RCC 复位状态，清除硬件复位标志
   3. 尝试消费一次性 BootRequest，成功时保存原因并锁定留守状态后返回；
   4. 未收到有效请求时完整校验 APP，镜像无效则记录坏镜像原因并留守；
   5. 镜像有效时清空留守原因，计算一秒入口窗口截止时间并进入等待状态。
2. **void** **BootManager_Task**(**void**)
   1. 当前状态为*BOOT_STATE_WAIT_ENTRY_WINDOW*且窗口超时，设置Jumping状态，并跳转。
3. **void** **BootManager_RequestStay**(uint32_t reason)
   1.  在CAN识别到有效诊断活动后，阻止窗口计时





<span style="background:#FF9999;">AppTask</span>

<span style="background:#99FF99;">结构体和宏定义：</span>

1. app_boot_state_t;：

   1. **typedef** **enum** {

        *APP_BOOT_IDLE*,       /**< 当前没有待处理的 Bootloader 复位事务。 */

        *APP_BOOT_PREPARING*,  /**< 正在等待输出安全和 NVM 保存完成。 */ //共享RAM已写好

        *APP_BOOT_WAIT_TX*,    /**< BootRequest 已写入，诊断事务等待肯定响应发送确认。 */

        *APP_BOOT_RESETTING*,  /**< 全部条件通过，正在执行不可返回的系统复位。 */

        *APP_BOOT_FAILED*      /**< 条件撤销或阶段超时，事务已取消。 */

      } app_boot_state_t;

2. 事务上下文

   1. | 变量               | 作用                             |
      | ------------------ | -------------------------------- |
      | `s_reason`         | 本次为什么进入 Bootloader        |
      | `s_token`          | 本次事务编号                     |
      | `s_diagnostic`     | 是否必须等待诊断肯定响应发送完成 |
      | `s_confirmed`      | 本次响应是否已确认发送完成       |
      | `s_deadline`       | 当前阶段的超时时刻               |
      | `g_app_boot_state` | 当前状态机阶段                   |



<span style="background:#99FFFF;">函数：</span>

1. uint32_t **AppBoot_Begin**(uint32_t reason, bool diagnostic)
   1. 是否拒绝创建新事务：
      1. 检查进入 Bootloader 的请求是否合法；
      2. 检查当前是否允许升级；
      3. 确保没有另一个事务正在执行；
   2. 清除上一次可能残留的 `BootRequest`；
   3. 建立新的事务令牌并保存事务参数；
   4. 将状态设置成 `APP_BOOT_PREPARING`
2. **void** **AppBoot_Task**(**void**)
   1. 取得业务层排入的请求原因，非零时先清零全局标志再建立非诊断事务；
   2. 仅在 PREPARING 或 WAIT_TX 状态继续执行安全复位状态机；
   3. 升级许可撤销或阶段超时时清除共享请求并进入 FAILED；
   4. PREPARING 阶段等待输出安全和 NVM 保存完成，再写 BootRequest 并进入 WAIT_TX；
   5. WAIT_TX 期间再次核对安全条件，条件丢失则取消事务；
   6. 诊断事务继续等待匹配令牌的真实响应确认，非诊断事务无需此条件；
   7. 所有门槛通过后进入 RESETTING，最后喂狗、关中断、执行屏障并系统复位。



<span style="background:#FF9999;">CANIF</span>

<span style="background:#FF9999;">CANTp</span>

<span style="background:#99FF99;">结构体和宏定义</span>

1. iso14229_stm32_fdcan_t结构体
   1. UDSTp_t结构体，包含send、recv和poll三类函数指针，用于绑定到对应函数实体

<span style="background:#99FFFF;">函数：</span>

1. **void** **IsoTpStm32Fdcan_Init**(iso14229_stm32_fdcan_t *transport)
   1. 清零 transport 并安装 iso14229 所需函数指针。

<span style="background:#FF9999;">Iso14229服务层</span>

<span style="background:#99FF99;">结构体和宏定义：</span>

1. UDSServer
2. UDSEvent_t

<span style="background:#FF9999;">UDS业务层</span>

<span style="background:#99FF99;">结构体和宏定义：</span>

1. **static** uds_server_context_t s_uds;

<span style="background:#FF9999;">UDS_runtime</span>

<span style="background:#99FF99;">结构体和宏定义</span>

1. UDSServer：

<span style="border:1px solid #99FFFF; background:#99FFFF;">函数：</span>

1. bool **UdsRuntime_Init**(**void**)<span style="background:#99FFFF;"></span>
   1. 初始化ISOTP、CANif、ISO14229server和Udsserver	
   2.  tp和fn指针
   3. s_ready
2. **void** **UdsRuntime_Task**(**void**)
   1. 调用业务层UdsServer_Task()函数，推进擦除、安全等待延时和擦除时更新s3等异步任务
   2. 调用服务层UDSServerPoll(&s_server)函数
   3. 收到目标帧时，阻止app**跳转**