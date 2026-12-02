

`UDSServerPoll()` 是 iso14229 的 UDS 服务器主调度函数。它本身不直接“刷写Flash”或“解析CAN帧”，而是在每次主循环中推进会话超时、延迟复位、ISO-TP收发、UDS服务处理和响应发送。

当前工程中，它由 `UdsRuntime_Task()` 周期调用：

```
UdsServer_Task();              // 项目自己的擦除、安全延时等后台任务
UDSServerPoll(&s_server);      // iso14229 的协议状态机
```

位置：[uds_runtime.c (line 80)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:80)、[iso14229.c (line 2457)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.c:2457)。

```mermaid
flowchart TD
    A["主循环 UdsRuntime_Task"] --> B["项目后台任务<br/>擦除 / 安全延时"]
    B --> C["UDSServerPoll"]
    C --> D["检查 S3 会话超时"]
    C --> E["检查延迟 ECU Reset"]
    C --> F["UDSTpPoll<br/>推进 ISO-TP"]
    C --> G{"当前请求是否未完成？"}
    G -->|"是"| H["处理 0x78 / P2 / P2*<br/>发送响应"]
    G -->|"否"| I["UDSTpRecv 取完整 UDS 请求"]
    I --> J["evaluateServiceResponse<br/>分派 SID 服务"]
    J --> K["保存响应事务<br/>等待发送"]
```



`UDSServerPoll()` 是 iso14229 的 UDS 服务器主调度函数。它本身不直接“刷写Flash”或“解析CAN帧”，而是在每次主循环中推进会话超时、延迟复位、ISO-TP收发、UDS服务处理和响应发送。

当前工程中，它由 `UdsRuntime_Task()` 周期调用：

```
UdsServer_Task();              // 项目自己的擦除、安全延时等后台任务
UDSServerPoll(&s_server);      // iso14229 的协议状态机
```

位置：[uds_runtime.c (line 80)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:80)、[iso14229.c (line 2457)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.c:2457)。

````
```mermaid
flowchart TD
    A["主循环 UdsRuntime_Task"] --> B["项目后台任务<br/>擦除 / 安全延时"]
    B --> C["UDSServerPoll"]
    C --> D["检查 S3 会话超时"]
    C --> E["检查延迟 ECU Reset"]
    C --> F["UDSTpPoll<br/>推进 ISO-TP"]
    C --> G{"当前请求是否未完成？"}
    G -->|"是"| H["处理 0x78 / P2 / P2*<br/>发送响应"]
    G -->|"否"| I["UDSTpRecv 取完整 UDS 请求"]
    I --> J["evaluateServiceResponse<br/>分派 SID 服务"]
    J --> K["保存响应事务<br/>等待发送"]
```
````

## 1. S3 会话超时检查

```
if (UDS_LEV_DS_DS != srv->sessionType &&
    UDSTimeAfter(UDSMillis(), srv->s3_session_timeout_timer)) {
    EmitEvent(srv, UDS_EVT_SessionTimeout, NULL);
}
```

它处理的是：当前不在默认会话时，是否已经超过 S3 时间。

为什么需要它：

- 刷写通常要求进入扩展会话或编程会话。
- 如果Tester断线、停止发送TesterPresent，ECU不能永久保持高权限会话。
- 超时后库只发送 `UDS_EVT_SessionTimeout` 事件；具体如何回到默认会话、重新锁定安全访问，由项目注册的事件回调处理。

这里使用 `UDSTimeAfter()` 而不是简单的 `now > deadline`，目的是支持32位毫秒计数回绕。

## 2. 延迟执行 ECU Reset

```
if (srv->ecuResetScheduled &&
    UDSTimeAfter(UDSMillis(), srv->ecuResetTimer)) {
    EmitEvent(srv, UDS_EVT_DoScheduledReset, &srv->ecuResetScheduled);
}
```

它处理的是：此前已经接受了 `0x11 ECUReset` 后，是否已经到达允许复位的时间点。

为什么不是收到 `0x11` 就立刻复位：

- Tester必须先收到肯定响应，例如 `02 51 01`。
- 若立即复位，CAN控制器可能还没有把响应真正发到总线。
- 因此服务层先安排“待复位事务”，`UDSServerPoll()` 到期后再发出复位事件。
- 在你的Bootloader中，项目层还会进一步确认发送缓冲区已经完成物理发送，再执行实际复位。这比单纯延时更可靠。

## 3. 推进 ISO-TP 传输层

```
UDSTpPoll(srv->tp);
```

UDS服务只处理完整的UDS PDU，例如：

```
10 02
27 01
34 00 44 08 02 00 00 00 00 00 10 00
```

但CAN总线上可能是：

```
CAN 帧 → ISO-TP SF / FF / CF / FC → 完整 UDS PDU
```

`UDSTpPoll()` 会调用你工程中的 STM32 FDCAN ISO-TP适配层，完成：

- 从CanIf环形队列取CAN帧；
- 解析SF、FF、CF、FC；
- 检查序号、长度、超时与流控；
- 完成多帧重组；
- 推进待发送响应的ISO-TP分帧。<span style="color:#FF0000;">(请求：Rx_Complete；发送：Progress置false，不执行Transmit发送任务)</span>

所以它必须在读新UDS请求之前执行：否则刚收到的CAN帧仍停留在ISO-TP层，UDS服务器拿不到完整请求。

## 4. 当前请求未完成时：处理 `0x78`、P2/P2* 与响应发送

```
if (srv->requestInProgress) {
    ...
}
```

`requestInProgress` 表示已经取到一条完整UDS请求，也已经执行或开始执行服务，但该事务还没有结束。

典型例子是：

```
Tester: 31 01 FF 00 ...     请求擦除
ECU:    7F 31 78            正在处理
ECU:    7F 31 78            仍在处理
ECU:    71 01 FF 00 ...     最终结果
```

### 4.1 重复评估异步服务

```
if (srv->RCRRP) {
    UDSErr_t response = evaluateServiceResponse(srv, r);
```

`RCRRP` 表示此前服务返回了 `0x78 ResponsePending`。

为什么要再次调用 `evaluateServiceResponse()`：

- 例如擦除Flash不是一次主循环就能完成。
- 你的 `UdsServer_Task()` 会在每次主循环先推进一个后台擦除步骤。
- 随后 `UDSServerPoll()` 再次调用服务处理函数，服务处理函数即可读取“擦除是否完成”。
- 若仍未完成，继续返回 `0x78`；若完成，则组装最终肯定响应或最终NRC。

这就是“异步业务任务 + UDS轮询状态机”的配合方式。

### 4.2 阻止新请求覆盖旧事务

```
if (UDS_NRC_RequestCorrectlyReceived_ResponsePending == response) {
    srv->notReadyToReceive = true;
}
```

当服务持续返回 `0x78` 时，服务器进入“不接收新请求”的状态。

原因是：

- 当前请求还没有完成；
- 新请求可能破坏正在进行的刷写、擦除或安全访问事务；
- ISO 14229 对 `0x78` 场景规定服务器可以暂时不处理新的请求。

注意：这不会停止ISO-TP本身的 `poll`；它只是暂时不调用 `UDSTpRecv()` 把完整新PDU交给UDS服务层。

### 4.3 按P2或P2*发送响应

```
if (UDSTimeAfter(UDSMillis(), srv->p2_timer)) {
    if (r->send_len) {
        ret = UDSTpSend(srv->tp, r->send_buf, r->send_len, NULL);
    }
```

这里真正调用传输层发送响应。

- 普通肯定响应、普通否定响应：按 `P2` 节奏发送。
- 连续的 `0x78`：按 `0.3 × P2*` 作为最小间隔发送，避免不停重复发送 `0x78`。
- `send_len == 0`：表示该请求的响应被抑制，例如带“Suppress Positive Response”位的合法请求，或功能寻址下某些规定应静默的NRC。

正常最终响应发送后：

```
srv->requestInProgress = false;
```

服务器回到可接收下一条请求的空闲状态。

## 5. 空闲时接收新请求并分派服务

```
ssize_t len = UDSTpRecv(srv->tp, r->recv_buf,
                        sizeof(r->recv_buf), &r->info);
```

只有当前没有未完成请求时，服务器才从ISO-TP层取得完整UDS报文。

返回值含义：

| 返回值 | 含义            | 后续动作       |
| ------ | --------------- | -------------- |
| `< 0`  | 传输层错误      | 记录日志并返回 |
| `0`    | 尚无完整UDS请求 | 本轮结束       |
| `> 0`  | 收到完整UDS PDU | 进入服务分派   |

收到完整请求后：

```
UDSErr_t response = evaluateServiceResponse(srv, r);
srv->requestInProgress = true;
```

`evaluateServiceResponse()` 是“服务分派器”，位置在 [iso14229.c (line 2301)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.c:2301)。它主要做：

1. 从 `recv_buf[0]` 取得SID；
2. 检查带子功能服务的最小长度；
3. 分派到 `0x10`、`0x27`、`0x31`、`0x34`、`0x36`、`0x37` 等具体服务；
4. 由具体服务或项目事件回调填充 `send_buf` 与 `send_len`；
5. 对功能寻址、抑制肯定响应位等情况决定是否不发送响应；
6. 若业务尚未完成，返回 `0x78` 并置位 `RCRRP`。

请求与响应上下文保存在 `srv->r` 中：

```
recv_buf / recv_len  ：当前完整请求
send_buf / send_len  ：待发送响应
info                 ：物理寻址或功能寻址信息
```

结构定义在 [iso14229.h (line 856)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/ThirdParty/iso14229/iso14229.h:856)。

## 一句话理解

`UDSServerPoll()` 相当于UDS服务器的“事件循环”：

> 每次主循环只推进一点点协议工作：先处理超时和复位，再推进ISO-TP，然后发送旧请求的响应或接收并处理一条新请求。

它不应阻塞。因为一旦它在Flash擦除、等待CAN或等待Tester时卡住，看门狗、ISO-TP超时、CAN接收和BootManager都可能得不到运行机会。