# UDS Server 业务层函数实现解析

日期：2026-09-10

分析对象：

- `H743_UDS_Boot/App/Src/uds_server.c`
- `H743_UDS_Boot/App/Inc/uds_server.h`
- `H743_UDS_Boot/App/Src/uds_runtime.c`
- `ThirdParty/iso14229/iso14229.c/.h`
- `H743_UDS_Boot/App/Src/update_manager.c`

本文解释的是当前工程中已经存在的实现，不把第三方库的全部能力、未来量产安全方案或尚未启用的UDS服务当成当前功能。

---

## 1. 先看主线：`uds_server`究竟负责什么

`uds_server.c`不是CAN驱动，也不是ISO-TP分包程序，更不是完整的UDS协议解析器。它位于第三方`iso14229`协议核心和本项目Bootloader业务之间，负责回答下面这些项目相关问题：

1. 当前会话是否允许执行该服务；
2. 当前SecurityAccess是否已经解锁；
3. 0x31应启动擦除还是校验CRC；
4. 0x34声明的地址和长度能否交给下载状态机；
5. 0x36数据应如何交给`UpdateManager`；
6. 0x37什么时候可以把新镜像提交为可启动镜像；
7. 0x22应返回哪些Boot、APP、升级、安全和看门狗信息；
8. 0x11的肯定响应真正发出后，什么时候才允许复位。

因此，`uds_server`可以概括为：

> 把第三方协议栈产生的标准UDS事件，转换为本项目的权限判断、状态机调用、诊断数据和NRC返回值。

本文使用的主要源码入口如下，行号对应本次分析时的工程版本：

| 入口 | 位置 | 阅读目的 |
|---|---|---|
| `uds_server_context_t` | `uds_server.c:56` | 理解项目业务私有状态 |
| `UdsServer_Init` | `uds_server.c:803` | 理解业务对象如何初始化 |
| `UdsServer_Task` | `uds_server.c:827` | 理解后台擦除与安全延时 |
| `UdsServer_HandleEvent` | `uds_server.c:855` | 理解所有UDS事件如何路由 |
| `UdsRuntime_Init/Task` | `uds_runtime.c:39/80` | 理解第三方核心、适配层和业务层如何装配 |
| `UDSServer_t`及事件参数 | `iso14229.h:887-1013` | 理解`server`与`arg`成员来源 |
| `UDSServerPoll` | `iso14229.c:2443` | 理解第三方核心何时触发业务回调 |
| `UpdateManager`接口 | `update_manager.c:109-514` | 理解业务回调产生的实际下载状态变化 |

### 1.1 所处层级

```mermaid
flowchart TB
    A["Tester请求"] --> B["CanIf / ISO-TP"]
    B --> C["iso14229通用Server"]
    C -->|"UDSEvent + 参数结构"| D["UdsServer_HandleEvent"]
    D --> E["会话与安全策略"]
    D --> F["UpdateManager"]
    D --> G["Boot/Image/Watchdog状态"]
    F --> H["ImageManager / FlashIf / CRC32"]
    D -->|"PositiveResponse或NRC"| C
    C --> B
    B --> A
```

| 层级 | 主要位置 | 职责 | 与`uds_server`的关系 |
|---|---|---|---|
| CAN接口层 | `App/Src/can_if.c` | 过滤、收帧队列、发送和Tx完成确认 | 为0x11提供物理发送确认，不解释UDS |
| ISO-TP适配层 | `Middleware/Port/Src/iso14229_stm32_fdcan.c` | SF/FF/CF/FC、重组、分段、超时 | 向第三方核心交付完整UDS PDU |
| 通用UDS核心 | `ThirdParty/iso14229/iso14229.c` | SID解析、格式检查、响应组装、P2/S3、BSC | 通过`UDSEvent_t`调用`uds_server` |
| 项目UDS业务层 | `App/Src/uds_server.c` | 权限、例程、DID、刷写路由、NRC映射 | 本文重点 |
| 更新状态机 | `App/Src/update_manager.c` | 擦除、下载、写入、CRC和最终提交 | 接收业务层已经授权的刷写动作 |
| 镜像/硬件层 | `image_manager.c`、`flash_if.c` | 镜像有效性、Flash边界和实际擦写 | 不直接解析SID或会话 |

### 1.2 明确边界

`uds_server`负责：

- 项目支持哪些会话、DID和RoutineIdentifier；
- 编程服务的会话与安全授权；
- 开发级Seed/Key和失败延时；
- 把`UpdateManager`结果转换为UDS响应；
- 刷新S3、处理会话退出；
- 安排并确认ECU复位。

`uds_server`不负责：

- 解析CAN帧或ISO-TP PCI；
- 检查0x36的BlockSequenceCounter；
- 计算Flash扇区、解锁Flash或直接写寄存器；
- 决定APP向量表的合法范围；
- 实现量产级密码学安全。

---

## 2. 三条运行主线

### 2.1 初始化主线

初始化入口在`UdsRuntime_Init()`：

```text
UdsRuntime_Init
├─ 清零 s_server，默认 s_ready=false
├─ IsoTpStm32Fdcan_Init(&s_transport)
├─ CanIf_Init()
├─ UDSServerInit(&s_server)
├─ s_server.tp = ISO-TP适配层句柄
├─ s_server.fn = UdsServer_HandleEvent
├─ UdsServer_Init(&s_server)
└─ s_ready=true
```

其中最关键的是：

```c
s_server.tp = IsoTpStm32Fdcan_GetHandle(&s_transport);
s_server.fn = UdsServer_HandleEvent;
```

- `tp`建立“第三方UDS核心→ISO-TP适配层”的连接；
- `fn`建立“第三方UDS核心→项目UDS业务层”的连接。

`UdsServer_Init()`随后把同一个`UDSServer_t`地址保存到`s_uds.server`。所以`s_server`和`s_uds.server`不是两个服务器：前者是实际对象，后者只是业务上下文保存的指针。

### 2.2 周期调度主线

主循环每轮调用`UdsRuntime_Task()`，内部顺序是：

```text
UdsServer_Task()
    ├─ 更新SecurityAccess延时
    ├─ 推进一个异步擦除步骤
    └─ 擦除期间刷新S3

UDSServerPoll()
    ├─ 检查S3和计划复位
    ├─ 推进ISO-TP
    ├─ 接收完整UDS请求
    ├─ 按SID执行第三方处理函数
    ├─ EmitEvent(...)
    └─ UdsServer_HandleEvent(...)
```

先执行`UdsServer_Task()`、再执行`UDSServerPoll()`很重要：异步擦除状态会先推进，随后重入的0x31处理就能看到最新状态。

### 2.3 刷写业务主线

```mermaid
sequenceDiagram
    participant T as Tester
    participant K as iso14229 Core
    participant S as uds_server
    participant M as UpdateManager

    T->>K: 0x10 02 ProgrammingSession
    K->>S: UDS_EVT_DiagSessCtrl
    S-->>K: 会话允许 + P2/P2*

    T->>K: 0x27 01 RequestSeed
    K->>S: UDS_EVT_SecAccessRequestSeed
    S-->>K: 4字节Seed
    T->>K: 0x27 02 SendKey
    K->>S: UDS_EVT_SecAccessValidateKey
    S-->>K: 解锁或NRC

    T->>K: 0x31 01 FF00
    K->>S: UDS_EVT_RoutineCtrl
    S->>M: StartErase / 查询状态
    S-->>K: 0x78直到擦除结束

    T->>K: 0x34 地址+长度
    K->>S: UDS_EVT_RequestDownload
    S->>M: BeginDownload

    loop 每个数据块
        T->>K: 0x36 BSC+数据
        K->>K: 校验BSC
        K->>S: UDS_EVT_TransferData
        S->>M: Write
    end

    T->>K: 0x31 FF01或0x37 CRC
    K->>S: RoutineCtrl / TransferExit
    S->>M: Verify / Finish
    M-->>S: CRC及提交结果
    S-->>K: 肯定响应或NRC
```

---

## 3. 常量：业务规则如何集中表达

| 常量 | 当前值 | 作用 | 与其他成员的关系 |
|---|---:|---|---|
| `UDS_ROUTINE_ERASE_APPLICATION` | `0xFF00` | 项目自定义APP擦除例程 | 路由到`UpdateManager_StartErase()` |
| `UDS_ROUTINE_VERIFY_IMAGE` | `0xFF01` | 项目自定义镜像CRC验证例程 | 路由到`UpdateManager_Verify()` |
| `UDS_PROGRAMMING_MAX_BLOCK_LENGTH` | `256` | 0x34响应公布的完整0x36最大长度 | 受当前ISO-TP 256字节上限约束 |
| `UDS_SECURITY_MAX_FAILED_KEYS` | `3` | 连续错误Key阈值 | 控制`failed_key_count`何时启动延时 |
| `UDS_SECURITY_RETRY_DELAY_MS` | `10000` | 三次失败后的等待时间 | 形成`security_delay_deadline_ms` |
| `UDS_RESET_DELAY_MS` | `100` | 0x51响应后的协议计划延时 | 实际复位还要通过CAN Tx完成确认 |
| `UDS_DID_BOOT_SOFTWARE_ID` | `0xF180` | Boot软件标识 | 由0x22读取 |
| `UDS_DID_APPLICATION_SOFTWARE_ID` | `0xF181` | APP版本和CRC | 来自有效镜像元数据 |
| `UDS_DID_UPDATE_STATUS` | `0xF1A0` | 当前更新状态 | 来自`update_status_t` |
| `UDS_DID_BOOT_RUNTIME_STATUS` | `0xF1A1` | Boot状态、请求和复位原因 | 来自BootManager和ImageManager |
| `UDS_DID_SECURITY_STATUS` | `0xF1A2` | 失败次数、延时和解锁等级 | 来自`s_uds`及`UDSServer_t` |
| `UDS_DID_WATCHDOG_STATUS` | `0xF1A3` | 看门狗统计 | 来自`watchdog_status_t` |
| `UDS_DID_LAST_UPDATE_FAILURE` | `0xF1A4` | 最近更新失败信息 | 来自`update_status_t`失败快照 |
| `UDS_STATUS_FORMAT_VERSION` | `1` | 自定义DID数据布局版本 | DID扩字段或改变布局时应递增 |

---

## 4. 核心结构体及成员关系

### 4.1 `uds_server_context_t`：项目业务私有状态

```c
typedef struct
{
    UDSServer_t *server;
    uint32_t active_seed;
    uint32_t seed_counter;
    uint8_t failed_key_count;
    bool security_delay_active;
    uint32_t security_delay_deadline_ms;
    bool erase_request_active;
    uint32_t reset_deadline_ms;
} uds_server_context_t;
```

该结构体只有一个静态实例`s_uds`，说明当前实现是单服务器、单Tester事务模型。

| 成员 | 谁写入 | 谁读取 | 具体作用 | 关联约束 |
|---|---|---|---|---|
| `server` | `UdsServer_Init` | `UdsServer_Task` | 指向已由第三方初始化的Server对象 | 不能与`UdsRuntime`中的`s_server`生命周期分离 |
| `active_seed` | `OnSecuritySeed/Key`、会话退出 | `OnSecurityKey` | 保存当前尚未消费的Seed | `0`表示没有合法挑战；一次Key尝试后立即清零 |
| `seed_counter` | `GenerateSeed` | `GenerateSeed`、DID F1A2 | 同一次上电中增加Seed差异 | 与UID、Tick共同混合，不具备密码学安全性 |
| `failed_key_count` | `OnSecurityKey`、延时到期 | `OnSecurityKey`、DID F1A2 | 记录连续错误Key次数 | 达到3次启动10秒延时；切换会话不能绕过活动延时 |
| `security_delay_active` | `OnSecurityKey`、`UpdateSecurityDelay` | Seed/Key处理、DID F1A2 | 明确表示是否拒绝新的安全访问尝试 | 为true时Seed和Key请求返回NRC 0x37 |
| `security_delay_deadline_ms` | `OnSecurityKey` | `UpdateSecurityDelay`、剩余时间函数 | 绝对HAL Tick截止值 | 必须用回绕安全差值判断，不能直接长期比较大小 |
| `erase_request_active` | `OnRoutineControl`、会话超时 | `OnRoutineControl` | 区分FF00首次进入和后续轮询 | 它描述UDS请求生命周期，实际擦除状态在`UpdateManager` |
| `reset_deadline_ms` | `OnEcuReset` | `ProcessReset` | 等待本次0x51物理发送确认的最长期限 | 与第三方`ecuResetScheduled`、CanIf Tx掩码共同工作 |

这些成员不是彼此独立的布尔量。最重要的组合关系是：

```text
active_seed != 0
    表示已经发过Seed，允许校验一次Key

failed_key_count >= 3
    → security_delay_active = true
    → security_delay_deadline_ms = now + 10000

erase_request_active = true
    不等于Flash一定正在擦除
    还必须结合 UpdateManager_GetState() 判断

server->ecuResetScheduled != 0
    + CanIf_ResetResponseComplete() == true
    → 才允许 NVIC_SystemReset()
```

### 4.2 `UDSServer_t`：第三方核心的协议状态

`UDSServer_t`定义在`ThirdParty/iso14229/iso14229.h`。`uds_server.c`重点使用下面这些成员：

| 成员 | 协议含义 | `uds_server`如何使用 |
|---|---|---|
| `tp` | 绑定的传输层接口 | 由`UdsRuntime_Init`连接到ISO-TP适配层 |
| `fn` | 项目业务事件回调 | 指向`UdsServer_HandleEvent` |
| `p2_ms/p2_star_ms` | 正常响应和0x78后的时间参数 | 0x10处理返回新值，第三方核心保存 |
| `s3_ms` | 非默认会话无活动超时 | 擦除期间用于主动延长S3 |
| `ecuResetScheduled` | 已接受0x11、等待执行复位 | `ProcessReset`检查并在超时时取消 |
| `s3_session_timeout_timer` | S3绝对截止Tick | 每个有效业务事件和长擦除期间刷新 |
| `xferIsActive` | 0x34到0x37之间的第三方传输事务 | 会话超时时清零 |
| `xferBlockSequenceCounter` | 下一条0x36期望BSC | 由第三方核心维护，不由`uds_server`重复检查 |
| `xferTotalBytes/xferByteCounter` | 0x34声明量和0x36累计量 | 第三方核心做协议计数，UpdateManager另做Flash安全计数 |
| `sessionType` | 当前诊断会话 | 所有编程服务的第一道权限条件 |
| `securityLevel` | 当前已解锁等级 | 编程服务的第二道权限条件 |
| `RCRRP` | 正在使用ResponsePending | FF00异步擦除会触发该机制 |
| `requestInProgress` | 请求已处理但响应未发送完 | 防止响应期间覆盖事务 |
| `notReadyToReceive` | 暂停接收新请求 | 保护挂起响应和计划复位事务 |
| `r.recv_buf` | 当前完整请求PDU | 0x11读取原始子功能的抑制响应位 |

为什么第三方和`UpdateManager`都保存传输计数？两者职责不同：

- `UDSServer_t`保存的是ISO 14229层事务，例如BSC和协议声明的总字节数；
- `UpdateManager`保存的是实际写入状态，例如接管字节数、Flash Word拼包、首块暂存和提交状态。

这种“双重检查”不是重复浪费，而是协议边界与存储安全边界各自独立防守。

### 4.3 事件参数结构体：`void *arg`如何获得真实类型

第三方`EmitEvent()`根据事件创建对应参数结构体，再把其地址作为`void *`传入。`UdsServer_HandleEvent()`必须依据`event`进行一一对应的强制转换。

| 事件 | 参数类型 | 关键成员 | 业务用途 |
|---|---|---|---|
| `UDS_EVT_DiagSessCtrl` | `UDSDiagSessCtrlArgs_t` | `type/p2_ms/p2_star_ms` | 会话选择和时间参数输出 |
| `UDS_EVT_EcuReset` | `UDSECUResetArgs_t` | `type/powerDownTimeMillis` | 复位类型与响应后延时 |
| `UDS_EVT_ReadDataByIdent` | `UDSRDBIArgs_t` | `dataId/copy` | 选择DID并安全复制响应 |
| `UDS_EVT_SecAccessRequestSeed` | `UDSSecAccessRequestSeedArgs_t` | `level/dataRecord/len/copySeed` | 校验Seed请求并返回挑战 |
| `UDS_EVT_SecAccessValidateKey` | `UDSSecAccessValidateKeyArgs_t` | `level/key/len` | 校验Tester Key |
| `UDS_EVT_RoutineCtrl` | `UDSRoutineCtrlArgs_t` | `ctrlType/id/optionRecord/len` | 路由FF00和FF01 |
| `UDS_EVT_RequestDownload` | `UDSRequestDownloadArgs_t` | `addr/size/dataFormatIdentifier/maxNumberOfBlockLength` | 建立下载上下文并输出最大块长 |
| `UDS_EVT_TransferData` | `UDSTransferDataArgs_t` | `data/len/copyResponse` | 把当前块交给更新状态机 |
| `UDS_EVT_RequestTransferExit` | `UDSRequestTransferExitArgs_t` | `data/len/copyResponse` | 解析可选CRC并完成提交 |

`copy`、`copySeed`、`copyResponse`不是普通内存复制函数。它们由第三方库提供，会检查Server发送缓冲剩余容量，防止业务层写越界。因此业务层应通过回调返回响应数据，不应直接任意修改`send_buf`。

### 4.4 `UpdateManager`的状态与结果

`uds_server`只发出业务动作，真正的下载生命周期由`update_state_t`维护：

```mermaid
stateDiagram-v2
    [*] --> IDLE
    IDLE --> ERASING: FF00首次请求
    ERASING --> ERASED: 后台擦除完成
    ERASED --> DOWNLOADING: 0x34成功
    DOWNLOADING --> READY: 0x36收齐
    READY --> VERIFIED: FF01或0x37 CRC正确
    VERIFIED --> COMMITTED: 元数据与首块提交
    ERASING --> ERROR: Flash失败
    DOWNLOADING --> ERROR: 写入失败
    READY --> ERROR: CRC/向量/提交失败
```

`update_result_t`则是协议无关结果。`UdsServer_MapUpdateResult()`把它统一映射为Tester能理解的PositiveResponse或NRC。

---

## 5. 按主线顺序分析函数实现

### 5.1 `UdsServer_Init()`：建立确定的业务初始状态

调用方：`UdsRuntime_Init()`。

执行顺序：

1. `server == NULL`时返回`false`，防止保存无效对象；
2. `memset(&s_uds, 0, sizeof(s_uds))`一次清零所有私有状态；
3. `s_uds.server = server`建立业务上下文到第三方Server的反向连接；
4. `UpdateManager_Init()`清空更新状态并读取已有升级计数；
5. 返回`true`，允许`UdsRuntime`置位`s_ready`。

这里先整体清零、再绑定指针，能够保证`active_seed=0`、无安全延时、无擦除请求、无复位等待。若只单独初始化部分成员，新版本增加成员时很容易遗漏。

### 5.2 `UdsServer_Task()`：非阻塞后台推进

调用方：`UdsRuntime_Task()`，每轮主循环一次。

执行顺序：

1. 读取`HAL_GetTick()`并调用`UdsServer_UpdateSecurityDelay()`；
2. 调用`UpdateManager_Task()`，每轮最多推进一个擦除步骤；
3. 检查`s_uds.server`有效、更新仍忙、当前不是默认会话；
4. 满足条件时设置：

```c
server->s3_session_timeout_timer = HAL_GetTick() + server->s3_ms;
```

长擦除期间Tester可能只等待0x78，没有新的普通请求。主动刷新S3可以避免编程会话在擦除尚未完成时自动退出。

### 5.3 `UdsServer_HandleEvent()`：所有业务事件的唯一总路由

这是整个文件最重要的入口。

### 第一步：把业务请求视为诊断活动

只要Server有效、当前不是默认会话，并且事件不是SessionTimeout或Err，就刷新S3截止时间。这样0x22、0x27、0x31、0x34等业务请求都能延长会话，而不只依赖0x10或0x3E。

### 第二步：依据`event`转换`arg`

例如：

```c
case UDS_EVT_RequestDownload:
    return UdsServer_OnRequestDownload(
        server, (UDSRequestDownloadArgs_t *)arg);
```

这里的强制转换成立，依赖第三方`EmitEvent()`严格遵守“事件类型与参数结构体一一对应”的合同。不能脱离`event`猜测`arg`类型。

### 第三步：处理生命周期事件

`UDS_EVT_SessionTimeout`不是普通SID回调，它执行统一清理：

- 会话回到默认会话；
- `securityLevel=0`重新上锁；
- `xferIsActive=false`终止第三方传输；
- 清除活动Seed和擦除请求标志；
- 调用`UpdateManager_Abort()`中止未提交事务。

`UDS_EVT_DoScheduledReset`调用`UdsServer_ProcessReset()`；`UDS_EVT_Err`当前只保持服务器继续运行；未知事件返回`ServiceNotSupported`。

### 5.4 `UdsServer_OnSessionControl()`：0x10会话策略

执行顺序：

1. 检查`server`和`args`；
2. 只接受Default、Programming和Extended三种会话；
3. 向第三方输出`P2=50 ms`、`P2*=5000 ms`；
4. 若目标不是Programming Session，则：
   - `securityLevel=0`；
   - `active_seed=0`；
   - `UpdateManager_Abort()`；
5. 返回肯定响应，由第三方核心真正更新`sessionType`。

当前代码不会在切换会话时清除活动的失败延时，这意味着Tester不能靠离开再进入编程会话绕过三次失败后的10秒等待。

### 5.5 SecurityAccess辅助函数

### `UdsServer_TimeReached(now, deadline)`

核心表达式：

```c
(int32_t)(now_ms - deadline_ms) >= 0
```

先按无符号数相减，允许32位Tick自然回绕；再解释为有符号数，非负表示已经到期。前提是单次定时间隔小于`2^31 ms`，当前10秒显然满足。

### `UdsServer_UpdateSecurityDelay(now)`

- 未激活延时：不修改任何成员；
- 延时未到：保持锁定；
- 延时到期：同时清除`security_delay_active`、`deadline`和`failed_key_count`。

这三个成员必须一起恢复，否则可能出现“标志已解锁但失败次数仍立即触发阈值”的不一致状态。

### `UdsServer_GetSecurityDelayRemaining(now)`

先调用更新函数处理刚刚到期的情况，再返回`deadline-now`。因此DID F1A2不会把已经过期的无符号差值误报为巨大剩余时间。

### `UdsServer_GenerateSeed()`

执行顺序：

1. `seed_counter`递增；
2. 混合UID0、左移后的UID1、HAL Tick和计数器乘固定常量；
3. 若结果为0，替换为固定非零数；
4. 返回Seed。

该算法只减少开发联调时的重复，不包含ECU秘密材料，不能作为量产安全方案。

### `UdsServer_CalculateDevelopmentKey(seed)`

```text
mixed = seed XOR 0xC3A5F17D
mixed = ROL32(mixed, 7)
key   = mixed + 0x13579BDF
```

`(mixed << 7) | (mixed >> 25)`实现32位循环左移7位。该函数公开在头文件中，是为了让PC测试工具或主机测试复用同一算法。

### 5.6 `UdsServer_OnSecuritySeed()`：0x27奇数子功能

执行顺序：

1. 检查Server、参数和`copySeed`回调；
2. 要求当前是Programming Session；
3. 要求安全等级为`0x01`且附加记录长度为0；
4. 更新失败延时；活动期间返回NRC `0x37`；
5. 生成非零Seed并保存到`s_uds.active_seed`；
6. 使用`UdsServer_WriteU32Be()`编码为4字节大端；
7. 通过`copySeed`安全写入肯定响应。

保存`active_seed`是Seed/Key两步事务之间的连接。若不保存，ECU无法证明收到的Key对应最近一次挑战。

### 5.7 `UdsServer_OnSecurityKey()`：0x27偶数子功能

执行顺序：

1. 检查Server、参数和Programming Session；
2. 更新并检查10秒延时；
3. 校验等级、Key指针、长度必须为4，以及必须存在未消费Seed；
4. 用`ReadU32Be`解析Tester Key；
5. 用`CalculateDevelopmentKey(active_seed)`计算期望值；
6. Key错误时立即清零`active_seed`，保证一个Seed只尝试一次；
7. 增加`failed_key_count`；达到3次时启动10秒延时并返回`ExceedNumberOfAttempts`；
8. 未达到阈值返回`InvalidKey`；
9. Key正确时清除Seed、失败次数和延时状态，返回肯定响应；
10. 第三方核心收到肯定结果后更新`server->securityLevel`。

这里业务函数本身不直接设置`securityLevel`，因为该协议状态由第三方0x27处理函数统一维护。

### 5.8 `UdsServer_ProgrammingIsAllowed()`：编程服务统一授权门

只有以下三个条件同时成立才返回`true`：

```text
server有效
AND sessionType == ProgrammingSession
AND securityLevel == 0x01
```

0x31、0x34、0x36和0x37都复用该函数，避免某个高风险服务漏掉会话或安全检查。

### 5.9 `UdsServer_OnRoutineControl()`：0x31擦除与CRC例程

### 公共检查

1. Server和参数有效；
2. 当前处于Programming Session；
3. 已经通过SecurityAccess；
4. 只支持StartRoutine控制类型。

### FF00擦除分支

首次请求时：

```c
UpdateManager_StartErase();
s_uds.erase_request_active = true;
return NRC_0x78;
```

后续第三方栈重新进入回调时：

- 状态仍为`ERASING`：继续返回0x78；
- 状态为`ERASED`：清除活动标志并返回肯定响应；
- 其他状态：清除活动标志并返回GeneralProgrammingFailure。

`erase_request_active`负责UDS层“这是首次启动还是后续查询”，`UpdateManager_GetState()`负责Flash层“擦除实际进行到哪里”。二者必须联合判断。

当前实现用`(void)UpdateManager_StartErase()`显式忽略首次启动的直接返回值，因此第一次总是先返回0x78。如果底层没有成功进入`ERASING`，下一次回调会依据实际状态返回GeneralProgrammingFailure。理解调试日志时应同时查看首次Routine响应和下一轮`UpdateManager`状态。

### FF01校验分支

要求`optionRecord`存在且长度为4，按大端解析期望CRC，再调用`UpdateManager_Verify()`。FF01只验证，不执行最终首块提交；最终可启动状态仍由0x37的`Finish()`建立。

### 5.10 `UdsServer_OnRequestDownload()`：0x34建立下载上下文

执行顺序：

1. 检查参数、编程会话和安全权限；
2. 只接受`dataFormatIdentifier==0`，即当前不支持压缩和加密；
3. 使用`(uint32_t)(uintptr_t)args->addr`把第三方通用地址指针转换为H743 32位地址；
4. 调用`UpdateManager_BeginDownload(address, size)`；
5. 成功时设置`maxNumberOfBlockLength=256`；
6. 把内部结果映射成UDS响应。

0x34本身不写Flash。它只建立“后续0x36应写到哪里、总共接收多少字节”的事务合同。

### 5.11 `UdsServer_OnTransferData()`：0x36写入一块数据

第三方核心已经完成：

- 请求长度和格式解析；
- BlockSequenceCounter校验；
- 提取不含SID和BSC的数据区。

项目函数只执行：

1. 参数检查；
2. Programming Session检查；
3. 安全解锁检查；
4. `UpdateManager_Write(args->data, args->len)`；
5. 结果映射为UDS响应。

`UpdateManager_Write()`继续负责总长度限制、32字节Flash Word拼包和APP首块暂存。因此`uds_server`不能直接把`args->data`写入Flash。

### 5.12 `UdsServer_OnRequestTransferExit()`：0x37验证并最终提交

这是单槽刷写从“数据接收完成”进入“镜像可启动”的唯一提交入口。

局部变量关系：

| 变量 | 作用 |
|---|---|
| `crc_is_provided` | 区分本次0x37是否直接携带CRC |
| `expected_crc` | 解析出的Tester期望CRC；无参数时保持0且由布尔量指示忽略 |
| `result` | `UpdateManager_Finish()`的协议无关结果 |
| `status` | 成功提交后的状态快照 |
| `response_crc[4]` | 返回Tester的实际CRC大端编码 |

执行顺序：

1. 检查参数、编程会话和安全权限；
2. 只允许0字节或4字节参数；
3. 4字节时解析期望CRC；
4. 调用`UpdateManager_Finish(expected_crc, crc_is_provided, 0)`；
5. 失败时立即映射NRC，不生成成功数据；
6. 成功后读取`calculated_crc32`；
7. 编码为4字节响应；
8. 有`copyResponse`时安全复制，否则只返回普通肯定响应。

`expected_crc=0`不能单独表示“未提供CRC”，因为合法CRC也可能为0，所以必须额外传递`crc_is_provided`。

### 5.13 `UdsServer_OnReadDataByIdentifier()`：0x22状态聚合器

该函数不直接返回内部结构体的二进制内存，而是显式构造固定格式响应，原因是：

- 结构体可能存在填充字节；
- STM32为小端，UDS多字节字段要求大端；
- 固件升级后结构体布局可能变化；
- 未初始化字节不能泄露给Tester。

因此每个二进制DID都先`memset(response, 0, length)`，再逐字段填写。

| DID | 数据来源 | 当前输出重点 |
|---|---|---|
| F180 | 固定字符串 | `H743-UDS-BL-0.3` |
| F181 | `ImageManager`元数据 | APP版本、镜像CRC；元数据无效时返回全零 |
| F1A0 | `UpdateManager_GetStatus` | 状态、最近结果、总长度、接收量、CRC、HAL错误、更新计数 |
| F1A1 | BootManager、ImageManager、HAL Tick | Boot状态、APP有效标志、请求原因、复位状态、运行时间 |
| F1A2 | `s_uds`、`server` | 失败次数、延时活动标志、安全等级、剩余延时、Seed计数 |
| F1A3 | `Watchdog_GetStatus` | 初始化/服务/长操作标志及喂狗统计 |
| F1A4 | `UpdateManager`失败快照 | 最近失败结果、失败前状态、HAL错误、失败计数和所属升级计数 |

未知DID返回`RequestOutOfRange`。所有成功数据最终通过`args->copy()`进入第三方发送缓冲。

### 5.14 `UdsServer_OnEcuReset()`与`UdsServer_ProcessReset()`：安全复位闭环

### 接受0x11请求

`OnEcuReset()`按以下顺序执行：

1. 检查Server和参数；
2. 只接受HardReset；
3. `UpdateManager_IsBusy()`为true时拒绝复位，避免中断擦除或下载；
4. 检查原始子功能的bit7，拒绝SuppressPositiveResponse；
5. `CanIf_ArmResetResponse()`清除历史Tx记录并武装本次0x51跟踪；
6. 设置最长确认截止时间`now+1000 ms`；
7. 向第三方提供`powerDownTimeMillis=100 ms`；
8. 返回肯定响应，让第三方先组织并发送0x51。

### 执行计划复位

第三方到达计划时间后产生`UDS_EVT_DoScheduledReset`，再进入`ProcessReset()`：

1. 没有有效Server或计划标志时返回；
2. `CanIf_ResetResponseComplete()`证明本次0x51已经由FDCAN硬件成功发送，则调用`NVIC_SystemReset()`；
3. 若1000 ms仍未确认，取消`ecuResetScheduled`；
4. 尚未成功也未超时时保持计划，下一轮继续检查。

```mermaid
sequenceDiagram
    participant T as Tester
    participant S as uds_server
    participant K as iso14229
    participant C as CanIf/FDCAN

    T->>K: 0x11 01
    K->>S: UDS_EVT_EcuReset
    S->>C: ArmResetResponse
    S-->>K: Positive + 100ms
    K->>C: 发送0x51
    C->>C: 记录本次Tx Buffer位
    K->>S: UDS_EVT_DoScheduledReset
    S->>C: ResetResponseComplete?
    alt 硬件确认成功
        S->>S: NVIC_SystemReset
    else 未成功且未超时
        S-->>K: 保持计划，下一轮再检查
    else 超过1000ms
        S->>K: 取消计划，不误判成功
    end
```

### 5.15 大端转换辅助函数

### `UdsServer_ReadU32Be()`

四个字节分别转换为`uint32_t`后左移24、16、8、0位，再按位或。每次移位前先转换到32位，避免8位整数移位宽度不足。

### `UdsServer_WriteU32Be()`

从高位到低位依次右移并截取为`uint8_t`。不使用`uint32_t *`强制写入，因此没有地址对齐和CPU端序依赖。

它们共同服务于Seed、Key、CRC和所有自定义DID，是全文件统一的“UDS网络序边界”。

### 5.16 `UdsServer_MapUpdateResult()`：错误语义唯一出口

| UpdateManager结果 | UDS返回 | 含义 |
|---|---|---|
| `OK` | PositiveResponse | 操作成功 |
| `PENDING` | `0x78` | 长操作尚未完成 |
| `INVALID_ARG` | `0x13` | 长度或格式错误 |
| `INVALID_STATE` | `0x24` | 服务调用顺序错误 |
| `RANGE_ERROR` | `0x31` | 地址或范围不允许 |
| `LENGTH_ERROR` | `0x71` | 传输数据长度不符合声明 |
| `CRC_ERROR` | `0x72` | 镜像CRC错误 |
| `VECTOR_ERROR` | `0x72` | APP向量不合法 |
| `FLASH_ERROR` | `0x72` | Flash擦写或读回失败 |
| 未知值 | `0x72` | 保守地按编程失败处理 |

集中映射保证0x31、0x34、0x36和0x37对同一内部错误给出一致诊断语义。

---

## 6. 关键成员之间的完整关系

### 6.1 会话、安全和刷写三道门

```text
sessionType = Programming
        ↓
0x27 Seed/Key成功
        ↓
securityLevel = 0x01
        ↓
ProgrammingIsAllowed = true
        ↓
0x31 / 0x34 / 0x36 / 0x37允许进入UpdateManager
```

离开编程会话或S3超时会重新上锁并中止未提交下载。只有安全等级正确但会话错误，或者会话正确但未解锁，都不能进入Flash业务。

### 6.2 两套状态机的配合

```text
第三方UDSServer_t
├─ sessionType / securityLevel：协议授权状态
├─ xferIsActive / BSC / byteCounter：UDS传输状态
└─ RCRRP / requestInProgress：响应调度状态

项目s_uds
├─ active_seed / failed_key_count：项目安全策略
├─ erase_request_active：异步Routine请求状态
└─ reset_deadline_ms：物理发送确认状态

UpdateManager
├─ ERASING / DOWNLOADING / VERIFIED：存储业务状态
├─ received_size / program buffer：实际写入状态
└─ last_result / failure snapshot：诊断追踪状态
```

三者不能合并成一个结构体：第三方状态需要保持通用，项目策略需要可替换，Flash状态需要脱离UDS进行主机测试和边界验证。

### 6.3 重要不变量

1. `active_seed==0`时不能接受Key；
2. 每个Seed最多进行一次Key验证；
3. `security_delay_active==true`时Seed和Key都必须被拒绝；
4. 编程操作必须同时满足Programming Session与安全等级0x01；
5. `erase_request_active`不能代替`UpdateManager`真实状态；
6. 0x34不写Flash，0x36不自行决定最终镜像有效；
7. 只有`UpdateManager_Finish()`成功才能建立可启动镜像；
8. 会话超时必须同时清理第三方传输和项目下载上下文；
9. 0x11不能只根据“放入Tx FIFO”复位，必须确认对应硬件发送成功；
10. 所有多字节线路数据都通过显式大端编码转换。

---

## 7. 当前实现限制与验证边界

- SecurityAccess是开发级固定算法，不是量产密码学方案；
- 安全失败次数和延时保存在RAM，断电后不保留；
- 当前只实现HardReset；
- 当前只支持未压缩、未加密下载；
- FF00和FF01是项目自定义RoutineIdentifier；
- `UDS_EVT_Err`当前不形成持久故障记录；
- 0x22自定义DID的二进制布局依赖格式版本，Tester必须按版本解析；
- 单槽可恢复保证的是“不启动不完整新镜像”，不等于保留并回滚到旧APP；
- 主机测试可以验证事件、NRC、状态转换和CRC，不能替代真实CAN、真实Flash、掉电点和复位时序验证。

---

## 8. 推荐阅读顺序和自测

推荐顺序：

1. 先读`UdsRuntime_Init/Task`，理解对象如何连接；
2. 再读`uds_server_context_t`和`UDSServer_t`相关成员；
3. 读`UdsServer_HandleEvent`掌握总路由；
4. 按0x10→0x27→0x31→0x34→0x36→0x37阅读刷写主线；
5. 最后读0x22和0x11，理解状态可观测性与安全复位；
6. 对照`UpdateManager`确认每个业务调用导致的真实状态变化。

自测问题：

1. 为什么`s_uds.server`和`UdsRuntime`的`s_server`不是重复实例？
2. 为什么`active_seed`必须在一次错误Key后立即清零？
3. 为什么切换会话不能清除尚未到期的安全等待？
4. `erase_request_active`和`UPDATE_STATE_ERASING`分别表示什么？
5. 0x36的BSC由哪一层检查，Flash写入边界又由哪一层检查？
6. 为什么0x37需要`crc_is_provided`，不能只检查`expected_crc!=0`？
7. 为什么DID响应不能直接复制`update_status_t`结构体内存？
8. 为什么0x11需要第三方计划延时、项目1000 ms截止时间和CanIf Tx完成确认三种状态？
9. S3超时时为什么既要清`xferIsActive`，又要调用`UpdateManager_Abort()`？
10. 如果新增一个写Flash的UDS服务，至少应复用哪些权限和错误映射函数？
