可以把 `iso14229_stm32_fdcan_t` 看成 ISO-TP 的“单实例运行记录”。同一个 `tp` 指针从初始化开始，持续被 `poll`、接收处理、发送处理和 `iso14229` 回调共同使用；函数之间不靠返回大量数据传递状态，而是不断读写这个结构体。

相关字段定义见 [iso14229_stm32_fdcan.h (line 32)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Inc/iso14229_stm32_fdcan.h:32)。

先把字段按用途分组：

| 字段组                                          | 作用                                                         |
| ----------------------------------------------- | ------------------------------------------------------------ |
| `base.send / recv / poll`                       | iso14229 进入 STM32 ISO-TP 适配层的三个函数入口              |
| `rx_buffer / rx_size / rx_offset`               | ECU 接收方向：缓存、完整长度、已接收长度                     |
| `rx_next_sn / rx_block_count`                   | ECU 接收多帧时：下一帧期望序号、当前块已收到的 CF 数         |
| `rx_deadline_ms / rx_in_progress / rx_complete` | ECU 接收方向：N_Cr 超时、是否仍在重组、是否已有完整 UDS 请求 |
| `tx_buffer / tx_size / tx_offset`               | ECU 发送方向：缓存、总长度、已交给 CAN 发送的 payload 长度   |
| `tx_next_sn / tx_block_size / tx_block_count`   | ECU 发送多帧时：下一 CF 序号、Tester 指定 BS、当前块已发送 CF 数 |
| `tx_stmin_ms / tx_next_cf_ms`                   | Tester 指定的最小发送间隔，以及下一 CF 的最早发送时刻        |
| `tx_wait_fc / tx_deadline_ms / tx_wait_count`   | ECU 是否在等待 Tester FC、N_Bs 截止时刻、已收到的 FC WAIT 数 |
| `activity`                                      | 自上次读取后是否收到目标诊断 CAN 帧，用于阻止 Bootloader 自动跳 APP |
| `last_error`                                    | 最近一次 ISO-TP 不可恢复错误                                 |

下面以三个例子作为主线说明。

------

## 0. 三个例子开始前：初始化如何建立结构体

启动时，`UdsRuntime_Init()` 创建一个 `s_transport`，调用：

```
IsoTpStm32Fdcan_Init(&s_transport);
```

进入条件：

- `transport != NULL`；
- 此时尚未开始 ISO-TP 收发。

函数首先清零完整结构体：

```
memset(transport, 0, sizeof(*transport));
```

所以开始时的核心状态为：

```
rx_in_progress = false
rx_complete    = false
tx_in_progress = false
tx_wait_fc     = false
activity       = false
last_error     = ISO_TP_ERROR_NONE
```

然后绑定回调：

```
transport->base.send = IsoTp_Send;
transport->base.recv = IsoTp_Recv;
transport->base.poll = IsoTp_Poll;
```

这一步只修改 `base` 的三个函数指针。以后 iso14229 虽然拿到的是 `UDSTp_t *`，但由于 `base` 是结构体第一个成员，它实际仍指向同一块完整的 `iso14229_stm32_fdcan_t` 内存。

```
iso14229 持有 &tp->base
        ↓
调用 base.poll / base.recv / base.send
        ↓
适配层把 handle 转回 iso14229_stm32_fdcan_t *tp
        ↓
读写同一个 tp 的收发状态
```

------

# 例子一：Tester 发送短 UDS 请求 `03 22 F1 A0`

Tester 发出：

```
CAN ID: 0x7E0
CAN Data: 03 22 F1 A0 00 00 00 00
```

含义：

```
03       Single Frame，UDS payload 长度为 3
22 F1 A0 UDS ReadDataByIdentifier，读取 DID F1A0
```

## 1. `IsoTp_Poll()`：本轮的总入口

主循环调用：

```
UDSTpStatus_t status = IsoTp_Poll(&tp->base);
```

进入 `IsoTp_Poll()` 的前提是：

- `handle` 必须是有效的 `&tp->base`；
- 初始化已经完成；
- FDCAN 接收中断已经把 CAN 帧放进 `CanIf` 软件队列。

本轮开始时，假设结构体关键字段为：

```
rx_in_progress = false
rx_complete    = false
rx_size        = 0
rx_offset      = 0
activity       = false
last_error     = ISO_TP_ERROR_NONE
```

`IsoTp_Poll()` 的主要顺序是：

```
1. IsoTp_ProcessIncoming(tp, now)
2. 检查多帧接收 N_Cr 是否超时
3. IsoTp_ProcessTransmit(tp, now)
4. 根据 tx_in_progress / rx_complete / last_error 组合状态位
```

本例没有多帧发送任务，因此 `IsoTp_ProcessTransmit()` 会看到：

```
if (!tp->tx_in_progress)
{
    return;
}
```

立即返回，不修改发送字段。

------

## 2. `IsoTp_ProcessIncoming()`：从 CAN 队列取出该帧

进入条件：

- `CanIf_Receive(&frame)` 成功；
- 即软件接收队列中至少有一帧。

它先修改：

```
tp->activity = true;
```

这表示：“自上次 BootManager 查询以来，已经收到过目标诊断帧”。

然后检查：

```
frame.id == CAN_IF_REQUEST_ID
frame.length == CAN_IF_FRAME_DATA_SIZE
```

即：

```
frame.id     == 0x7E0
frame.length == 8
```

通过后，读取：

```
pci = frame.data[0] & ISO_TP_PCI_TYPE_MASK;
```

本例：

```
0x03 & 0xF0 = 0x00
```

因此路由至：

```
IsoTp_HandleSingleFrame(tp, frame.data);
```

------

## 3. `IsoTp_HandleSingleFrame()`：直接形成完整 UDS 请求

进入这个函数前，需要满足：

```
PCI 类型是 SF
```

函数内部继续判断：

```
length = data[0] & 0x0F;
```

得到：

```
length = 3
```

并要求：

```
length != 0
length <= 7
tp->rx_complete == false
```

最后一个条件很重要：如果上一条完整 UDS 请求还没有被 iso14229 通过 `recv()` 取走，就不能让新的 SF 覆盖 `rx_buffer`。

通过检查后，函数修改接收字段：

```
memcpy(tp->rx_buffer, &data[1], length);
tp->rx_size = length;
tp->rx_offset = length;
tp->rx_in_progress = false;
tp->rx_complete = true;
```

字段变化如下：

| 字段             | 进入前     | 执行后     | 含义                        |
| ---------------- | ---------- | ---------- | --------------------------- |
| `activity`       | `false`    | `true`     | 已观察到诊断 CAN 活动       |
| `rx_buffer`      | 无有效请求 | `22 F1 A0` | 已缓存完整 UDS 请求         |
| `rx_size`        | `0`        | `3`        | 完整 UDS 请求长度           |
| `rx_offset`      | `0`        | `3`        | 已接收长度等于总长度        |
| `rx_in_progress` | `false`    | `false`    | SF 不需要等待后续 CF        |
| `rx_complete`    | `false`    | `true`     | 已有完整请求可交给 iso14229 |

这里不修改：

```
rx_next_sn
rx_block_count
rx_deadline_ms
```

因为 SF 没有 CF、SN、BS 或 N_Cr 超时概念。

------

## 4. `IsoTp_Poll()` 返回 `UDS_TP_RECV_COMPLETE`

回到 `IsoTp_Poll()` 后：

```
if (tp->rx_complete)
{
    status |= UDS_TP_RECV_COMPLETE;
}
```

因此它返回：

```
status = UDS_TP_RECV_COMPLETE
```

这不是把数据交给 UDS 层，而是告诉 iso14229：

> transport 内部已经准备好一条完整 UDS 请求，请调用 `recv()` 来取。

------

## 5. `IsoTp_Recv()`：iso14229 取走 `22 F1 A0`

随后 iso14229 调用：

```
IsoTp_Recv(&tp->base, uds_buffer, uds_buffer_size, &info);
```

进入条件：

```
tp != NULL
buffer != NULL
tp->rx_complete == true
```

如果 `rx_complete == false`，立即返回 `0`，代表当前没有完整请求。

本例中：

```
length = tp->rx_size;   /* length = 3 */
memcpy(buffer, tp->rx_buffer, length);
```

接着清除“已交付”状态：

```
tp->rx_complete = false;
tp->rx_size = 0U;
tp->rx_offset = 0U;
```

字段变化：

| 字段          | `recv()` 前 | `recv()` 后        | 原因                                               |
| ------------- | ----------- | ------------------ | -------------------------------------------------- |
| `rx_buffer`   | `22 F1 A0`  | 内容保留但不再有效 | 不必主动清零，长度和完成标志已失效                 |
| `rx_complete` | `true`      | `false`            | iso14229 已取走本条请求                            |
| `rx_size`     | `3`         | `0`                | 不再存在待交付请求                                 |
| `rx_offset`   | `3`         | `0`                | 为下一条请求恢复初态                               |
| `activity`    | `true`      | 不在此处修改       | 由 `IsoTpStm32Fdcan_TakeActivity()` 单独读取后清零 |

所以短帧的接收过程可以记成：

```
空闲
  ↓ 收到 SF
rx_buffer = UDS 请求
rx_size = rx_offset = 实际长度
rx_complete = true
  ↓ iso14229 调用 recv
rx_complete = false
rx_size = rx_offset = 0
  ↓
重新等待下一条请求
```

------

# 例子二：Tester 发送 20 字节多帧 UDS 请求

假设 Tester 发送完整长度为 20 字节的 UDS 请求。

First Frame：

```
10 14 D0 D1 D2 D3 D4 D5
```

其中：

```
10 14  FF，完整 UDS payload 长度为 0x014 = 20
D0~D5  FF 中携带的前 6 个 UDS 数据字节
```

后续 Tester 会发送：

```
21 D6 D7 D8 D9 D10 D11 D12
22 D13 D14 D15 D16 D17 D18 D19
```

------

## 1. `IsoTp_ProcessIncoming()`：识别为 FF

与例子一相同，`IsoTp_Poll()` 先调用 `IsoTp_ProcessIncoming()`。

进入条件：

```
CanIf_Receive() 成功
ID 为 0x7E0
DLC 为 8
PCI 高四位为 0x10
```

这次：

```
pci = frame.data[0] & 0xF0U;
```

结果是：

```
0x10
```

因此进入：

```
IsoTp_HandleFirstFrame(tp, frame.data, now);
```

此时假设接收侧仍为空闲：

```
rx_in_progress = false
rx_complete    = false
rx_size        = 0
rx_offset      = 0
rx_block_count = 0
```

------

## 2. `IsoTp_HandleFirstFrame()`：建立接收上下文并发送第一帧 FC

函数先从 FF 解析总长度：

```
total = ((data[0] & 0x0FU) << 8U) | data[1];
```

本例：

```
total = ((0x10 & 0x0F) << 8) | 0x14
      = 20
```

进入有效 FF 路径的条件为：

```
total > 7U
total <= ISO_TP_MAX_PAYLOAD      /* 当前为 256 */
tp->rx_complete == false
```

如果 `total <= 7`，说明 Tester 错把应使用 SF 的报文作为 FF 发送。

如果 `total > 256`，说明当前静态 `rx_buffer` 装不下。ECU 会先尝试发送：

```
FC Overflow：32 00 00 ...
```

随后记录错误并停止本次收包。

本例长度合法，因此函数执行：

```
memcpy(tp->rx_buffer, &data[2], 6U);
tp->rx_size = total;
tp->rx_offset = 6U;
tp->rx_next_sn = 1U;
tp->rx_block_count = 0U;
tp->rx_deadline_ms = now + ISO_TP_N_CR_MS;
tp->rx_in_progress = true;
IsoTp_SendFlowControl(tp, ISO_TP_FC_CTS);
```

字段变化：

| 字段              | FF 前      | FF 后           | 含义                           |
| ----------------- | ---------- | --------------- | ------------------------------ |
| `rx_buffer[0..5]` | 无有效数据 | `D0~D5`         | 保存 FF 已携带的前 6 字节      |
| `rx_size`         | `0`        | `20`            | 此完整 UDS 请求总长度          |
| `rx_offset`       | `0`        | `6`             | 当前已经接收前 6 字节          |
| `rx_next_sn`      | 无意义     | `1`             | 下一帧必须是 `0x21`            |
| `rx_block_count`  | `0`        | `0`             | 尚未收到任何 CF                |
| `rx_deadline_ms`  | 无意义     | `now + 1000 ms` | 等待第一个 CF 的 N_Cr 截止时间 |
| `rx_in_progress`  | `false`    | `true`          | 正在等待后续 CF                |
| `rx_complete`     | `false`    | `false`         | 报文尚未收齐                   |
| `activity`        | `false`    | `true`          | 已收到诊断活动                 |

接着发送：

```
30 08 01 00 00 00 00 00
```

含义：

```
30  CTS，允许继续发送
08  ECU 接收方规定：每组最多接收 8 个 CF
01  Tester 每两个 CF 之间至少间隔 1 ms
```

注意：`IsoTp_SendFlowControl()` 本身主要发送 CAN 帧。接收状态已经在 `IsoTp_HandleFirstFrame()` 中建立完成。

------

## 3. 第一个 CF：`21 D6 ... D12`

Tester 发送 `CF1`：

```
21 D6 D7 D8 D9 D10 D11 D12
```

进入 `IsoTp_HandleConsecutiveFrame()` 的前提是：

```
tp->rx_in_progress == true
sn == tp->rx_next_sn
tp->rx_offset <= tp->rx_size
tp->rx_size <= ISO_TP_MAX_PAYLOAD
```

本例在进入前：

```
rx_in_progress = true
rx_next_sn     = 1
rx_offset      = 6
rx_size        = 20
rx_block_count = 0
```

CF 的 `SN = 1`，与 `rx_next_sn = 1` 一致，因此可以接收。

函数计算：

```
remaining = rx_size - rx_offset
          = 20 - 6
          = 14

chunk = min(remaining, 7)
      = 7
```

然后修改：

```
memcpy(&tp->rx_buffer[tp->rx_offset], &data[1], chunk);
tp->rx_offset += chunk;
tp->rx_next_sn = (tp->rx_next_sn + 1U) & 0x0FU;
tp->rx_block_count++;
tp->rx_deadline_ms = now + ISO_TP_N_CR_MS;
```

变化如下：

| 字段               | CF1 前     | CF1 后                     |
| ------------------ | ---------- | -------------------------- |
| `rx_buffer[6..12]` | 未接收     | `D6~D12`                   |
| `rx_offset`        | `6`        | `13`                       |
| `rx_next_sn`       | `1`        | `2`                        |
| `rx_block_count`   | `0`        | `1`                        |
| `rx_deadline_ms`   | 旧截止时间 | 刷新为当前 `now + 1000 ms` |
| `rx_in_progress`   | `true`     | `true`                     |
| `rx_complete`      | `false`    | `false`                    |

此时：

```
rx_offset = 13
rx_size   = 20
```

还没有收齐；同时：

```
rx_block_count = 1 < BlockSize 8
```

因此 ECU 不发送新的 FC，继续等待 `SN = 2` 的下一帧 CF。

------

## 4. 第二个 CF：`22 D13 ... D19`

Tester 发送：

```
22 D13 D14 D15 D16 D17 D18 D19
```

进入前：

```
rx_in_progress = true
rx_next_sn     = 2
rx_offset      = 13
rx_size        = 20
```

这次：

```
remaining = 20 - 13 = 7
chunk = 7
```

数据复制完成后：

```
rx_offset = 20
rx_next_sn = 3
rx_block_count = 2
```

随后关键判断：

```
if (tp->rx_offset == tp->rx_size)
{
    tp->rx_in_progress = false;
    tp->rx_complete = true;
}
```

最终状态：

| 字段               | 最终值   | 含义                       |
| ------------------ | -------- | -------------------------- |
| `rx_size`          | `20`     | 本条完整请求长度           |
| `rx_offset`        | `20`     | 已收长度等于总长度         |
| `rx_in_progress`   | `false`  | 不再等待 CF                |
| `rx_complete`      | `true`   | 完整请求可交给 iso14229    |
| `rx_next_sn`       | `3`      | 已计算，但本条事务不再使用 |
| `rx_block_count`   | `2`      | 本条事务收到 2 个 CF       |
| `rx_buffer[0..19]` | `D0~D19` | 完整 UDS payload           |

因为“完整接收”判断优先于“达到 BlockSize”判断，所以即使最后一帧恰好是第 8 个 CF，也不会再发送 FC。原因很简单：Tester 已经没有更多 CF 需要发送。

随后 `IsoTp_Poll()` 返回：

```
UDS_TP_RECV_COMPLETE
```

iso14229 调用 `IsoTp_Recv()` 取走 20 字节数据，再把：

```
rx_complete = false
rx_size = 0
rx_offset = 0
```

恢复到可接收下一条请求的状态。

------

# 例子三：ECU 发送 30 字节 UDS 响应

假设 iso14229 已完成 UDS 服务处理，需要发送一个 30 字节响应。

设完整 UDS payload 为：

```
R0 R1 R2 ... R29
```

------

## 1. iso14229 调用 `IsoTp_Send()`

调用链：

```
iso14229
  ↓
tp->base.send(...)
  ↓
IsoTp_Send(UDSTp_t *handle, ...)
  ↓
把 handle 转回 iso14229_stm32_fdcan_t *tp
```

进入多帧发送路径的条件为：

```
tp != NULL
buffer != NULL
length > 7U
length <= ISO_TP_MAX_PAYLOAD
tp->tx_in_progress == false
```

最后一个条件表示：当前没有另一条未完成的多帧响应占用 `tx_buffer`。

如果已有发送任务：

```
tp->tx_in_progress == true
```

新响应会返回 `-1`，不会覆盖原来的发送缓存。

------

## 2. `IsoTp_Send()`：缓存响应、发送 FF、进入等待 FC 状态

由于 `30 > 7`，进入 FF 分支：

```
memcpy(tp->tx_buffer, buffer, length);
tp->tx_size = length;
tp->tx_offset = 6U;
tp->tx_next_sn = 1U;
tp->tx_wait_count = 0U;
tp->tx_in_progress = true;
tp->tx_wait_fc = true;
tp->tx_deadline_ms = UDSMillis() + ISO_TP_N_BS_MS;
```

同时构造 FF：

```
frame[0] = 0x10 | ((length >> 8) & 0x0F);
frame[1] = length;
memcpy(&frame[2], buffer, 6U);
```

30 十进制是 `0x1E`，所以发出的 FF 为：

```
10 1E R0 R1 R2 R3 R4 R5
```

发送后，结构体变化如下：

| 字段               | `IsoTp_Send()` 前 | `IsoTp_Send()` 后   | 原因                         |
| ------------------ | ----------------- | ------------------- | ---------------------------- |
| `tx_buffer[0..29]` | 无有效响应        | `R0~R29`            | 保存完整响应，供后续 CF 使用 |
| `tx_size`          | `0`               | `30`                | 完整响应 payload 长度        |
| `tx_offset`        | `0`               | `6`                 | 前 6 字节已放进 FF           |
| `tx_next_sn`       | 无意义            | `1`                 | 第一帧 CF 必须使用 SN=1      |
| `tx_wait_count`    | 无意义            | `0`                 | 尚未收到 FC WAIT             |
| `tx_in_progress`   | `false`           | `true`              | 多帧发送事务已经建立         |
| `tx_wait_fc`       | `false`           | `true`              | FF 后必须等待 Tester FC      |
| `tx_deadline_ms`   | 无意义            | `当前时间 + N_Bs`   | 等待 Tester FC 的超时边界    |
| `last_error`       | 旧值              | `ISO_TP_ERROR_NONE` | 开始新传输前清除旧错误       |

现在虽然 FF 已经进入 CAN 发送通道，但 ECU 还不能发送 CF。

`IsoTp_Poll()` 此时会返回：

```
UDS_TP_SEND_IN_PROGRESS
```

因为：

```
tp->tx_in_progress == true
```

------

## 3. Tester 返回 `FC(CTS)`：解除发送许可等待

Tester 作为接收方，需要发送：

```
30 08 01 00 00 00 00 00
```

含义：

```
30  CTS：允许 ECU 继续发 CF
08  每组最多连续发送 8 个 CF
01  两个 CF 之间至少相隔 1 ms
```

该 CAN 帧同样先进入：

```
IsoTp_Poll()
  ↓
IsoTp_ProcessIncoming()
  ↓
IsoTp_HandleFlowControl()
```

`IsoTp_HandleFlowControl()` 的入口条件非常严格：

```
tp->tx_in_progress == true
tp->tx_wait_fc == true
```

也就是说，ECU 必须确实存在一条正在发送的多帧响应，并且当前确实正在等 FC。

如果 Tester 无缘无故发送 FC，或者 ECU 已经发送结束却又收到旧 FC，代码会：

```
IsoTp_SetError(tp, ISO_TP_ERROR_PROTOCOL);
```

收到合法 `CTS` 后，函数修改：

```
tp->tx_block_size = data[1];
tp->tx_block_count = 0U;
tp->tx_stmin_ms = stmin;
tp->tx_wait_fc = false;
tp->tx_next_cf_ms = now + stmin;
```

字段变化：

| 字段             | 收到 FC 前   | 收到 CTS 后      | 含义                     |
| ---------------- | ------------ | ---------------- | ------------------------ |
| `tx_wait_fc`     | `true`       | `false`          | ECU 获得发送 CF 的许可   |
| `tx_block_size`  | 未定义或旧值 | `8`              | 当前组允许发送 8 个 CF   |
| `tx_block_count` | 未定义或旧值 | `0`              | 新一组 CF 从零计数       |
| `tx_stmin_ms`    | 未定义或旧值 | `1 ms`           | Tester 指定最小间隔      |
| `tx_next_cf_ms`  | 无意义       | `now + 1 ms`     | 第一帧 CF 的最早发送时刻 |
| `tx_in_progress` | `true`       | `true`           | 响应还未全部发送         |
| `tx_deadline_ms` | 原 N_Bs 值   | 不再用于当前等待 | 当前不再等待 FC          |

------

## 4. 后续每轮 `poll()`：`IsoTp_ProcessTransmit()` 决定是否发送 CF

此后主循环持续调用 `IsoTp_Poll()`，它每次都会调用：

```
IsoTp_ProcessTransmit(tp, now);
```

但函数是否真的发 CF，要经过以下入口判断：

```
if (!tp->tx_in_progress)
{
    return;
}

if (tp->tx_wait_fc)
{
    /* 只检查 N_Bs 超时，不发送 CF */
    return;
}

if (!IsoTp_TimeExpired(now, tp->tx_next_cf_ms))
{
    /* STmin 尚未到达，不发送 CF */
    return;
}
```

所以即使 `poll()` 每轮都调用发送处理函数，也不会每轮都发 CAN 帧。

只有同时满足：

```
仍有发送任务
且当前不等待 FC
且已经到达 STmin 规定的发送时刻
```

才会构造下一帧 CF。

------

## 5. 发送 CF1、CF2、CF3、CF4

30 字节响应中，FF 已经发送前 6 字节，剩余：

```
30 - 6 = 24 字节
```

因此需要：

```
CF1：7 字节
CF2：7 字节
CF3：7 字节
CF4：3 字节
```

### CF1

发送前：

```
tx_size        = 30
tx_offset      = 6
tx_next_sn     = 1
tx_block_count = 0
tx_block_size  = 8
tx_wait_fc     = false
```

函数计算：

```
remaining = 30 - 6 = 24
chunk = min(24, 7) = 7
```

构造：

```
21 R6 R7 R8 R9 R10 R11 R12
```

发送成功后：

```
tp->tx_offset += chunk;        /* 6 -> 13 */
tp->tx_next_sn = 2U;           /* 1 -> 2 */
tp->tx_block_count++;          /* 0 -> 1 */
tp->tx_next_cf_ms = now + 1U;
```

### CF2 和 CF3

同样按 STmin 逐帧执行：

| 帧        | `tx_offset` 发送前 | 本帧长度 | `tx_offset` 发送后 | `tx_next_sn` 发送后 | `tx_block_count` |
| --------- | ------------------ | -------- | ------------------ | ------------------- | ---------------- |
| CF1，SN=1 | 6                  | 7        | 13                 | 2                   | 1                |
| CF2，SN=2 | 13                 | 7        | 20                 | 3                   | 2                |
| CF3，SN=3 | 20                 | 7        | 27                 | 4                   | 3                |
| CF4，SN=4 | 27                 | 3        | 30                 | 5                   | 4                |

### CF4：最后一个连续帧

CF4 发送后：

```
tx_offset == tx_size
30 == 30
```

因此执行：

```
tp->tx_in_progress = false;
```

最终状态：

| 字段             | 最终值   | 含义                           |
| ---------------- | -------- | ------------------------------ |
| `tx_offset`      | `30`     | 所有 payload 都已被 FF/CF 接管 |
| `tx_size`        | `30`     | 当前事务原始响应长度，暂时保留 |
| `tx_in_progress` | `false`  | 发送状态机结束                 |
| `tx_wait_fc`     | `false`  | 当前不等待 Tester FC           |
| `tx_block_count` | `4`      | 本事务实际发送 4 个 CF         |
| `tx_next_sn`     | `5`      | 已推进但当前事务不再使用       |
| `tx_buffer`      | 内容保留 | 下一条多帧发送会覆盖它         |

下一轮 `IsoTp_Poll()` 仍会调用 `IsoTp_ProcessTransmit()`，但其第一句就是：

```
if (!tp->tx_in_progress)
{
    return;
}
```

所以不会再发送 CF，也不会因为：

```
tx_size - tx_offset = 0
```

而误触发 Overflow。

------

## 6. 如果响应超过一个 BlockSize，会发生什么

本例只有 4 个 CF，小于 Tester 指定的 `BS=8`，所以 ECU 不需要再次等待 FC。

如果响应足够长，已经发送 8 个 CF，且还没有发送完，代码会进入：

```
else if ((tp->tx_block_size != 0U) &&
         (tp->tx_block_count >= tp->tx_block_size))
{
    tp->tx_wait_fc = true;
    tp->tx_deadline_ms = now + ISO_TP_N_BS_MS;
}
```

此时字段变化：

```
tx_wait_fc     = true
tx_deadline_ms = 当前时间 + 1000 ms
tx_in_progress = true
```

含义是：

> 这条 UDS 响应还没有发送完，但 ECU 已经按 Tester 的 BS 规定发完本组 CF，必须等待 Tester 主动发新的 FC。

Tester 发送下一帧 `FC(CTS)` 后，`IsoTp_HandleFlowControl()` 再次执行：

```
tx_block_count = 0
tx_wait_fc = false
tx_block_size = 新 FC 中的 BS
tx_stmin_ms = 新 FC 中的 STmin
tx_next_cf_ms = now + STmin
```

ECU 才继续发送下一组 CF。

------

## 三个例子的状态差异

| 场景                | 关键完成标志             | 数据交给谁                   | 是否等待 FC                                 |
| ------------------- | ------------------------ | ---------------------------- | ------------------------------------------- |
| Tester 发送 SF      | `rx_complete = true`     | `IsoTp_Recv()` 交给 iso14229 | 否                                          |
| Tester 发送 FF + CF | `rx_complete = true`     | `IsoTp_Recv()` 交给 iso14229 | ECU 作为接收方，按 BS 主动发送 FC 给 Tester |
| ECU 发送 FF + CF    | `tx_in_progress = false` | CAN/FDCAN 发送路径           | ECU 作为发送方，等待 Tester 主动发送 FC     |

最关键的区分是：

```
rx_*：ECU 接收 Tester 发来的 UDS 请求
tx_*：ECU 向 Tester 发送 UDS 响应
```

而 `IsoTp_Poll()` 是唯一持续推进两套状态机的函数：

```
每轮 Poll
  ├─ 取出并重组 Tester 帧：更新 rx_*
  ├─ 检查接收超时：必要时停止 rx_*
  ├─ 根据 FC、STmin、BS 发送响应 CF：更新 tx_*
  └─ 返回 RECV_COMPLETE / SEND_IN_PROGRESS / ERR 状态给 iso14229
```