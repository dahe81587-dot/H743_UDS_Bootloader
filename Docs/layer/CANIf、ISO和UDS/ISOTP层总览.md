这张图表示的不是“一条直线执行到底”，而是 ISO-TP 适配层的三条运行路径：

1. 初始化时，绑定回调函数；
2. 接收 Tester 报文时，重组 UDS 请求；
3. ECU 要发送 UDS 响应时，把长响应拆成 ISO-TP 多帧发送。

核心文件是 [iso14229_stm32_fdcan.c (line 30)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:30)。

```mermaid
flowchart TB
    Init["IsoTpStm32Fdcan_Init"] --> Bind["base.send / recv / poll"]

    Bind --> Poll["IsoTp_Poll：周期轮询"]
    Poll --> Incoming["IsoTp_ProcessIncoming：处理接收帧"]
    Poll --> Cr["检查 N_Cr 接收超时"]
    Poll --> TxTask["IsoTp_ProcessTransmit：发送下一 CF"]

    Incoming --> RxCan["CanIf_Receive：取出 CAN 帧"]
    Incoming --> SF["IsoTp_HandleSingleFrame"]
    Incoming --> FF["IsoTp_HandleFirstFrame"]
    Incoming --> CF["IsoTp_HandleConsecutiveFrame"]
    Incoming --> FCIn["IsoTp_HandleFlowControl"]

    FF --> FCOut["IsoTp_SendFlowControl"]
    CF --> FCOut
    FCOut --> SendCan["IsoTp_SendCan"]
    TxTask --> SendCan
    SendCan --> CanTx["CanIf_Transmit"]

    UdsSend["iso14229 调用 UDSTpSend"] --> Send["IsoTp_Send"]
    Send --> SendCan

    UdsRecv["iso14229 调用 UDSTpRecv"] --> Recv["IsoTp_Recv"]
```

## 先理解最重要的关系

`IsoTpStm32Fdcan_Init()` 只在启动时运行一次。它把三个函数地址放入 `base`：

```
transport->base.send = IsoTp_Send;
transport->base.recv = IsoTp_Recv;
transport->base.poll = IsoTp_Poll;
```

之后，`iso14229` 第三方 UDS 库只认识 `UDSTp_t`，不知道 STM32、FDCAN 或你的 `iso14229_stm32_fdcan_t` 结构体。

它需要做不同事情时，就通过这三个入口回调你的代码：

| iso14229 想做的事                                | 它调用的入口 | 实际进入的项目函数 |
| ------------------------------------------------ | ------------ | ------------------ |
| 看看有没有收到新请求、是否超时、是否该发送下一帧 | `poll`       | `IsoTp_Poll()`     |
| 读取已重组完成的 UDS 请求                        | `recv`       | `IsoTp_Recv()`     |
| 发送 UDS 肯定响应或否定响应                      | `send`       | `IsoTp_Send()`     |

所以，`base.send / recv / poll` 是“第三方 UDS 库进入 STM32 ISO-TP 适配层的三扇门”。

------

## 例子一：Tester 发送一个短的 UDS 请求

假设 Tester 发来：

```
CAN ID: 0x7E0
数据: 03 22 F1 A0 00 00 00 00
```

含义是：

```
03          ISO-TP Single Frame，后面有 3 个有效字节
22 F1 A0    UDS 0x22：读取 DID F1A0
```

实际调用关系是：

```
主循环
  ↓
IsoTp_Poll()
  ↓
IsoTp_ProcessIncoming()
  ↓
CanIf_Receive()
  ↓
IsoTp_HandleSingleFrame()
  ↓
把 22 F1 A0 写入 tp->rx_buffer
设置 tp->rx_complete = true
```

随后第三方 UDS 库再调用：

```
UDSTpRecv()
  ↓
IsoTp_Recv()
  ↓
把 22 F1 A0 交给 iso14229 的 UDS 服务解析器
```

这里不需要 `IsoTp_SendFlowControl()`，因为单帧最多只能带 7 个有效字节，不存在后续连续帧。

------

## 例子二：Tester 发送一个较长的 UDS 请求

假设 Tester 要发送 20 字节 UDS 请求，无法装进单帧。

第一帧是：

```
10 14 xx xx xx xx xx xx
```

其中：

```
10 14 = First Frame，完整 UDS 数据总长度为 0x014 = 20 字节
```

调用过程：

```
IsoTp_Poll()
  ↓
IsoTp_ProcessIncoming()
  ↓
CanIf_Receive()
  ↓
IsoTp_HandleFirstFrame()
  ↓
保存前 6 个有效字节
记录总长度 20
设置期望序号 SN = 1
启动 N_Cr = 1000 ms 超时
  ↓
IsoTp_SendFlowControl()
  ↓
IsoTp_SendCan()
  ↓
CanIf_Transmit()
```

ECU 发出的 Flow Control 通常是：

```
30 08 01 00 00 00 00 00
```

含义：

```
30    CTS：Clear To Send，允许 Tester 继续发
08    Block Size = 8，最多连续发送 8 个 CF 后要再次等待 FC
01    STmin = 1 ms，连续帧之间至少间隔 1 ms
```

接着 Tester 发送：

```
21 ...
22 ...
```

它们分别进入：

```
IsoTp_HandleConsecutiveFrame()
```

这个函数负责：

1. 检查 CF 序号是否正确，例如先应为 `1`，再应为 `2`；
2. 把每帧最多 7 字节复制到 `rx_buffer`；
3. 更新当前已接收长度；
4. 重新启动 `N_Cr` 超时；
5. 收满 20 字节后设置 `rx_complete = true`；
6. 如果收到 8 个 CF 但报文还没结束，则再次调用 `IsoTp_SendFlowControl()`。

------

## 例子三：ECU 发送较长的 UDS 响应

假设 Tester 请求：

```
22 F1 A0
```

而 ECU 返回的 DID 数据共有 30 字节。

UDS 层不会直接调用 `CanIf_Transmit()`，而是：

```
iso14229
  ↓
UDSTpSend()
  ↓
IsoTp_Send()
```

`IsoTp_Send()` 判断：

```
长度 ≤ 7 字节：发送 Single Frame
长度 > 7 字节：发送 First Frame，并等待 Tester 的 Flow Control
```

30 字节属于多帧，因此它会：

```
IsoTp_Send()
  ↓
组织 First Frame：10 1E ...
  ↓
IsoTp_SendCan()
  ↓
CanIf_Transmit()
```

然后 ECU 进入“等待 Tester FC”的状态。

Tester 回复：

```
30 08 01 ...
```

这次 FC 不是 ECU 发出的，而是 ECU 收到的，所以路径是：

```
IsoTp_Poll()
  ↓
IsoTp_ProcessIncoming()
  ↓
IsoTp_HandleFlowControl()
```

`IsoTp_HandleFlowControl()` 会保存：

- `Block Size = 8`
- `STmin = 1 ms`
- 允许发送下一帧 CF

之后，主循环每次调用 `IsoTp_Poll()`，它都会调用：

```
IsoTp_ProcessTransmit()
```

该函数检查：

1. 是否仍在发送；
2. 是否还在等待 FC；
3. 是否已经超过 `N_Bs`；
4. 是否已经满足 `STmin`；
5. 是否达到当前 Block Size。

条件满足时，才发送一帧 CF：

```
IsoTp_ProcessTransmit()
  ↓
IsoTp_SendCan()
  ↓
CanIf_Transmit()
```

------

你可以把图中的函数分成下面四类来记：

| 类别       | 函数                                                         | 作用                                       |
| ---------- | ------------------------------------------------------------ | ------------------------------------------ |
| 初始化     | `IsoTpStm32Fdcan_Init`                                       | 注册 send、recv、poll 三个入口             |
| 接收重组   | `IsoTp_ProcessIncoming`、`HandleSingleFrame`、`HandleFirstFrame`、`HandleConsecutiveFrame` | 把 Tester 的多个 CAN 帧还原成一条 UDS 请求 |
| 发送分段   | `IsoTp_Send`、`IsoTp_ProcessTransmit`、`HandleFlowControl`   | 把 ECU 的一条 UDS 响应拆成多个 CAN 帧发送  |
| CAN 出入口 | `CanIf_Receive`、`IsoTp_SendCan`、`CanIf_Transmit`           | 与 FDCAN 驱动层收发 8 字节 CAN 帧          |

最关键的一句话是：

> `IsoTp_Poll()` 是整个 ISO-TP 适配层的“心跳函数”；主循环持续调用它，它负责接收 CAN 帧、检查超时、处理流控，并在合适时机发送下一帧。