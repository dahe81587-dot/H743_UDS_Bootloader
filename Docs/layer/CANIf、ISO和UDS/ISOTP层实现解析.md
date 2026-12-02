下面把 `iso14229_stm32_fdcan` 适配层完整拆开。它的本质是：

> 用项目自写的 ISO-TP 状态机，把 STM32 FDCAN 的 8 字节 CAN 帧，适配成第三方 `iso14229` 所需要的“完整 UDS 报文收发接口”。

它不解析 `0x10/0x27/0x34` 等 UDS 服务，不写 Flash，也不直接调用 `UDSServer_HandleEvent()`；这些属于第三方 UDS 核心和项目业务层。

源码入口：

- [iso14229_stm32_fdcan.h (line 1)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Inc/iso14229_stm32_fdcan.h:1)
- [iso14229_stm32_fdcan.c (line 1)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:1)

------

# 1. 它在整个项目中的位置

```mermaid
flowchart LR
    A["Tester 0x7E0"] --> B["FDCAN HAL"]
    B --> C["CanIf ISR 队列"]
    C --> D["iso14229_stm32_fdcan"]
    D --> E["iso14229 UDS Server"]
    E --> F["UdsServer_HandleEvent"]
    F --> G["UpdateManager / FlashIf"]

    E --> D
    D --> H["CanIf_Transmit"]
    H --> I["FDCAN 0x7E8"]
```

运行时调用主线：

```
UdsRuntime_Task()
  └─ UDSServerPoll(&s_server)
       ├─ UDSTpPoll(srv->tp)
       │    └─ IsoTp_Poll()
       │         ├─ IsoTp_ProcessIncoming()
       │         └─ IsoTp_ProcessTransmit()
       │
       ├─ UDSTpRecv(...)
       │    └─ IsoTp_Recv()
       │
       └─ UDSTpSend(...)
            └─ IsoTp_Send()
```

初始化绑定发生在 [uds_runtime.c (line 36)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:36)：

```
IsoTpStm32Fdcan_Init(&s_transport);

s_server.tp = IsoTpStm32Fdcan_GetHandle(&s_transport);
```

这里的 `s_server.tp` 是第三方库看到的“传输接口”；它并不知道底下使用 STM32、FDCAN、CanIf 或 ISO-TP。

------

# 2. 编译期常量

头文件中的常量定义了当前项目的 ISO-TP 通信边界：

| 宏                   | 当前值 | 含义                                                         |
| -------------------- | ------ | ------------------------------------------------------------ |
| `ISO_TP_MAX_PAYLOAD` | 256    | 一条完整 UDS 请求或响应最大 256 字节                         |
| `ISO_TP_BLOCK_SIZE`  | 8      | ECU 接收多帧请求时，每收 8 个 CF 再发送一次 FC-CTS           |
| `ISO_TP_STMIN_MS`    | 1      | ECU 回复 Tester 的 FC 中声明：Tester 两个 CF 间至少间隔 1 ms |
| `ISO_TP_N_BS_MS`     | 1000   | ECU 发送 FF 后，最多等 Tester FC 1000 ms                     |
| `ISO_TP_N_CR_MS`     | 1000   | ECU 收到 FF/CF 后，最多等下一 CF 1000 ms                     |

因此当前实现是：

```
固定物理寻址：0x7E0 → 0x7E8
Classical CAN：每帧 8 字节
单实例：同一时刻最多一条待接收请求、一条待发送响应
```

------

# 3. 错误枚举 `iso_tp_error_t`

| 枚举值                     | 出现的典型情况                             |
| -------------------------- | ------------------------------------------ |
| `ISO_TP_ERROR_NONE`        | 当前无记录错误                             |
| `ISO_TP_ERROR_OVERFLOW`    | FF 长度超过 256、复制越界、上层缓冲不足    |
| `ISO_TP_ERROR_SEQUENCE`    | CF 序号 SN 与期望值不同                    |
| `ISO_TP_ERROR_TIMEOUT`     | N_Bs 或 N_Cr 超时                          |
| `ISO_TP_ERROR_FLOW_STATUS` | FC 为 Overflow、WAIT 太多、非法状态        |
| `ISO_TP_ERROR_CAN_TX`      | `CanIf_Transmit()` 未能接管帧              |
| `ISO_TP_ERROR_PROTOCOL`    | PCI、长度、STmin、帧类型或调用上下文不合法 |

它是“最近一次不可恢复传输错误”的记录，不是 UDS NRC。

重要一点：当前 `IsoTp_Poll()` 会把错误转换为 `UDS_TP_ERR` 状态位，但第三方 `UDSServerPoll()` 当前并没有把该状态位自动转换成某条 UDS 负响应。因此它主要用于停止损坏事务与调试追溯。

------

# 4. 核心结构体 `iso14229_stm32_fdcan_t`

定义在 [头文件第 32 行 (line 32)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Inc/iso14229_stm32_fdcan.h:32)。

```
typedef struct
{
  UDSTp_t base;
  uint8_t rx_buffer[256];
  uint8_t tx_buffer[256];
  ...
} iso14229_stm32_fdcan_t;
```

## 4.1 `base` 为什么必须是第一个成员

```
UDSTp_t base;
```

第三方 `iso14229` 只认识 `UDSTp_t *`。但适配层还需要访问自己的接收缓冲、发送缓冲、SN、超时等状态。

由于 `base` 位于结构体起始地址：

```
iso14229_stm32_fdcan_t 的首地址
=
base 的首地址
```

所以回调内可以安全转换：

```c
iso14229_stm32_fdcan_t *tp =
    (iso14229_stm32_fdcan_t *)handle;//强制转换，首地址相同
```

这相当于 C 中的“接口基类”模式。

## 4.2 接收方向成员

| 成员             | 含义                                   |
| ---------------- | -------------------------------------- |
| `rx_buffer[256]` | 保存重组完成的完整 UDS 请求            |
| `rx_size`        | FF 声明的完整请求长度                  |
| `rx_offset`      | 已复制进 `rx_buffer` 的字节数          |
| `rx_deadline_ms` | 等待下一 CF 的 N_Cr 截止时间           |
| `rx_next_sn`     | 下一 CF 应携带的 4 bit Sequence Number |
| `rx_block_count` | 当前块内已经接收的 CF 数               |
| `rx_in_progress` | 当前正在接收多帧请求                   |
| `rx_complete`    | 已重组完整请求，等待 `iso14229` 取走   |

## 4.3 发送方向成员

| 成员             | 含义                                      |
| ---------------- | ----------------------------------------- |
| `tx_buffer[256]` | 保存待拆分的完整 UDS 响应                 |
| `tx_size`        | 上层提交的完整响应长度                    |
| `tx_offset`      | 已通过 SF/FF/CF 发送的字节数              |
| `tx_deadline_ms` | 等待 Tester FC 的 N_Bs 截止时间           |
| `tx_next_cf_ms`  | 满足 STmin 后下一 CF 最早允许发送的时刻   |
| `tx_next_sn`     | 下一 CF 使用的 4 bit SN                   |
| `tx_block_size`  | Tester 在 FC 中要求的块大小；0 表示无限制 |
| `tx_block_count` | 当前块已经发送的 CF 数                    |
| `tx_stmin_ms`    | Tester FC 中 STmin 转换后的毫秒值         |
| `tx_wait_fc`     | ECU 发完 FF 或一个 Block 后正在等待 FC    |
| `tx_in_progress` | 当前存在未完成的多帧响应                  |

## 4.4 辅助成员

| 成员         | 用途                                                     |
| ------------ | -------------------------------------------------------- |
| `activity`   | 自上次查询后是否收到过目标诊断帧；用于阻止 Boot 跳转 APP |
| `last_error` | 最近一次 ISO-TP 错误，用于状态查询和测试                 |

------

# 5. 初始化函数

## `IsoTpStm32Fdcan_Init()`

见 [第 593 行 (line 593)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:593)。

核心代码：

```
memset(transport, 0, sizeof(*transport));
transport->base.send = IsoTp_Send;
transport->base.recv = IsoTp_Recv;
transport->base.poll = IsoTp_Poll;
```

逐句理解：

1. `transport == NULL` 时直接返回，避免空指针访问。
2. `memset()` 清零全部收发状态、超时、序号、错误与缓冲。
3. 绑定 `send`：第三方要发送完整 UDS 响应时，会进入 `IsoTp_Send()`。
4. 绑定 `recv`：第三方要读取完整 UDS 请求时，会进入 `IsoTp_Recv()`。
5. 绑定 `poll`：第三方每轮主循环推进通信时，会进入 `IsoTp_Poll()`。

`IsoTpStm32Fdcan_GetHandle()` 只是返回：

```
return &transport->base;
```

第三方库拿到的是接口句柄，不会直接触碰项目内部状态。

------

# 6. 接收主线

```mermaid
flowchart TD
    A["IsoTp_Poll"] --> B["IsoTp_ProcessIncoming"]
    B --> C["CanIf_Receive"]
    C --> D{"PCI 类型"}
    D -->|SF| E["HandleSingleFrame"]
    D -->|FF| F["HandleFirstFrame"]
    D -->|CF| G["HandleConsecutiveFrame"]
    D -->|FC| H["HandleFlowControl"]
    E --> I["rx_complete = true"]
    F --> J["回复 FC CTS"]
    G --> I
    I --> K["IsoTp_Recv"]
    K --> L["iso14229 解析 UDS"]
```

------

# 7. 时间判断：`IsoTp_TimeExpired()`

见 [第 30 行 (line 30)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:30)。

```
return ((int32_t)(now - deadline) >= 0);
```

逐句含义：

1. `now - deadline` 使用 `uint32_t` 无符号减法。

2. 即使 Tick 从 `0xFFFFFFFF` 回绕到 `0`，减法依然会按模 \(2^{32}\) 正确计算。

3. 强制转换为 

   ```
   int32_t
   ```

    后：

   - 非负：当前时刻已到达或超过 deadline；
   - 负值：deadline 仍在未来。

4. 前提是任意单次等待时间小于 \(2^{31}\) ms；本工程 1000 ms 远小于该值。

如果写成：

```
now >= deadline
```

在 Tick 回绕后会产生错误。

------

# 8. CAN 发送封装：`IsoTp_SendCan()`

见 [第 46 行 (line 46)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:46)。

```
can_if_frame_t frame = {
  .id = CAN_IF_RESPONSE_ID,
  .length = CAN_IF_FRAME_DATA_SIZE
};
```

含义：

- 固定响应 ID 为 `0x7E8`；
- 固定有效长度为 8；
- ISO-TP 即使 SF 只有 3 个有效字节，也按 Classical CAN DLC=8 输出，剩余字节由 CANIF 补零。

```
memcpy(frame.data, data, CAN_IF_FRAME_DATA_SIZE);
return CanIf_Transmit(&frame);
```

- 复制完整 8 字节 ISO-TP N_PDU；
- 所有 SF、FF、CF、FC 都走同一个硬件出口；
- `true` 只表示 CANIF/HAL 已接管发送请求，不等于总线物理发送完成。

------

# 9. 统一停止错误事务：`IsoTp_SetError()`

见 [第 69 行 (line 69)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:69)。

```
tp->last_error = error;
tp->rx_in_progress = false;
tp->tx_in_progress = false;
tp->tx_wait_fc = false;
```

它的目的不是“单纯记录错误”，而是防止残留状态污染下一笔通信。

例如：已收到 FF 和两个 CF 后，第三个 CF 的 SN 错误。若只记录错误但保持 `rx_offset`，之后的帧可能会继续被追加到已经损坏的数据中。

因此它会：

1. 保存错误原因；
2. 放弃当前多帧接收；
3. 放弃当前多帧发送；
4. 取消等待 FC 状态。

注意：它不会清空整个 `rx_buffer/tx_buffer`，因为只要长度、偏移和进行标志被正确重置，旧字节就不再具有有效语义。

------

# 10. Flow Control 发送：`IsoTp_SendFlowControl()`

见 [第 90 行 (line 90)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:90)。

```
frame[0] = ISO_TP_PCI_FC | flow_status;
frame[1] = ISO_TP_BLOCK_SIZE;
frame[2] = ISO_TP_STMIN_MS;
```

构造的 FC 格式：

```
Byte 0：0x30 | FS
Byte 1：BS
Byte 2：STmin
Byte 3~7：填零
```

例如发送 CTS：

```
30 08 01 00 00 00 00 00
```

表示：

```
继续发送；
每发 8 个 CF 后暂停并等待下一次 FC；
两个 CF 的发送间隔至少为 1 ms。
```

若 FC 自身无法发送：

```
IsoTp_SetError(tp, ISO_TP_ERROR_CAN_TX);
```

因为 ECU 若没有成功发出 CTS，就不能继续假设 Tester 会发送 CF。

------

# 11. Single Frame：`IsoTp_HandleSingleFrame()`

见 [第 117 行 (line 117)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:117)。

关键代码：

```
size_t length = (size_t)(data[0] & 0x0FU);
```

ISO-TP SF 的低 4 bit 是 UDS payload 长度。

例如：

```
02 10 02 00 00 00 00 00
```

其中：

```
0x02：SF，长度为 2
0x10 0x02：UDS DiagnosticSessionControl ProgrammingSession
```

检查：

```
if ((length == 0U) || (length > 7U) || tp->rx_complete)
```

分别防止：

- 长度为 0：本工程不接受空 UDS 报文；
- 长度大于 7：SF 不可能装下；
- `rx_complete=true`：上一条完整请求尚未被第三方取走，不能覆盖。

合法时：

```
memcpy(tp->rx_buffer, &data[1], length);
tp->rx_size = length;
tp->rx_offset = length;
tp->rx_in_progress = false;
tp->rx_complete = true;
```

<span style="color:#FF3333;">意思是</span>：

1. 从 `data[1]` 起复制真正 UDS 内容；
2. 记录总长度和当前偏移；
3. 确认不处于多帧接收；
4. 通知上层“完整请求已到达”。

------

# 12. First Frame：`IsoTp_HandleFirstFrame()`

见 [第 148 行 (line 148)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:148)。

## 12.1 解析 12 bit 总长度

```
size_t total =
    ((size_t)(data[0] & 0x0FU) << 8U) |
    (size_t)data[1];
```

例如：

```
10 14 ...
```

表示：

```
PCI 类型：FF
长度：0x014 = 20 字节
```

- `data[0] & 0x0F` 取高 4 位长度；
- 左移 8 位；
- 与 `data[1]` 合并。

## 12.2 长度检查

```
if ((total <= 7U) ||
    (total > ISO_TP_MAX_PAYLOAD) ||
    tp->rx_complete)
```

- `total <= 7`：本应使用 SF；
- `total > 256`：超过静态接收容量；
- `rx_complete`：不能覆盖尚未交付的上一条请求。

异常时：

```
(void)IsoTp_SendFlowControl(tp, ISO_TP_FC_OVERFLOW);
```

先尽量告诉 Tester“本 ECU 没有足够接收能力”，再停止当前事务。

## 12.3 合法 FF 的状态初始化

```
memcpy(tp->rx_buffer, &data[2], 6U);
```

FF 的前两个字节是 PCI 和总长度，因此固定携带前 6 个 UDS payload 字节。

```
tp->rx_size = total;
tp->rx_offset = 6U;
tp->rx_next_sn = 1U;
tp->rx_block_count = 0U;
tp->rx_deadline_ms = now + ISO_TP_N_CR_MS;
tp->rx_in_progress = true;
```

逐项含义：

- `rx_size`：完整目标长度；
- `rx_offset=6`：已有 6 字节写入缓冲；
- `rx_next_sn=1`：第一条 CF 必须带 SN=1；
- `rx_block_count=0`：新 Block 从 0 开始计数；
- `rx_deadline_ms`：启动 N_Cr，等待第一条 CF；
- `rx_in_progress=true`：进入多帧接收状态。

最后发送 FC-CTS，让 Tester 继续发送 CF。

------

# 13. Consecutive Frame：`IsoTp_HandleConsecutiveFrame()`

见 [第 188 行 (line 188)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:188)。

这是接收多帧时最关键的函数。

## 13.1 取得当前 SN

```
uint8_t sn = data[0] & 0x0FU;
```

CF 的低 4 bit 是 Sequence Number。

例如：

```
21 xx xx xx xx xx xx xx
```

表示 CF，SN=1。

## 13.2 接收上下文校验

```
if ((!tp->rx_in_progress) ||
    (sn != tp->rx_next_sn) ||
    (tp->rx_offset > tp->rx_size) ||
    (tp->rx_size > ISO_TP_MAX_PAYLOAD))
```

逐项解释：

- `!rx_in_progress`：没有 FF 却收到 CF，是非法顺序；
- `sn != rx_next_sn`：漏帧、重复帧或乱序；
- `rx_offset > rx_size`：内部状态已矛盾；
- `rx_size > 256`：防御性容量检查。

任一失败时：

```
IsoTp_SetError(tp, ISO_TP_ERROR_SEQUENCE);
```

停止本次通信，避免继续拼接错误数据。

## 13.3 计算实际复制长度

```
remaining = tp->rx_size - tp->rx_offset;
chunk = (remaining < 7U) ? remaining : 7U;
```

普通 CF 最多承载 7 字节；但最后一帧往往只需要其中一部分字节。

例如完整报文还剩 3 字节：

```
chunk = 3
```

虽然 CAN 帧仍有 8 字节，后 4 个填充字节不属于 UDS payload，不能复制。

## 13.4 数据追加与 SN 推进

```
memcpy(&tp->rx_buffer[tp->rx_offset], &data[1], chunk);
tp->rx_offset += chunk;
tp->rx_next_sn = (uint8_t)((tp->rx_next_sn + 1U) & 0x0FU);
```

- `&rx_buffer[rx_offset]`：把数据接在已有数据后；
- `rx_offset += chunk`：推进已收长度；
- `& 0x0F`：让 SN 从 `0xF` 自动回绕到 `0x0`。

随后刷新超时：

```
tp->rx_deadline_ms = now + ISO_TP_N_CR_MS;
```

只要成功收到一个合法 CF，就重新开始等待下一 CF 的 1000 ms。

## 13.5 收齐或再次流控

```
if (tp->rx_offset == tp->rx_size)
{
    tp->rx_in_progress = false;
    tp->rx_complete = true;
}
else if (tp->rx_block_count >= ISO_TP_BLOCK_SIZE)
{
    tp->rx_block_count = 0U;
    (void)IsoTp_SendFlowControl(tp, ISO_TP_FC_CTS);
}
```

两种结果：

1. 收齐：结束多帧接收，等待 `IsoTp_Recv()` 交付 UDS 核心；
2. 未收齐但已收 8 个 CF：再次发送 FC-CTS，允许 Tester 发送下一 Block。

------

# 14. STmin 解码：`IsoTp_DecodeStmin()`

见 [第 239 行 (line 239)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:239)。

| 编码范围    | ISO-TP 含义   | 项目处理            |
| ----------- | ------------- | ------------------- |
| `0x00~0x7F` | 0~127 ms      | 原样返回            |
| `0xF1~0xF9` | 100~900 μs    | 统一保守映射为 1 ms |
| 其它值      | 保留/非法编码 | 返回 `0xFF`         |

之所以微秒值统一取 1 ms，是因为当前主循环的调度精度是毫秒；若硬要按 100 μs 调度，反而会违反实际执行能力。

------

# 15. 接收 Tester 的 FC：`IsoTp_HandleFlowControl()`

见 [第 268 行 (line 268)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:268)。

该函数只服务于“ECU 正在发送多帧响应”的方向。

```
if ((!tp->tx_in_progress) || (!tp->tx_wait_fc))
```

如果 ECU 当前没有多帧响应，或根本不在等待 FC，却收到 FC，说明 Tester 发来不符合状态机上下文的帧，记录协议错误。

## FC=WAIT

```
if (status == ISO_TP_FC_WAIT)
{
    tp->tx_wait_count++;
```

Tester 表示“暂时接收不过来，请继续等”。

```
if (tp->tx_wait_count > ISO_TP_MAX_WAIT_FRAMES)
```

本工程最多允许 3 次 WAIT，防止 Tester 无限拖住 ECU 发送缓冲。

未超过次数时：

```
tp->tx_deadline_ms = now + ISO_TP_N_BS_MS;
```

重新等待 1000 ms。

## FC=CTS

```
stmin = IsoTp_DecodeStmin(data[2]);
tp->tx_block_size = data[1];
tp->tx_block_count = 0U;
tp->tx_stmin_ms = stmin;
tp->tx_wait_fc = false;
tp->tx_next_cf_ms = now + stmin;
```

Tester 的 FC 给出了：

- `data[1]`：BlockSize；
- `data[2]`：STmin。

之后 ECU 可以发送 CF，但第一条 CF 也必须等到 `now + stmin`。

## FC=Overflow 或非法值

```
if (status != ISO_TP_FC_CTS)
{
    IsoTp_SetError(tp, ISO_TP_ERROR_FLOW_STATUS);
}
```

Overflow 表示 Tester 无法接收当前多帧响应，ECU 必须终止发送。

------

# 16. 接收总入口：`IsoTp_ProcessIncoming()`

见 [第 324 行 (line 324)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:324)。

```
while (CanIf_Receive(&frame))
```

说明它一次轮询会取尽当前软件队列，而不是每轮只处理一帧。这样可以降低 Tester 连续发 CF 时的软件积压概率。

```
tp->activity = true;
```

一旦取到目标诊断帧，就记录诊断活动。之后：

```
IsoTpStm32Fdcan_TakeActivity()
  ↓
BootManager_RequestStay(BOOT_REASON_DIAGNOSTIC)
```

用于入口窗口内阻止跳转 APP。

帧格式检查：

```
if ((frame.id != CAN_IF_REQUEST_ID) ||
    (frame.length != CAN_IF_FRAME_DATA_SIZE))
```

虽然 CANIF ISR 已经过滤 `0x7E0` 和 DLC=8，这里仍二次检查。这是防御性边界：CANIF 配置被改动或测试桩注入异常数据时，ISO-TP 不会盲目信任。

PCI 分派：

```
pci = frame.data[0] & ISO_TP_PCI_TYPE_MASK;
```

| PCI 高 4 bit | 调用函数                         |
| ------------ | -------------------------------- |
| `0x0`        | `IsoTp_HandleSingleFrame()`      |
| `0x1`        | `IsoTp_HandleFirstFrame()`       |
| `0x2`        | `IsoTp_HandleConsecutiveFrame()` |
| `0x3`        | `IsoTp_HandleFlowControl()`      |
| 其它         | `IsoTp_SetError(PROTOCOL)`       |

------

# 17. 多帧发送推进：`IsoTp_ProcessTransmit()`

见 [第 376 行 (line 376)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:376)。

执行顺序很重要：

```
是否有发送事务
  ↓
是否等待 FC
  ↓
是否 N_Bs 超时
  ↓
是否已达到 STmin
  ↓
是否数据边界合法
  ↓
组 CF 并发送
  ↓
更新 offset / SN / BlockCount
  ↓
发送完成，或等待下一块 FC
```

关键判断：

```
if (!tp->tx_in_progress)
{
    return;
}
```

没有多帧响应时，不做任何事。

```
if (tp->tx_wait_fc)
{
    if (IsoTp_TimeExpired(now, tp->tx_deadline_ms))
    {
        IsoTp_SetError(tp, ISO_TP_ERROR_TIMEOUT);
    }
    return;
}
```

等待 FC 时绝不能擅自发送 CF；只检查 N_Bs 超时。

```
if (!IsoTp_TimeExpired(now, tp->tx_next_cf_ms))
{
    return;
}
```

STmin 尚未满足，下一 CF 不发送。

CF 构造：

```
frame[0] = ISO_TP_PCI_CF | tp->tx_next_sn;
memcpy(&frame[1], &tp->tx_buffer[tp->tx_offset], chunk);
```

随后：

```
tp->tx_offset += chunk;
tp->tx_next_sn = (tp->tx_next_sn + 1U) & 0x0FU;
tp->tx_block_count++;
tp->tx_next_cf_ms = now + tp->tx_stmin_ms;
```

发送后推进数据偏移、SN、块计数与下一帧最早时间。

最后：

```
if (tp->tx_offset == tp->tx_size)
{
    tp->tx_in_progress = false;
}
else if ((tp->tx_block_size != 0U) &&
         (tp->tx_block_count >= tp->tx_block_size))
{
    tp->tx_wait_fc = true;
    tp->tx_deadline_ms = now + ISO_TP_N_BS_MS;
}
```

- 数据全部发出：发送事务结束；
- 若未完成且 Tester 指定了非零 BS：暂停，重新等 FC；
- `BS=0`：Tester 允许 ECU 不限块连续发送，但仍必须满足 STmin。

------

# 18. 第三方发送回调：`IsoTp_Send()`

见 [第 452 行 (line 452)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:452)。

这是“完整 UDS 响应进入 ISO-TP”的入口。

## 18.1 从接口指针恢复完整对象

```
iso14229_stm32_fdcan_t *tp =
    (iso14229_stm32_fdcan_t *)handle;
```

因为 `base` 是首成员，`handle` 的地址就是完整对象地址。

```
(void)info;
```

当前项目采用固定 `0x7E0/0x7E8` 物理寻址，不使用第三方传入的动态地址信息。

## 18.2 参数和占用检查

```
if ((tp == NULL) ||
    (buffer == NULL) ||
    (length == 0U) ||
    (length > ISO_TP_MAX_PAYLOAD) ||
    tp->tx_in_progress)
{
    return -1;
}
```

这五个条件分别防止：

- 无效 transport；
- 无响应数据；
- 空 UDS 响应；
- 超过 256 字节；
- 上一条多帧响应尚未完成时覆盖 `tx_buffer`。

## 18.3 单帧响应

```
if (length <= 7U)
{
    frame[0] = (uint8_t)length;
    memcpy(&frame[1], buffer, length);
    return IsoTp_SendCan(frame) ? (ssize_t)length : -1;
}
```

例如 UDS 响应：

```
50 02 00 32 01 F4
```

会封装为：

```
06 50 02 00 32 01 F4 00
```

注意：当前 SF 发送失败时直接返回 `-1`，没有调用 `IsoTp_SetError()`；而多帧 FF 发送失败会记录 `ISO_TP_ERROR_CAN_TX`。这是当前代码的行为差异。

## 18.4 多帧响应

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

逐句含义：

- 先复制完整 UDS 响应到静态发送缓冲；
- FF 会带走前 6 个 UDS 字节，所以 `tx_offset=6`；
- 第一条 CF 的 SN 必须从 1 开始；
- 清除 WAIT 次数；
- 标记发送已开始；
- 标记必须等待 Tester FC；
- 从当前时刻启动 N_Bs。

FF 构造：

```
frame[0] = ISO_TP_PCI_FF | ((length >> 8U) & 0x0FU);
frame[1] = (uint8_t)length;
memcpy(&frame[2], buffer, 6U);
```

这正是 ISO-TP 的 12 bit FF 长度编码。

发送 FF 成功后，函数立刻返回完整 UDS 长度；但这不代表所有 CF 都发完，后续由 `IsoTp_Poll()` 推进。

------

# 19. 第三方接收回调：`IsoTp_Recv()`

见 [第 508 行 (line 508)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:508)。

```
if ((tp == NULL) || (buffer == NULL) || (!tp->rx_complete))
{
    return 0;
}
```

返回 0 的意思是“当前没有一条完整 UDS 请求可取”，不是传输失败。

长度检查：

```
if (length > buffer_size)
{
    tp->rx_complete = false;
    IsoTp_SetError(tp, ISO_TP_ERROR_OVERFLOW);
    return -1;
}
```

第三方给的接收缓冲不足时，当前实现会丢弃这条已完成报文，而不会无限重复返回同一条无法容纳的数据。

交付数据：

```
memcpy(buffer, tp->rx_buffer, length);
tp->rx_complete = false;
tp->rx_size = 0U;
tp->rx_offset = 0U;
```

含义：

1. 把完整 UDS 请求交给第三方；
2. 清除完成标志；
3. 清空接收长度与偏移；
4. 允许下一条请求开始。

最后填写固定物理寻址信息：

```
info->A_Mtype = UDS_A_MTYPE_DIAG;
info->A_TA_Type = UDS_A_TA_TYPE_PHYSICAL;
info->A_SA = CAN_IF_REQUEST_ID;
info->A_TA = CAN_IF_RESPONSE_ID;
```

当前项目不支持功能寻址、扩展寻址或动态地址映射，因此这些信息是固定值。

------

# 20. 总轮询函数：`IsoTp_Poll()`

见 [第 553 行 (line 553)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:553)。

```
IsoTp_ProcessIncoming(tp, now);
```

先处理当前所有接收 CAN 帧。这样 Tester FC 可以尽快解除 ECU 的发送等待状态。

```
if (tp->rx_in_progress &&
    IsoTp_TimeExpired(now, tp->rx_deadline_ms))
{
    IsoTp_SetError(tp, ISO_TP_ERROR_TIMEOUT);
}
```

若正在接收多帧请求、且 Tester 未按时发送下一 CF，则中止接收事务。

```
IsoTp_ProcessTransmit(tp, now);
```

最后推进发送方向。顺序上先收后发有利于及时处理 Tester FC。

状态组合：

```
if (tp->tx_in_progress)
    status |= UDS_TP_SEND_IN_PROGRESS;

if (tp->rx_complete)
    status |= UDS_TP_RECV_COMPLETE;

if (tp->last_error != ISO_TP_ERROR_NONE)
    status |= UDS_TP_ERR;
```

这使第三方库通过一个状态位图观察 transport：

| 状态位                    | 含义                  |
| ------------------------- | --------------------- |
| `UDS_TP_IDLE`             | 当前没有特别状态      |
| `UDS_TP_SEND_IN_PROGRESS` | 多帧响应尚未发完      |
| `UDS_TP_RECV_COMPLETE`    | 完整 UDS 请求已准备好 |
| `UDS_TP_ERR`              | 有记录的 ISO-TP 错误  |

------

# 21. 诊断活动接口：`IsoTpStm32Fdcan_TakeActivity()`

见 [第 632 行 (line 632)](/E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/Middleware/Port/Src/iso14229_stm32_fdcan.c:632)。

```
activity = transport->activity;
transport->activity = false;
return activity;
```

它实现的是“边沿消费”语义：

```
上次查询后是否收到过目标诊断帧？
```

不是持续电平语义。

调用链：

```
IsoTp_ProcessIncoming()
  └─ activity = true
       ↓
UdsRuntime_Task()
  └─ IsoTpStm32Fdcan_TakeActivity()
       ↓
BootManager_RequestStay(BOOT_REASON_DIAGNOSTIC)
```

这使 BootManager 不需要理解 SF、FF、CF 或具体 UDS SID；它只关心入口窗口内是否有 Tester 开始访问 ECU。

------

# 22. 适配层全部函数关系

```mermaid
flowchart TB
    INIT["IsoTpStm32Fdcan_Init"] --> BIND["base.send / recv / poll"]

    POLL["IsoTp_Poll"] --> IN["IsoTp_ProcessIncoming"]
    POLL --> TO["N_Cr 超时检查"]
    POLL --> OUT["IsoTp_ProcessTransmit"]

    IN --> RX["CanIf_Receive"]
    IN --> SF["HandleSingleFrame"]
    IN --> FF["HandleFirstFrame"]
    IN --> CF["HandleConsecutiveFrame"]
    IN --> FC["HandleFlowControl"]

    FF --> SEND_FC["IsoTp_SendFlowControl"]
    CF --> SEND_FC
    SEND_FC --> SEND_CAN["IsoTp_SendCan"]
    OUT --> SEND_CAN
    SEND_CAN --> CAN_TX["CanIf_Transmit"]

    UDS_SEND["UDSTpSend"] --> SEND["IsoTp_Send"]
    SEND --> SEND_CAN

    UDS_RECV["UDSTpRecv"] --> RECV["IsoTp_Recv"]
```

------

# 23. 学习时最该抓住的四个状态转换

```
1. 收到 SF
   空闲 → rx_complete

2. 收到 FF
   空闲 → rx_in_progress
   同时发送 FC-CTS

3. 收到最后一个正确 CF
   rx_in_progress → rx_complete

4. 上层发送长响应
   空闲 → tx_in_progress + tx_wait_fc
   收到 FC-CTS → 发送 CF
   最后一 CF 发出 → 空闲
```

如果你能独立解释这四个转换，以及以下两条路径，就已经掌握这个适配层的核心：

```
Tester FF → ECU FC-CTS → Tester CF → rx_complete → UDS Server

UDS Server 响应 → ECU FF → Tester FC-CTS → ECU CF → 发送结束
```

这个文件的真正核心不是某个单独函数，而是 `IsoTp_Poll()` 周期驱动的“双向状态机”：接收方向等待 CF，发送方向等待 FC，二者都通过同一个 `CanIf` 和同一个主循环推进。