# ISO14229 核心层（DCM）以及 UDSRuntime（OS）函数实现

> 文件名按学习计划保留 ISO4229 的写法；第三方库和代码中的正确名称是 iso14229。本文中“核心层”均指 iso14229 Server 部分。

iso14229 核心层可类比 AUTOSAR 的 Dcm（Diagnostic Communication Manager，诊断通信管理器）：它接收完整 UDS PDU，检查 UDS 通用规则，按 SID 分派服务，组织正/负响应，并管理 P2、P2*、S3、0x78 和下载传输状态。

它不是完整 AUTOSAR Dcm：当前工程没有 ARXML 配置生成、RTE、PduR、Dem、ComM 等模块。UDSRuntime 则是在无 RTOS 主循环中，将 CanIf、ISO-TP、iso14229 和项目业务直接装配、按顺序推进的运行调度层。

源码入口：

- [iso14229.h (line 263)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.h:263)：传输接口、Server 结构和事件参数。
- [iso14229.c (line 1723)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.c:1723)：服务分派与 Server 轮询核心。
- [iso14229_vendor_build.c (line 1)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_vendor_build.c:1)：将固定上游源码纳入 CubeIDE 构建。
- [uds_runtime.c (line 1)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:1)：项目运行时装配和任务调度。
- [uds_server.c (line 855)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_server.c:855)：项目业务事件回调。

---

# 1. 这一层在项目中的位置

~~~mermaid
flowchart TB
    CanIf["CanIf：8 字节 CAN 帧"] --> Tp["ISO-TP 适配层：完整 UDS PDU"]
    Tp --> Hdl["UDSTp_t：send / recv / poll"]
    Hdl --> Dcm["iso14229 Server：Dcm 类协议核心"]
    Dcm --> Event["UdsServer_HandleEvent：项目业务回调"]
    Event --> Biz["UpdateManager / FlashIf / BootManager"]
    Biz --> Dcm
    Dcm --> Hdl
    Hdl --> Tp
~~~

| 层级 | 当前文件 | 数据单位 | 主要职责 |
| --- | --- | --- | --- |
| CanIf | can_if.c | 固定 8 字节 CAN 帧 | 搬运 CAN 帧，不识别 UDS |
| ISO-TP | iso14229_stm32_fdcan.c | CAN 帧与完整 UDS PDU | 处理 SF、FF、CF、FC、SN、流控与超时 |
| 传输抽象 | UDSTp_t | send、recv、poll 函数表 | 让 UDS 核心不依赖 STM32、FDCAN、CanIf |
| 核心层 | iso14229.c | 一条 UDS 请求与响应 | SID 分派、NRC、P2/P2*/S3、0x78、下载顺序 |
| 项目业务 | uds_server.c | 事件及专用参数 | DID、安全、擦写、写入、CRC、复位 |
| 运行调度 | uds_runtime.c | 生命周期和周期任务 | 按依赖顺序装配并推进所有状态机 |

最重要的层间边界：

~~~text
ISO-TP 的单位：完整 UDS PDU，例如 22 F1 90
iso14229 的单位：一项 UDS 服务，例如 ReadDataByIdentifier
UdsServer 的单位：一个 Bootloader 业务动作，例如擦除 APP 区
~~~

---

# 2. 构建关系与当前配置

上游 iso14229 源码固定保存于 ThirdParty/iso14229。工程不复制该源码；iso14229_vendor_build.c 通过 include 将 iso14229.c 纳入 CubeIDE 编译单元。

Debug 和 Release 的生成编译规则均定义：

~~~text
UDS_CUSTOM_MILLIS = 1
UDS_TP_MTU = 256
~~~

| 配置 | 当前值 | 实际影响 |
| --- | --- | --- |
| UDS_CUSTOM_MILLIS | 1 | 核心层调用项目的 UDSMillis，而非桌面系统时钟 |
| UDS_TP_MTU | 256 | 完整 UDS PDU 最大为 256 字节 |
| UDS_SERVER_RECV_BUF_SIZE | 默认等于 UDS_TP_MTU | UDSReq_t.recv_buf 为 256 字节 |
| UDS_SERVER_SEND_BUF_SIZE | 默认等于 UDS_TP_MTU | UDSReq_t.send_buf 为 256 字节 |
| 上游 0x27 单次失败延时 | 项目编译覆盖为 0 | 项目 UdsServer 统一管理开发级失败等待，避免双重限流 |

UDS_TP_MTU=256 与 ISO-TP 适配层的 ISO_TP_MAX_PAYLOAD=256 必须保持一致。只扩大一侧会出现接收层可重组、而核心层缓冲不足的边界错误。

---

# 3. 核心结构体和变量

## 3.1 UDSTp_t：核心层看到的<span style="color:#FF0000;">传输接口</span>

定义见 [iso14229.h (line 266)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.h:266)。

~~~c
typedef struct UDSTp {
    ssize_t (*send)(struct UDSTp *hdl, uint8_t *buf, size_t len, UDSSDU_t *info);
    ssize_t (*recv)(struct UDSTp *hdl, uint8_t *buf, size_t bufsize, UDSSDU_t *info);
    UDSTpStatus_t (*poll)(struct UDSTp *hdl);
} UDSTp_t;
~~~

| 成员 | 当前实现者 | 核心层何时调用 | 作用 |
| --- | --- | --- | --- |
| send | IsoTp_Send | UDSServerPoll 发送响应时 | 接收完整响应，分帧后经 CanIf 发送 |
| recv | IsoTp_Recv | Server 空闲接收时 | 仅在 ISO-TP 已重组完整 PDU 后复制给核心 |
| poll | IsoTp_Poll | 每一轮 UDSServerPoll | 推进 ISO-TP 接收、发送和超时状态机 |

项目 transport 对象 iso14229_stm32_fdcan_t 的第一个成员就是 UDSTp_t base。因此核心层只看见三个函数指针；ISO-TP 实现却仍可在回调中恢复完整对象，访问自己的 rx_buffer、tx_buffer、SN、deadline 等私有状态。

这是一种传输接口抽象，不是 PduR：当前只有一个固定 FDCAN ISO-TP 连接，没有多 PDU、多目的地的配置式路由。

## 3.2 UDSSDU_t：完整 PDU 的附带<span style="color:#FF0000;">寻址信息</span>

UDSSDU_t 保存诊断、物理/功能寻址以及源/目标地址等元数据。当前 ISO-TP 发送时 info 可为 NULL，按物理寻址处理；工程固定使用 0x7E0 到 0x7E8。

它不是 CAN 报文头，也不是 ISO-TP PCI。它是在 ECU 软件内部伴随完整 PDU 传递的寻址说明，供核心层决定功能寻址时是否抑制某些响应。

## 3.3 UDSReq_t：当前请求与响应<span style="color:#FF0000;">工作区</span>

定义见 [iso14229.h (line 811)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.h:811)。

| 成员 | 何时被修改 | 作用 |
| --- | --- | --- |
| recv_buf[256] | UDSTpRecv 成功时 | 保存完整 UDS 请求；第 0 字节为 SID |
| send_buf[256] | 服务处理函数和项目回调 | 保存完整 UDS 正/负响应，尚未经过 ISO-TP 分帧 |
| recv_len | 收到完整 PDU 后 | 当前请求长度；服务函数首先据此做格式检查 |
| send_len | 构造响应时 | 当前响应有效长度；为 0 表示本轮不发送 |
| send_buf_size | 核心层使用 | 发送缓冲容量边界，供安全复制函数检查 |
| info | UDSTpRecv 填写 | 当前请求的寻址元数据 |

ISO-TP 的 rx_buffer 与 UDSReq_t.recv_buf 是两份不同存储。ISO-TP 先在自己的缓冲中重组，再复制给核心层。这样 ISO-TP 后续接收不会覆盖仍在处理的 UDS 请求。

## 3.4 UDSServer_t：<span style="color:#FF0000;">Dcm 类状态机对象</span>

定义见 [iso14229.h (line 820)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.h:820)。当前项目只有一个静态实例 s_server。

| 字段组 | 关键字段 | 作用 |
| --- | --- | --- |
| 外部连接 | <span style="color:#FF0000;">tp</span>、<span style="color:#FF0000;">fn</span>、fn_data | tp 指向 ISO-TP 接口；fn 指向 UdsServer_HandleEvent |
| 时间参数 | p2_ms、p2_star_ms、s3_ms | 默认响应、0x78 和会话超时的时间配置 |
| 时间状态 | p2_timer、s3_session_timeout_timer | 当前响应与 S3 的截止时刻 |
| 复位状态 | ecuResetScheduled、ecuResetTimer | 响应后延时产生 DoScheduledReset 事件 |
| 下载状态 | xferIsActive、xferBlockSequenceCounter、xferTotalBytes、xferByteCounter、xferBlockLength | 约束 0x34、0x36、0x37 的顺序、块号和累计字节 |
| 诊断状态 | sessionType、securityLevel | 当前会话和安全等级 |
| 0x78 状态 | RCRRP、requestInProgress、notReadyToReceive | 控制延迟响应和新请求接收许可 |
| 本轮上下文 | r | 内嵌 UDSReq_t，保存正在处理的请求和待发送响应 |

三个容易混淆的状态：

| 字段 | 为 true 时表示什么 | 谁改变它 |
| --- | --- | --- |
| requestInProgress | 当前请求已被解析，但最终响应尚未完成发送 | UDSServerPoll |
| RCRRP | 当前服务仍处于 NRC 0x78 的延迟响应流程 | UDSServerPoll 根据服务返回值设置 |
| notReadyToReceive | 当前不能接受下一条请求 | 0x78 连续响应或计划复位流程设置/清除 |

## 3.5 UDSRuntime 的静态变量

定义见 [uds_runtime.c (line 12)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:12)。

| 变量 | 类型 | 作用 |
| --- | --- | --- |
| s_transport | iso14229_stm32_fdcan_t | STM32 FDCAN ISO-TP 单实例；包含 base、收发缓冲、SN 和超时状态 |
| s_server | UDSServer_t | Dcm 类核心单实例；保存会话、下载、定时器、回调和请求/响应上下文 |
| s_ready | bool | 诊断链就绪门；防止主循环访问半初始化对象 |

变量均为 static。外部模块不能随意改写会话、下载或传输状态，只能经 UdsRuntime 的公开函数或明确业务事件进入，避免绕过状态机。

---

# 4. 初始化：装配完整诊断链

~~~mermaid
sequenceDiagram
    participant Main as main
    participant RT as UdsRuntime_Init
    participant TP as ISO-TP 适配层
    participant CI as CanIf
    participant Core as iso14229 Server
    participant Biz as UdsServer

    Main->>RT: UdsRuntime_Init()
    RT->>RT: s_ready=false；清零 s_server
    RT->>TP: IsoTpStm32Fdcan_Init(s_transport)
    RT->>CI: CanIf_Init()
    CI-->>RT: Filter、Start、IRQ 通知完成
    RT->>Core: UDSServerInit(s_server)
    RT->>RT: s_server.tp = GetHandle(s_transport)
    RT->>RT: s_server.fn = UdsServer_HandleEvent
    RT->>Biz: UdsServer_Init(s_server)
    RT->>RT: s_ready=true
~~~

## 4.1 UdsRuntime_Init

定义见 [uds_runtime.c (line 36)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:36)。

| 项目 | 内容 |
| --- | --- |
| 调用前提 | CubeMX 已建立 FDCAN HAL 句柄；协议主循环尚未运行 |
| 成功后 | CanIf、ISO-TP、iso14229 和业务上下文均就绪；s_ready=true |
| 任一步失败 | 立即返回 false，s_ready 保持 false；UdsRuntime_Task 将安全返回 |
| 调用者 | main，随后主循环周期调用 UdsRuntime_Task |

内部执行顺序：

1. 清除 s_ready，清零 s_server，建立确定的失败默认状态。
2. 初始化 s_transport，建立 ISO-TP 对象与 UDSTp_t 函数表；此时 CAN 中断尚未启动。
3. 调用 CanIf_Init，配置过滤器、启动 FDCAN、开启通知。失败时停止装配，避免硬件和协议层状态不一致。
4. 调用 UDSServerInit，建立核心层默认会话、默认时间参数、定时器和下载初始状态。
5. 绑定 s_server.tp 到 s_transport 的接口首地址。核心层此后经 UDSTpSend、UDSTpRecv、UDSTpPoll 进入 ISO-TP。
6. 绑定 s_server.fn 到 UdsServer_HandleEvent。服务需要 ECU 专用决策时，统一进入项目业务层。
7. 调用 UdsServer_Init 初始化项目安全、升级和复位上下文；全部成功后才置 s_ready=true。

## 4.2 UDSServerInit

定义见 [iso14229.c (line 1837)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.c:1837)。

该函数只初始化 Dcm 类核心，不负责绑定硬件或项目业务：

1. 检查 srv 非空；为空返回 UDS_ERR_INVALID_ARG。
2. 清零整个 UDSServer_t。
3. 设置默认 P2=50 ms、P2*=5000 ms、S3=5100 ms。
4. 设置默认会话为 UDS_LEV_DS_DS。
5. 使用 UDSMillis 初始化 P2、S3、SecurityAccess 启动延时等截止时间。

所以 tp 和 fn 必须在 UDSServerInit 之后绑定；否则清零结构体会擦掉先前绑定的指针。

---

# 5. UDSRuntime：无 RTOS 的协作式调度

当前 UDSRuntime 不是 AUTOSAR OS，也不是 FreeRTOS Task。它是被 main 反复调用的协作式任务入口：每一轮分别给 Flash 后台动作、UDS 核心和 ISO-TP 状态机一次推进机会。

~~~text
while (1)
{
    UdsRuntime_Task();
    BootManager_Task();
}
~~~

工程刻意把 UdsRuntime_Task 放在 BootManager_Task 之前：<span style="color:#FF0000;">入口窗口内刚收到目标诊断帧时，ISO-TP 可先置活动标志，运行层可请求 BootManager 留守，避免同一轮误跳转 APP。</span>

## 5.1 UdsRuntime_Task

定义见 [uds_runtime.c (line 76)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:76)。

进入条件：主循环可以每轮调用，但只有 s_ready 为 true 时才继续。

内部执行顺序：

1. 检查 s_ready；未就绪时立即返回，不访问半初始化的 s_server 或 s_transport。
2. 调用 UdsServer_Task，推进异步擦除、安全等待等项目业务后台任务。
3. 调用 UDSServerPoll，推进 ISO-TP、UDS 时间、收请求、处理服务和发响应。
4. 读取并清除 transport 的活动锁存。
5. 检测到目标诊断帧时调用 BootManager_RequestStay，取消自动跳转 APP。

先 UdsServer_Task、后 UDSServerPoll 的顺序很重要：擦除例程返回 0x78 后，下一轮核心层重评估服务时，业务层已经先推进了一个擦除步骤，可报告新的真实进度。

## 5.2 UdsRuntime_IsReady

定义见 [uds_runtime.c (line 102)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:102)。

函数只返回 s_ready，不重新初始化、不操作 CAN、不改变计时器。它表达“完整诊断链已经装配成功”，不表达 Tester 是否在线或总线一定无故障。

## 5.3 UDSMillis

定义见 [uds_runtime.c (line 119)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:119)。

~~~text
UDSServerPoll 和 ISO-TP
        ↓
UDSMillis()
        ↓
HAL_GetTick()
~~~

该函数为 P2、P2*、S3、计划复位、N_Bs、N_Cr 提供同一毫秒时基。返回 uint32_t，允许自然回绕；核心层使用回绕安全的 UDSTimeAfter 比较时间差，而不是简单比较两个绝对时间值。

---

# 6. UDSServerPoll：核心状态机总入口

UDSServerPoll 定义见 [iso14229.c (line 1854)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.c:1854)。它从不直接调用 CanIf；它只操作 UDSTp_t，所以不依赖 STM32、FDCAN 或 CAN ID。

```mermaid
flowchart TD
    A["周期调用 UDSServerPoll"] --> B["UDSTpPoll 驱动 ISO-TP"]
    B --> C{"上一请求仍在处理中？"}
    C -- 否 --> D["UDSTpRecv 接收完整新请求"]
    D --> E["evaluateServiceResponse 分发并处理服务"]
    E --> F["生成响应至 send_buf/send_len"]
    F --> G["记录 requestInProgress"]
    C -- 是 --> H{"RCRRP / 0x78 状态？"}
    H -- 是 --> I["再次评估服务是否完成"]
    I --> J["更新 0x78 或最终响应"]
    H -- 否 --> K["保留先前已生成的最终响应"]
    J --> L{"P2/P2* 到期？"}
    K --> L
    L -- 是 --> M["UDSTpSend 发送 send_buf"]
```

每轮精确执行顺序：

1. 检查 S3：非默认会话且超时时，发出 UDS_EVT_SessionTimeout。项目业务层恢复默认会话、清安全等级并中止升级。
2. 检查计划复位：ecuResetScheduled 非零且 ecuResetTimer 到期时，发出 UDS_EVT_DoScheduledReset。项目层仍需确认 02 51 01 已物理发送成功才复位。
3. 调用 UDSTpPoll：最终进入 IsoTp_Poll，推进 CAN 接收、多帧发送、FC、STmin 和超时。
4. 若 requestInProgress 为 true，说明上一请求已有待发送响应；若处于 0x78，先重新评估服务结果；在 P2/P2* 到期后通过 UDSTpSend 提交响应。
5. 若没有待处理响应，但 notReadyToReceive 为 true，立即返回，不接收下一请求。
6. 调用 UDSTpRecv：最终进入 IsoTp_Recv。返回 0 表示暂无完整 PDU，负数表示传输错误，正数才表示完整 UDS 请求长度。
7. 当 recv_len 大于 0，调用 evaluateServiceResponse，随后置 requestInProgress=true；若返回 NRC 0x78，还置 RCRRP=true。

## 6.1 UDSTpPoll、UDSTpRecv、UDSTpSend

三个薄封装定义见 [iso14229.c (line 1941)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.c:1941)。它们先断言函数指针有效，再调用真实 transport：

~~~text
UDSTpPoll  → IsoTp_Poll  → CanIf_Receive / ISO-TP 状态推进
UDSTpRecv  → IsoTp_Recv  → 复制完整 UDS 请求到 UDSReq_t
UDSTpSend  → IsoTp_Send  → 分帧后调用 CanIf_Transmit
~~~

这就是核心层可移植的原因：将来改为 DoIP，只需实现符合 UDSTp_t 的 transport；iso14229 的会话、SID 分派和 UdsServer 回调不需要理解 FDCAN。

---

# 7. SID 分派与项目业务事件

## 7.1 evaluateServiceResponse：核心服务总分派

定义见 [iso14229.c (line 1723)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.c:1723)，<span style="color:#FF3333;">由 UDSServerPoll 在收到完整 PDU 或重新评估 0x78 服务时调用</span>。

进入条件：

1. recv_buf 已写入完整 PDU 且 recv_len 大于 0。
2. fn 已绑定。当前为 UdsServer_HandleEvent；若为空，核心返回 ServiceNotSupported。
3. recv_buf[0] 是 SID，核心通过 getServiceForSID 找到上游已实现的服务处理器。

内部顺序：

1. 读取 SID，定位 0x10、0x11、0x22、0x27、0x31、0x34、0x36、0x37 等标准处理函数。
2. 对带子功能服务先检查最小长度，再读取抑制肯定响应位。
3. 调用对应服务处理器；服务处理器处理通用格式、BSC、传输顺序等规则，并在需要 ECU 决策时发业务事件。
4. 业务或标准检查返回 NRC 时，NegativeResponse 在 send_buf 构造 7F、原 SID、NRC。
5. 功能寻址允许抑制的 NRC，或 Tester 请求抑制肯定响应时，NoResponse 将 send_len 置零。
6. 返回最终结果，供 UDSServerPoll 的 P2/P2* 状态机处理。

## 7.2 EmitEvent：进入项目业务层的唯一门

定义见 [iso14229.c (line 881)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.c:881)。

~~~text
核心标准服务处理器
    ↓ EmitEvent(server, event, args)
server->fn(server, event, args)
    ↓
UdsServer_HandleEvent
    ↓
项目的 OnSession / OnRDBI / OnDownload / OnTransferData 等函数
~~~

这不是 RTE，而是一个固定 C 函数指针：核心层负责 UDS 框架，项目代码负责本 ECU 的规则和硬件动作。

| 服务 SID | iso14229 负责 | 发给项目的事件 | 项目层负责 |
| --- | --- | --- | --- |
| 0x10 | 基础格式、响应 SID、会话定时 | UDS_EVT_DiagSessCtrl | 允许哪些会话、会话切换后的锁定 |
| 0x11 | 基础格式、计划复位、响应格式 | UDS_EVT_EcuReset、DoScheduledReset | 是否允许、硬件发送确认后复位 |
| 0x22 | DID 请求格式、DID 回显 | UDS_EVT_ReadDataByIdent | 提供版本、APP 信息、升级状态 |
| 0x27 | seed/key 请求分类与基础计时 | SecAccessRequestSeed、SecAccessValidateKey | 生成 seed、校验 key、失败策略 |
| 0x31 | 子功能和例程 ID 解析 | UDS_EVT_RoutineCtrl | 擦除、CRC 例程和异步状态 |
| 0x34 | 地址/长度解析、建立传输上下文 | UDS_EVT_RequestDownload | APP 范围检查、准备升级 |
| 0x36 | BSC、累计长度、块长度约束 | UDS_EVT_TransferData | Flash 写入、0x78 或 NRC |
| 0x37 | 传输结束顺序 | UDS_EVT_RequestTransferExit | CRC 校验、提交元数据 |

## 7.3 safe_copy：保护响应缓冲

项目回调不应绕过核心层直接无边界写 send_buf。例如 0x22 的参数 UDSRDBIArgs_t 提供 copy 函数：

~~~text
UdsServer_OnReadDataByIdentifier
    ↓ args->copy(server, source, length)
safe_copy
    ↓ 检查 send_len + length 是否超过 send_buf 容量
追加数据并推进 send_len
~~~

这样项目业务不需要自行维护响应游标，并避免 DID 或例程数据写出 256 字节响应缓冲。

---

# 8. 两条运行示例

## 8.1 单帧 0x22 读取 DID：从CAN帧到多帧响应的完整实例

> 下面使用工程实际已经实现的 `0x22 F1 80` 说明流程。`F180` 是 Boot 软件标识 DID，返回固定字符串 `H743-UDS-BL-0.3`。原截图中的 `F190` 在当前 `UdsServer_OnReadDataByIdentifier` 中没有实现；若直接请求它，业务层会返回 `NRC 0x31 RequestOutOfRange`，不能作为“肯定响应”示例。

请求为 `03 22 F1 80`，其中 `03` 是 ISO-TP Single Frame 的长度，UDS PDU 是 `22 F1 80`。响应 PDU 是：

~~~text
62 F1 80 48 37 34 33 2D 55 44 53 2D 42 4C 2D 30 2E 33
│  │  │  └────────────── "H743-UDS-BL-0.3"，15字节 ──────────────┘
│  │  └── DID低字节：0x80
│  └───── DID高字节：0xF1
└──────── 正响应SID：0x22 + 0x40 = 0x62
~~~

完整响应长度为 `1 + 2 + 15 = 18` 字节，大于 Classical CAN 单帧可承载的7字节。因此请求方向走 SF；响应方向会经过 FF、Tester 的 FC 和两个 CF。此例把“UDS服务处理完成”与“所有CAN响应帧均已物理发送”明确分开。

~~~mermaid
sequenceDiagram
    autonumber
    participant T as Tester
    participant C as CanIf
    participant TP as ISO-TP
    participant RT as UdsRuntime
    participant D as iso14229 Server
    participant B as UdsServer

    T->>C: CAN 0x7E0：03 22 F1 80
    Note right of C: FDCAN RX ISR写入s_rx_queue<br/>frame.id=0x7E0，frame.length=8

    RT->>B: UdsServer_Task()
    Note right of B: 先推进异步业务；本DID读取不改变升级状态
    RT->>D: UDSServerPoll(&s_server)
    D->>TP: UDSTpPoll(s_server.tp)
    TP->>C: CanIf_Receive(&frame)
    C-->>TP: 03 22 F1 80
    TP->>TP: IsoTp_ProcessIncoming()<br/>IsoTp_HandleSingleFrame()
    Note right of TP: rx_buffer={22,F1,80}<br/>rx_size=3，rx_offset=3<br/>rx_in_progress=false，rx_complete=true

    D->>TP: UDSTpRecv(recv_buf, 256, info)
    TP->>TP: IsoTp_Recv()
    TP-->>D: len=3，PDU=22 F1 80
    Note right of D: r.recv_buf={22,F1,80}<br/>r.recv_len=3；TP的rx_complete清零

    D->>D: evaluateServiceResponse(s_server, r)
    D->>D: getServiceForSID(0x22)
    D->>D: Handle_0x22_ReadDataByIdentifier()
    Note right of D: send_buf[0]=0x62，send_len=1<br/>回显DID F180后send_len=3
    D->>B: EmitEvent(UDS_EVT_ReadDataByIdent, args)
    B->>B: UdsServer_HandleEvent()<br/>UdsServer_OnReadDataByIdentifier()
    B->>D: args.copy(server, boot_id, 15)
    D->>D: safe_copy()
    Note right of D: 先检查256字节边界<br/>复制15字节后send_len: 3 → 18
    D-->>D: UDS_PositiveResponse
    Note right of D: requestInProgress=false → true<br/>RCRRP保持false，notReadyToReceive保持false

    D->>D: P2到期，检查r.send_len=18
    D->>TP: UDSTpSend(send_buf, 18, NULL)
    TP->>TP: IsoTp_Send()
    TP->>C: CanIf_Transmit：FF 10 12 62 F1 80 48 37 34
    Note right of TP: tx_buffer复制18字节<br/>tx_size=18，tx_offset=6，tx_next_sn=1<br/>tx_in_progress=true，tx_wait_fc=true
    C-->>T: CAN 0x7E8：10 12 62 F1 80 48 37 34

    T->>C: CAN 0x7E0：30 00 00
    C-->>TP: FC CTS，BS=0，STmin=0
    TP->>TP: IsoTp_HandleFlowControl()<br/>tx_wait_fc=false
    D->>TP: 下一轮UDSTpPoll()
    TP->>C: CanIf_Transmit：CF 21 33 2D 55 44 53 2D 42
    C-->>T: CAN 0x7E8：21 33 2D 55 44 53 2D 42
    D->>TP: 下一轮UDSTpPoll()
    TP->>C: CanIf_Transmit：CF 22 4C 2D 30 2E 33 00 00
    C-->>T: CAN 0x7E8：22 4C 2D 30 2E 33 00 00
    Note right of TP: tx_offset=18=tx_size<br/>tx_in_progress=false，响应分帧结束
~~~

### 8.1.1 变量如何按时间顺序变化

| 时刻 | 所有者 | 关键变量变化 | 为什么这样变化 |
| --- | --- | --- | --- |
| 1. CAN中断接收 | CanIf | `s_rx_queue.head`前进；队列槽位保存`id=0x7E0`、`length=8`、`data={03,22,F1,80,...}` | 中断只搬运原始CAN帧，不解析ISO-TP或DID，缩短ISR执行时间。 |
| 2. `IsoTp_ProcessIncoming` | ISO-TP | `activity=true`；`CanIf_Receive`使`tail`前进 | `activity`随后被`IsoTpStm32Fdcan_TakeActivity`取走，用于阻止BootManager在入口窗口跳转APP。 |
| 3. `IsoTp_HandleSingleFrame` | ISO-TP | `rx_buffer={22,F1,80}`；`rx_size=3`；`rx_offset=3`；`rx_in_progress=false`；`rx_complete=true` | SF的PCI低4位声明有效载荷长度为3，无需建立FF/CF重组上下文。 |
| 4. `IsoTp_Recv` | ISO-TP → 核心层 | `r.recv_buf`复制得到`{22,F1,80}`；`r.recv_len=3`；随后`rx_complete=false`、`rx_size=0`、`rx_offset=0` | ISO-TP缓冲已交付，可开始接收下一条帧；核心层保留自己的`UDSReq_t`副本，不会被后续ISO-TP接收覆盖。 |
| 5. `evaluateServiceResponse` | iso14229 | `sid=0x22`；`service=getServiceForSID(0x22)`；`response`初始为`UDS_PositiveResponse` | `0x22`不带子功能字节，核心直接进入`Handle_0x22_ReadDataByIdentifier`，不读取`Suppress Positive Response`位。 |
| 6. `Handle_0x22_ReadDataByIdentifier` | iso14229 | `send_buf[0]=0x62`，`send_len=1`；写回`F1 80`后`send_len=3`；`args.dataId=0xF180`，`args.copy=safe_copy` | 核心层负责SID和DID回显格式；实际DID数据仍由项目业务层决定。 |
| 7. `EmitEvent`与业务回调 | UdsServer | `UdsServer_HandleEvent`路由到`UdsServer_OnReadDataByIdentifier`；选择`boot_id[]` | 业务层只识别本ECU支持的DID。若DID未实现，返回`UDS_NRC_RequestOutOfRange`，核心会改写为`7F 22 31`。 |
| 8. `safe_copy` | iso14229 | 先检查`15 <= sizeof(send_buf)-send_len`；复制15字节；`send_len: 3 → 18` | `safe_copy`是业务数据进入核心响应缓冲的唯一受限出口，防止DID数据越过256字节上限。 |
| 9. 服务结果入队 | iso14229 | `requestInProgress: false → true`；`RCRRP=false`；`notReadyToReceive=false` | 服务已形成完整正响应，等待P2发送时机；它不是`0x78`长操作，因此不锁住新请求接收。 |
| 10. `UDSTpSend`启动发送 | ISO-TP | `tx_buffer`复制18字节；`tx_size=18`；`tx_offset=6`；`tx_next_sn=1`；`tx_in_progress=true`；`tx_wait_fc=true` | 先发送FF中的6字节UDS数据，余下12字节必须等待Tester发送FC。`UDSServerPoll`此时会清除`requestInProgress`，表示完整PDU已被transport接管，而不是表示CF已经全部上总线。 |
| 11. `IsoTp_HandleFlowControl` | ISO-TP | 收到`30 00 00`后，`tx_wait_fc: true → false`；`tx_block_size=0`；`tx_stmin_ms=0` | FC中的CTS允许继续；BS=0表示本例无需再等待后续FC，STmin=0表示可以在后续轮询中连续发送CF。 |
| 12. `IsoTp_ProcessTransmit` | ISO-TP | CF1后`tx_offset: 6 → 13`、`tx_next_sn: 1 → 2`；CF2后`tx_offset: 13 → 18`、`tx_in_progress: true → false` | 每个CF最多承载7字节；最后一帧的未使用CAN字节补零，`tx_offset==tx_size`才说明ISO-TP发送状态机真正结束。 |

### 8.1.2 这个例子中必须区分的三类“完成”

| 完成点 | 判断依据 | 此时尚未保证的内容 |
| --- | --- | --- |
| ISO-TP接收完成 | `rx_complete=true` | iso14229尚未收到自己的`r.recv_buf`副本，尚未处理SID。 |
| UDS服务完成 | `evaluateServiceResponse`返回`UDS_PositiveResponse`，`send_len=18` | 响应尚未交给ISO-TP，更没有发送到CAN总线。 |
| ISO-TP发送完成 | 最后CF发出后`tx_offset==tx_size`且`tx_in_progress=false` | 当前CanIf实现只证明帧已被HAL接管；若服务需要“总线发送成功”保证，应使用相应的Tx确认机制。 |

### 8.1.3 同一条请求的失败分支

| 失败位置 | 条件 | 核心最终响应或行为 |
| --- | --- | --- |
| ISO-TP单帧解析 | PCI长度为0或大于7 | 不把非法数据交给核心层，记录transport协议错误。 |
| `IsoTp_Recv` | `rx_size > r.recv_buf`容量 | 返回负值并记录溢出，`UDSServerPoll`本轮不调用服务处理器。 |
| `Handle_0x22` | 请求长度不是`1 + 2×N` | `NegativeResponse`写入`7F 22 13`。 |
| 业务DID路由 | DID不是F180/F181/F1A0~F1A4之一 | `UdsServer_OnReadDataByIdentifier`返回0x31，核心写入`7F 22 31`。 |
| `safe_copy` | DID数据使`send_len`超过256 | 返回0x14，核心写入`7F 22 14`。 |
| `IsoTp_Send` | CAN发送FIFO忙或多帧发送尚未结束 | 返回负值；核心触发`UDS_EVT_Err`，不能把该请求当作已成功发送。 |

## 8.2 0x34/0x36 的 0x78 长操作

~~~text
Tester：0x34 RequestDownload
  → 核心检查格式并建立 xferIsActive
  → UDS_EVT_RequestDownload
  → 项目层准备 UpdateManager
  → 发送 0x74

Tester：0x36 TransferData
  → 核心检查 xferIsActive、BSC、累计长度
  → UDS_EVT_TransferData
  → 项目层请求 Flash 写入
  → 若尚未完成，返回 NRC 0x78
  → RCRRP=true，requestInProgress=true
  → 后续每轮先 UdsServer_Task，再 UDSServerPoll 重评估
  → 条件满足后发送最终响应
~~~

| 状态 | 所有者 | 含义 |
| --- | --- | --- |
| xferIsActive | iso14229 Server | 0x34 是否已合法开启下载事务 |
| UpdateManager 忙状态 | 项目业务层 | Flash 擦除、写入或校验是否仍在执行 |
| RCRRP | iso14229 Server | 当前服务是否处于 NRC 0x78 延迟响应流程 |
| requestInProgress | iso14229 Server | 当前请求是否已解析但尚未完成最终响应发送 |

---

# 9. 职责边界

## iso14229 核心应该负责

- 从完整 PDU 读取 SID，检查通用格式，生成 UDS 正/负响应框架。
- 管理会话、安全等级、下载顺序、BSC、P2/P2*/S3 与 0x78 的通用状态。
- 通过 UDSTp_t 收取/发送完整 PDU，不知道底层是 CAN 还是 DoIP。
- 通过 EmitEvent 向项目询问 ECU 专用决策。

## iso14229 核心不应该负责

- 不直接操作 FDCAN FIFO、CAN ID、ISO-TP 连续帧序号或 Flow Control。
- 不直接擦除/写入 STM32 Flash，不计算项目镜像 CRC。
- 不定义量产 SecurityAccess 密钥、APP 地址范围或产品 DID 内容。

## UDSRuntime 应该负责

- 按依赖顺序装配对象。
- 在无 RTOS 主循环中周期推进业务任务和协议状态机。
- 将诊断活动反馈给 BootManager，协调启动入口窗口。
- 为 ISO-TP 与 UDS 核心提供同一毫秒时基。

## UDSRuntime 不应该负责

- 不解析 SID，不生成 NRC，不读取 DID。
- 不直接处理 CanIf 队列，不管理 CF/FC。
- 不绕过事件边界直接改写核心层会话、下载和安全状态。

---

# 10. 推荐阅读顺序与自测

| 顺序 | 文件或函数 | 关键问题 | 完成标准 |
| --- | --- | --- | --- |
| 1 | iso14229.h 的 UDSTp_t、UDSReq_t、UDSServer_t | 核心需要保存哪些接口、缓冲和状态？ | 能说明各结构体字段的所有者 |
| 2 | UdsRuntime_Init | tp 和 fn 为什么必须绑定？ | 能画出初始化依赖顺序 |
| 3 | UDSServerInit | 默认会话和 P2/P2*/S3 如何建立？ | 能区分默认参数与当前截止时间 |
| 4 | UDSServerPoll | 为什么先处理超时、再推进 transport、再收/发 PDU？ | 能解释 requestInProgress 与 notReadyToReceive |
| 5 | evaluateServiceResponse、EmitEvent | SID 如何变成项目回调？ | 能从 0x22 或 0x34 走到对应事件 |
| 6 | UdsServer_HandleEvent | 哪些规则属于项目而不属于上游库？ | 能区分 Dcm 类核心和 Bootloader 业务 |

自测：

1. CanIf_Receive 返回一帧后，为什么 iso14229 不能立刻认为已经收到一条 UDS 请求？
2. UDSTpRecv 返回 0 与返回负数各代表什么？核心是否应立刻调用业务回调？
3. 为什么 s_server.tp 和 s_server.fn 必须在 UDSServerInit 之后赋值，而 s_ready 必须最后才置位？
4. requestInProgress、RCRRP、notReadyToReceive 分别解决什么问题？
5. 0x34 的地址范围校验、0x36 的 Flash 写入、0x37 的镜像 CRC 各应该位于哪一层？
