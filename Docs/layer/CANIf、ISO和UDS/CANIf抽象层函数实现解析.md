# CANIf 层函数实现解析

CanIf 是当前工程自写的、面向单个 FDCAN1 诊断通道的帧级接口层；它不是 AUTOSAR 完整 CanIf 模块。

它的本质任务是：

> 向下屏蔽 STM32 HAL FDCAN 的 FIFO、回调、硬件状态和发送参数；向上提供“取一帧”和“提交一帧”的固定 8 字节 Classical CAN 接口。

因此 CanIf 不解析 UDS 服务号，也不解析 ISO-TP 的 SF、FF、CF、FC。它只负责一帧 CAN 报文从硬件安全进入主循环，或从 ISO-TP 安全提交到硬件。ISO-TP 的分帧、重组、SN、BlockSize、STmin 与超时，均属于 ISO 适配层。

源码入口：

- [can_if.h (line 1)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Inc/can_if.h:1)
- [can_if.c (line 1)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/can_if.c:1)
- [ISO适配层实现解析.md (line 1)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/Docs/layer/CANIf、ISO和UDS/ISO适配层实现解析.md:1)

---

# 1. 它在整个项目中的位置

```mermaid
flowchart LR
    Tester["Tester"] --> Bus["CAN 总线"]
    Bus --> HalRx["FDCAN HAL / Rx FIFO0"]
    HalRx --> RxCb["HAL_FDCAN_RxFifo0Callback"]
    RxCb --> Queue["CanIf 接收环形队列"]
    Queue --> Receive["CanIf_Receive"]
    Receive --> Tp["ISO-TP 适配层"]
    Tp --> Uds["iso14229 UDS 核心"]
    Uds --> App["UdsServer / UpdateManager"]

    App --> Uds
    Uds --> Tp
    Tp --> Tx["CanIf_Transmit"]
    Tx --> HalTx["FDCAN HAL / Tx FIFO"]
    HalTx --> Bus
```

| 层级 | 位置 | 主要职责 | 与 CanIf 的连接 |
| --- | --- | --- | --- |
| CubeMX / HAL 硬件层 | `Core/Src/fdcan.c`、`fdcan.h` | FDCAN 时钟、GPIO、Message RAM、HAL 句柄 | 向 CanIf 提供 `hfdcan1` 和 HAL API；HAL 初始化本身不等于诊断通道已经启动 |
| **CanIf 帧接口层** | `App/Inc/can_if.h`、`App/Src/can_if.c` | ID、DLC、Rx/Tx FIFO、ISR 队列、总线错误 | 本文重点；向 ISO-TP 交付或接收 8 字节 N_PDU |
| ISO-TP 适配层 | `Middleware/Port/Src/iso14229_stm32_fdcan.c` | PCI、SF/FF/CF/FC、SN、超时、完整 PDU | 调用 `CanIf_Receive` 和 `CanIf_Transmit` |
| iso14229 UDS 核心 | 第三方 iso14229 | UDS 服务、会话和定时器 | 仅看 `UDSTp_t`，不知道 CanIf/HAL 的存在 |
| 项目业务层 | `uds_server.c`、`update_manager.c` | 刷写、CRC、安全、复位、DID | 通过 UDS 核心间接使用 CanIf；0x11 额外查询硬件发送成功 |

当前已写死的工程边界：

| 项目项 | 当前值 | 结果 |
| --- | --- | --- |
| 请求 ID | `0x7E0` | 只有该 11 位标准数据帧会进入诊断接收路径 |
| 响应 ID | `0x7E8` | ISO-TP 只能通过 CanIf 向该 ID 发送 |
| 帧格式 | Classical CAN、DLC=8 | ISO-TP 的每一帧 N_PDU 最终都是 8 字节 CAN 帧 |
| 控制器 | FDCAN1 单实例 | 仅接受 `&hfdcan1` |
| 软件 RX 队列 | 8 槽位、最多保存 7 帧 | 一个空槽用来区分“满”和“空” |

---

# 2. CanIf 对外数据与内部状态

## 2.1 `can_if_frame_t`：CanIf 和 ISO-TP 的报文交接对象

```c
typedef struct
{
  uint32_t id;
  uint8_t data[CAN_IF_FRAME_DATA_SIZE];
  uint8_t length;
} can_if_frame_t;
```

| 成员 | 谁写入 | 谁读取 | 作用 |
| --- | --- | --- | --- |
| `id` | RX 回调从 HAL 头部取值；ISO-TP 发送封装设置 | CanIf 与 ISO-TP | 标记本帧的 CAN 标识符 |
| `data[8]` | HAL 写入，或 ISO-TP 生成 | ISO-TP、HAL 发送 | 保存完整 CAN 数据区，包括 ISO-TP PCI 和填充字节 |
| `length` | RX 回调固定为 8；发送方可给 0~8 | `CanIf_Transmit` | 表示调用者有效数据；发送端仍固定按 DLC=8 提交 |

CanIf 看到 `data[0]=0x10` 时，不知道它代表 FF；它只把这 8 字节传给 ISO-TP。反过来，CanIf 也不知道 `data[0]=0x30` 是 FC，只负责发送。这样可以把 CAN 帧机制与 ISO-TP 协议规则隔离。

## 2.2 内部状态及其所有权

```mermaid
flowchart TB
    subgraph CanIf["can_if.c 的静态对象"]
        Q["s_rx_queue<br/>frames + head + tail"]
        S["s_stats"]
        O["s_operational"]
        R["s_reset_armed<br/>s_reset_tx_mask"]
    end
    ISR["RX ISR"] --> Q
    ISR --> S
    Main["ISO-TP 主循环"] --> Q
    Init["CanIf_Init"] --> O
    BusOff["bus-off 回调"] --> O
    Uds11["UDS 0x11"] --> R
    Tx["CanIf_Transmit"] --> S
    Tx --> R
```

| 对象 | 写入者 | 读取者 | 核心作用 |
| --- | --- | --- | --- |
| `s_rx_queue.head` | 仅 RX ISR | `CanIf_Receive` | 下一次写入位置，单生产者所有 |
| `s_rx_queue.tail` | 仅主循环 `CanIf_Receive` | RX ISR 与主循环 | 下一次读取位置，单消费者所有 |
| `s_rx_queue.frames[]` | RX ISR | 主循环 | 让中断收帧与 ISO-TP 解析解耦 |
| `s_stats` | 初始化、ISR、发送函数 | `CanIf_GetStats` | CAN 收发、丢帧、忙和错误的累计快照 |
| `s_operational` | 初始化置位；bus-off 清除 | 发送与复位确认 | 诊断发送许可，不等于 Tester 一定在线 |
| `s_reset_armed` | UDS 主循环置位；发送时清除 | `CanIf_Transmit` | 允许本次 0x11 的肯定响应绑定硬件 Buffer |
| `s_reset_tx_mask` | `CanIf_Transmit` | `CanIf_ResetResponseComplete` | 本次 `02 51 01` 对应 Tx Buffer 的**位掩码** |

环形队列使用 `head==tail` 表示“空”。ISR 写入前计算 `next=(head+1)%8`；若 `next==tail`，表示再写会覆盖未消费帧，因此丢弃**新帧**并增加 `rx_dropped`。这种留一个空槽的方法不必额外维护一个由 ISR 和主循环同时修改的计数器。

---

# 3. 初始化：从 HAL 句柄变成可用诊断通道

```mermaid
sequenceDiagram
    participant M as main
    participant MX as CubeMX FDCAN 初始化
    participant RT as UdsRuntime_Init
    participant TP as IsoTpStm32Fdcan_Init
    participant CI as CanIf_Init
    participant HAL as FDCAN HAL
    participant U as iso14229 Server

    M->>MX: MX_FDCAN1_Init()
    M->>RT: UdsRuntime_Init()
    RT->>TP: 初始化纯软件 transport
    RT->>CI: CanIf_Init()
    CI->>HAL: 配置 0x7E0 Filter 到 Rx FIFO0
    CI->>HAL: Global Filter 拒绝未匹配帧
    CI->>HAL: Start + ActivateNotification
    HAL-->>CI: HAL_OK
    CI-->>RT: s_operational=true
    RT->>U: UDSServerInit 并绑定 transport
```

## 3.1 `CanIf_Init()`

定义见 [can_if.c (line 98)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/can_if.c:98)，由 [uds_runtime.c (line 37)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:37) 调用。

| 项目 | 内容 |
| --- | --- |
| 调用前提 | `MX_FDCAN1_Init()` 已完成，`hfdcan1` 和 Message RAM 可用；ISO-TP 纯软件对象已建立 |
| 成功后 | 只有 `0x7E0` 标准数据帧进入 Rx FIFO0；FDCAN 已启动；通知已开启；`s_operational=true` |
| 失败后 | 返回 `false`，`UdsRuntime_Init()` 停止后续 UDS Server 装配，主循环不会运行半初始化协议链 |
| 上层关系 | CanIf 成功是 ISO-TP 与 UDS Server 开始运行的前置条件，而不是一个可忽略的外设初始化步骤 |

内部顺序如下：

1. 清零软件队列和统计，将 `s_operational` 预先置 `false`，建立安全失败默认值。
2. 设置标准掩码过滤器：`FilterID1=0x7E0`、`FilterID2=0x7FF`，投递到 Rx FIFO0。`0x7FF` 表示 11 个 ID 位全部比较，因此是精确匹配。
3. 设置 Global Filter，拒绝未匹配帧和远程帧，避免无关总线流量进入诊断队列。
4. 调用 `HAL_FDCAN_Start()`。此时控制器开始运行。
5. 激活 Rx FIFO0 新消息、Tx Complete、bus-off、错误被动、错误警告通知。若本步失败，则停止已启动的控制器并返回失败。
6. 只有所有 HAL 步骤成功，才置 `s_operational=true` 并返回 `true`。

---

# 4. 接收主线：ISR 搬运，ISO-TP 在主循环解析

CanIf 与 ISO-TP 的关键设计关系是：**中断只搬运帧；主循环才解析 PCI、重组 PDU 或执行 UDS。**

```mermaid
sequenceDiagram
    participant T as Tester
    participant H as FDCAN Rx FIFO0
    participant I as HAL_FDCAN_RxFifo0Callback
    participant Q as CanIf 环形队列
    participant P as IsoTp_Poll
    participant R as CanIf_Receive
    participant S as ISO-TP 状态机

    T->>H: 0x7E0，DLC=8
    H->>I: FIFO0 新消息通知
    I->>H: 循环取尽硬件 FIFO
    I->>Q: CanIf_PushFromIsr(frame)
    Note over I,Q: 不解析 PCI，不操作 Flash
    P->>R: 持续取帧
    R->>Q: 复制 tail 槽位并推进 tail
    R-->>P: can_if_frame_t
    P->>S: 按 PCI 分派 SF/FF/CF/FC
```

## 4.1 `HAL_FDCAN_RxFifo0Callback()`：RX 中断入口

定义见 [can_if.c (line 271)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/can_if.c:271)。这是 HAL 在中断上下文调用的函数，主循环不会直接调用它。

### 进入条件

1. `CanIf_Init()` 已成功启用 `FDCAN_IT_RX_FIFO0_NEW_MESSAGE`。
2. HAL 传入句柄必须是 `&hfdcan1`。
3. 中断原因必须包含 Rx FIFO0 新消息；其他事件在其他回调处理。

### 函数内部对 CanIf 数据的修改

| 顺序 | 判断或动作 | 修改的 CanIf 对象 | 对 ISO-TP 的影响 |
| --- | --- | --- | --- |
| 1 | 句柄不匹配或不是新消息中断，立即返回 | 无 | 其他控制器/事件绝不进入诊断路径 |
| 2 | FIFO 填充量大于 0 时循环读取 | 无 | 一个中断可取尽硬件 FIFO，降低突发积压风险 |
| 3 | `HAL_FDCAN_GetRxMessage` 失败 | `s_stats.hal_errors++` | 没有完整帧时不会调用 ISO-TP |
| 4 | 复核 ID、标准帧、数据帧、DLC=8 | 非法时 `rx_dropped++` | 这是硬件过滤后的第二道软件边界 |
| 5 | 赋值 `frame.id`、`frame.length=8` | 局部 `frame` | 形成统一的上层帧格式 |
| 6 | 调用 `CanIf_PushFromIsr` | `s_rx_queue`、统计 | 把帧交给下次主循环的 ISO-TP |

通过 CanIf 的“合法帧”只是 CAN 层合法、ID 正确。若首字节是非法 ISO-TP PCI 或 CF SN 错误，仍会入队；ISO-TP 层随后负责协议拒绝。\n+
## 4.2 `CanIf_PushFromIsr()`：唯一生产者入队

定义见 [can_if.c (line 69)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/can_if.c:69)，为 `static` 私有函数，只能被 RX 回调调用。

进入前，HAL 已成功取得一帧，且回调已确认标准 ID、数据帧、ID=`0x7E0`、DLC=8。

1. 根据当前 `head` 计算循环后的 `next`。
2. 若 `next==tail`，软件队列已满，增加 `s_stats.rx_dropped` 并返回 `false`，保留未消费的旧帧。
3. 将完整 `can_if_frame_t` 拷贝到 `frames[head]`。
4. 最后更新 `head=next`，即在数据已写完后才向消费者发布新帧。
5. 增加 `rx_frames`，返回 `true`。

ISR 只写 `head`，主循环只写 `tail`；这正是 CanIf 可以把中断时序与 ISO-TP 状态机解耦的基础。

## 4.3 `CanIf_Receive()`：ISO-TP 的唯一取帧接口

定义见 [can_if.c (line 157)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/can_if.c:157)。调用点是 [iso14229_stm32_fdcan.c (line 327)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:327) 内的 `IsoTp_ProcessIncoming()`。

### 进入条件

1. 可在每轮主循环调用；队列为空是正常状态。
2. 参数 `frame` 必须指向调用者提供的输出结构。
3. `tail != head` 才表示有一帧可消费。

### 执行及跨层关系

1. 若输出指针为空或队列为空，返回 `false`，不修改队列。
2. 将 `frames[tail]` 复制到 ISO-TP 的局部帧对象。
3. 推进 `tail`，释放该槽位给 ISR 后续复用。
4. 返回 `true`，上层继续读取，直到队列为空。

```text
IsoTp_Poll()
  └─ IsoTp_ProcessIncoming()
       └─ while (CanIf_Receive(&frame))
            ├─ 再检查 frame.id 与 length
            ├─ 置 tp->activity
            └─ 根据 data[0] PCI 高 4 位分派 SF / FF / CF / FC
```

CanIf 不会修改 ISO-TP 结构体中的 `rx_offset`、`rx_next_sn`、`rx_complete` 等变量。它只完成“从 ISR 队列取出这一帧”的交付动作；接收状态机变化从 ISO-TP 分派函数开始。

---

# 5. 发送主线：ISO-TP 组帧，CanIf 提交硬件

```mermaid
sequenceDiagram
    participant U as iso14229 UDS 核心
    participant TP as ISO-TP 适配层
    participant CI as CanIf_Transmit
    participant H as HAL FDCAN Tx FIFO/Queue
    participant B as CAN 总线

    U->>TP: UDSTpSend(完整 UDS 响应)
    TP->>TP: 生成 SF / FF / CF / FC
    TP->>CI: CanIf_Transmit(0x7E8, 8字节 N_PDU)
    CI->>CI: 状态、ID、长度、FIFO 空位检查
    CI->>H: HAL_FDCAN_AddMessageToTxFifoQ
    H-->>CI: HAL_OK
    CI-->>TP: true，硬件已接管
    H->>B: 仲裁并进行物理发送
```

ISO-TP 的 `IsoTp_SendCan()` 是 CanIf 的直接调用者，见 [iso14229_stm32_fdcan.c (line 48)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:48)。它已完成 ISO-TP 语义，只向 CanIf 传入固定响应 ID 和 8 字节数据。

| 上层事件 | ISO-TP 已完成的事情 | CanIf 接收到的事情 |
| --- | --- | --- |
| 短 UDS 响应 | 生成 SF，例如 `03 62 F1 80` | 一帧 `0x7E8` 数据帧 |
| 长响应开始 | 生成 FF，例如 `10 1E ...` | 一帧 `0x7E8` 数据帧 |
| 多帧响应推进 | 按 STmin 生成 CF | 一帧 `0x7E8` 数据帧 |
| 接收多帧请求 | 生成 FC-CTS，例如 `30 08 01` | 一帧 `0x7E8` 数据帧 |
| ECU Reset 肯定响应 | 生成 `02 51 01` | 一帧 `0x7E8`，需额外记录 Tx Buffer 掩码 |

## 5.1 `CanIf_Transmit()`

定义见 [can_if.c (line 180)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/can_if.c:180)。

### 进入条件

1. ISO-TP 已经创建了 PCI，CanIf 不负责创建 SF/FF/CF/FC。
2. 调用参数必须非空，ID 必须为 `0x7E8`，长度不大于 8。
3. `s_operational=true`，即启动成功且未被 bus-off 撤销许可。
4. HAL Tx FIFO/Queue 至少有一个空位。

### 内部执行顺序

1. 创建清零的 HAL 发送头和 8 字节 `payload`。预清零保证短帧尾部字节是零。
2. 检查运行状态、指针、响应 ID 和长度。失败直接返回 `false`。
3. 查询 `HAL_FDCAN_GetTxFifoFreeLevel()`；无空位时 `tx_busy++` 并返回 `false`。
4. 复制有效数据到 `payload`，填充标准 ID、数据帧、Classical CAN、DLC=8、BRS 关闭等 HAL 头字段。
5. 调用 `HAL_FDCAN_AddMessageToTxFifoQ()`。HAL 拒绝时 `hal_errors++` 并返回 `false`。
6. 成功时 `tx_frames++`。这说明报文已进入硬件 Tx FIFO/Queue。
7. 如果此前 `s_reset_armed=true`，并且发送内容前三字节是 `02 51 01`，记录 `HAL_FDCAN_GetLatestTxFifoQRequestBuffer()` 的**位掩码**到 `s_reset_tx_mask`，然后清除 armed 标志。

### 返回 true 的准确含义

```text
CanIf_Transmit() == true
        ↓
HAL 已接管帧，帧进入 FDCAN Tx FIFO/Queue
        ↓
仍可能等待仲裁、发送或重发
        ↓
不等于 Tester 已收到，更不等于 Tester 应用已处理
```

ISO-TP 使用这个返回值决定“软件是否成功提交下一帧”；如果返回 `false`，ISO-TP 会记录 `ISO_TP_ERROR_CAN_TX` 并停止对应事务。CanIf 不替 ISO-TP 重试、也不调整 STmin。

---

# 6. UDS 0x11：CanIf 与业务层的特殊发送确认关系

普通 UDS 响应只需 CanIf 成功接管即可让 ISO-TP 的软件状态机结束；但 ECU Reset 的肯定响应不能在仍停留硬件 FIFO 时让 MCU 复位。

```mermaid
sequenceDiagram
    participant U as UdsServer_OnEcuReset
    participant C as CanIf
    participant T as ISO-TP / HAL Tx FIFO
    participant P as UdsServer_ProcessReset

    U->>C: CanIf_ArmResetResponse()
    Note over C: mask=0，armed=true
    U-->>T: UDS 核心发送 02 51 01
    T->>C: CanIf_Transmit()
    C->>C: 保存最新 Tx Buffer 位掩码
    loop 每次主循环
        P->>C: CanIf_ResetResponseComplete()
        C->>C: TXBRP 清除且 TXBTO 置位？
    end
    C-->>P: true
    P->>P: NVIC_SystemReset()
```

## 6.1 `CanIf_ArmResetResponse()`

定义见 [can_if.c (line 33)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/can_if.c:33)，由 [uds_server.c (line 356)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_server.c:356) 在确认合法且不抑制肯定响应的 0x11 请求后调用。

1. 清零 `s_reset_tx_mask`，阻断任何历史 Tx Complete 结果误放行新复位。
2. 置 `s_reset_armed=true`，只允许随后那一帧 `02 51 01` 被绑定到本次事务。

它不发送帧、不复位 MCU；它只是把 UDS 业务层“即将发生复位”与底层发送层“哪一个硬件 Buffer 必须确认”建立一次性关联。

## 6.2 `CanIf_ResetResponseComplete()`

定义见 [can_if.c (line 49)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/can_if.c:49)，由 `UdsServer_ProcessReset()` 周期查询。

返回 `true` 必须同时满足：

1. `s_operational=true`：控制器仍可运行。
2. `s_reset_tx_mask!=0`：本次目标响应确实已进入硬件并拿到 Buffer 位掩码。
3. `(TXBRP & mask)==0`：该 Buffer 不再处于待发送请求状态。
4. `(TXBTO & mask)!=0`：硬件记录它成功完成发送。

四项都满足后，UDS 业务层才调用 `NVIC_SystemReset()`。它证明 FDCAN 已成功完成总线发送，但不证明 Tester 上层软件已经处理响应。

---

# 7. 状态、统计与错误回调

| 函数 | 进入条件 | 修改内容 | 与其他层的关系 |
| --- | --- | --- | --- |
| `CanIf_IsOperational()` | 无 | 无，只读 `s_operational` | `CanIf_Transmit` 和 0x11 复位确认使用；不表示 Tester 在线 |
| `CanIf_GetStats()` | 输出地址非空 | 无，只复制 `s_stats` | 可用于调试、DID 扩展，不推进 ISO-TP |
| `HAL_FDCAN_ErrorCallback()` | 回调来自 `hfdcan1` | `hal_errors++` | 当前仅记录 HAL 错误，不在 ISR 自动恢复 |
| `HAL_FDCAN_ErrorStatusCallback()` | 回调来自 `hfdcan1` | 合并 `error_status`；bus-off 时 `s_operational=false` | 下次 ISO-TP 发送会因 CanIf 拒绝而转为传输错误 |
| `HAL_FDCAN_TxBufferCompleteCallback()` | HAL Tx Complete 事件 | 当前不改事务状态 | 当前 0x11 用主循环读取 TXBRP/TXBTO，而不是该回调 |

尤其要注意：工程虽然激活了 Tx Complete 通知，但当前 `HAL_FDCAN_TxBufferCompleteCallback()` 是保留入口。不要把“通知已开启”理解为“所有报文已由该回调确认成功”。当前已实现的硬件确认只服务于 0x11 的专用查询路径。

---

# 8. 完整调用关系与职责边界

```mermaid
flowchart TB
    Init["UdsRuntime_Init"] --> CInit["CanIf_Init"]
    CInit --> Hal["FDCAN HAL"]

    Irq["FDCAN RX IRQ"] --> RxCb["HAL_FDCAN_RxFifo0Callback"]
    RxCb --> Push["CanIf_PushFromIsr"]
    Push --> Q["s_rx_queue"]
    Poll["UDSServerPoll"] --> IsoPoll["IsoTp_Poll"]
    IsoPoll --> In["IsoTp_ProcessIncoming"]
    In --> Read["CanIf_Receive"]
    Read --> Q

    Send["UDSTpSend / IsoTp_Send"] --> SendCan["IsoTp_SendCan"]
    SendCan --> Write["CanIf_Transmit"]
    Write --> Fifo["HAL_FDCAN_AddMessageToTxFifoQ"]

    Reset["UdsServer_OnEcuReset"] --> Arm["CanIf_ArmResetResponse"]
    Write --> Mask["s_reset_tx_mask"]
    ProcessReset["UdsServer_ProcessReset"] --> Check["CanIf_ResetResponseComplete"]
    Check --> Mask
```

| 场景 | 上游 | CanIf | 下游 | CanIf 明确不做的事 |
| --- | --- | --- | --- | --- |
| 初始化 | `UdsRuntime_Init` | `CanIf_Init` | Filter、Start、Notification | 不初始化 UDS 服务语义 |
| 新帧到达 | HAL 中断 | RX 回调、`PushFromIsr` | 软件队列 | 不解析 PCI，不执行 Flash |
| 主循环消费 | `IsoTp_ProcessIncoming` | `CanIf_Receive` | ISO-TP 分派 | 不重组多帧 PDU |
| 一般响应 | `IsoTp_SendCan` | `CanIf_Transmit` | HAL Tx FIFO | 不决定 SN、STmin、BlockSize |
| ECU Reset | UDS 业务层 | Arm / Complete 接口 | 成功后 MCU 复位 | 不判断 UDS 子功能是否合法 |
| 总线错误 | HAL 错误回调 | 状态/统计更新 | 后续发送被拒绝 | 不自动恢复 bus-off |

---

# 9. 四个最容易混淆的判断

1. **过滤通过 ≠ ISO-TP 合法。** CanIf 只检查标准数据帧、`0x7E0` 和 DLC=8；PCI、SN、长度和流控规则由 ISO-TP 检查。
2. **进入软件队列 ≠ UDS 请求完整。** 多帧请求还必须经 ISO-TP 收齐所有 CF，最终 `rx_complete=true` 才会被 UDS 核心取走。
3. **进入 Tx FIFO ≠ 物理发送成功。** `CanIf_Transmit()==true` 仅说明 HAL 接管；0x11 需要继续检查 TXBRP/TXBTO。
4. **`s_operational=true` ≠ 通信必定成功。** 它只表明初始化完整且本模块未记录 bus-off，不能取代 CAN 分析仪或 Tester 的实车验证。

---

# 10. 当前基础版范围与阅读验收

当前 CanIf 已实现但有限制：只支持 FDCAN1、一个 `0x7E0→0x7E8` 物理寻址通道、11 位标准 ID、Classical CAN DLC=8；不支持多 ID、扩展 ID、CAN FD/BRS、bus-off 自动恢复，也不在 ISR 内进行 ISO-TP、UDS、Flash 或 CRC 处理。

建议按下面顺序验收理解：

| 顺序 | 阅读对象 | 应能回答的问题 |
| --- | --- | --- |
| 1 | `can_if.h` | `can_if_frame_t` 和 `can_if_stats_t` 的每个字段由谁维护？ |
| 2 | `CanIf_Init` | 为什么 `MX_FDCAN1_Init` 后还必须配置 Filter、Start、Notification？ |
| 3 | RX 回调与 `PushFromIsr` | 队列满时为什么丢新帧？为什么不在 ISR 解析 ISO-TP？ |
| 4 | `CanIf_Receive` | 该函数返回 `true` 后，哪一层才开始识别 SF/FF/CF/FC？ |
| 5 | `CanIf_Transmit` | ISO-TP 与 CanIf 分别负责“组帧”和“提交硬件”的哪一部分？ |
| 6 | Reset 两个接口 | 为什么 0x11 不能仅凭 `CanIf_Transmit` 的 `true` 就复位？ |

自测：

1. ID 为 `0x7E1`、DLC=8 的帧会到达 `IsoTp_ProcessIncoming` 吗？为什么？
2. RX 队列满时新帧和旧帧如何处理，哪个统计字段会变化？
3. `IsoTp_SendCan` 返回成功而 Tester 没收到帧，`CanIf_Transmit` 为什么仍可能返回 `true`？
4. 普通 0x22 响应为何不需要 `CanIf_ArmResetResponse`，0x11 为什么需要？
