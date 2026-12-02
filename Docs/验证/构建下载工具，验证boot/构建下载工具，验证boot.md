# 历史构建方案（正文保留）

> 2026-09-12状态说明：本文是实施前方案，正文中的“没有PC刷写器”、目录名、依赖/命令建议及旧行号不代表本轮实际结果。请以[00_阅读入口与阶段安排](00_阅读入口与阶段安排.md)及01～04分阶段实现说明为当前入口。实际工具集中在Tools/uds_flasher，采用Python标准库和原厂legacy ControlCAN；软件模型已验证，真实台架仍待执行。历史正文未删除，便于对照为什么调整实现。

可以。下一阶段应先把“Boot 上电后 CAN 刷写”做成一个可重复、可抓包、可单步调试的闭环；**先不改 Boot 刷写算法，也暂不接入 APP DCM。**

当前工程已有 Boot 侧的完整刷写服务，但没有 PC 端 CAN 刷写器。现有 [image_crc.py (line 1)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/Tools/image_crc/image_crc.py:1) 只计算 CRC，不连接 CAN；阶段 7 的测试也是 Flash/CAN 模型，不是实板刷写。见 [test_stage7_cycle.c (line 3)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/Tests/host/test_stage7_cycle.c:3)。

## 总目标与边界

本轮完成后，你应能：

```
PC 刷写工具 + USB-CAN
    ↓
ECU 上电或复位
    ↓
Boot 在1秒窗口内收到 UDS
    ↓
CAN / ISO-TP / UDS / Flash
    ↓
新 AppDemo 写入、CRC 校验、最终提交
    ↓
0x11复位
    ↓
Boot 校验新 APP 并跳转
```

本轮明确不做：

- 不修改 Boot 的 `0x31/0x34/0x36/0x37` 核心逻辑；
- 不让 APP 自己擦写 Flash；
- 不实现完整 APP DCM；
- 不做量产 GUI、签名、OTA、断点续传或 A/B 分区。

Boot 目前已定义的标准刷写次序就是 `0x10 → 0x27 → 0x31 → 0x34 → 0x36 → 0x37 → 0x11`，见 [README.md (line 524)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/README.md:524)。

## PC 刷写工具应如何构建

建议创建一个“台架验证刷写器”，而非立刻做量产工具：

```
H743_UDS_Bootloader/
└─ Tools/
   └─ uds_flasher/
      ├─ cli.py              # 命令行：probe / flash / erase / recover
      ├─ target_contract.py  # 读取或核对0x7E0、0x7E8、0x08020000等合同
      ├─ can_link.py         # USB-CAN硬件适配
      ├─ isotp_link.py       # ISO-TP收发和流控
      ├─ uds_client.py       # 请求、响应、NRC 0x78等待
      ├─ security.py         # 当前开发级Seed/Key算法
      ├─ image.py            # .bin读取、长度、CRC32
      ├─ flash_flow.py       # 0x10/27/31/34/36/37/11状态机
      ├─ trace.py            # 时间戳报文日志与刷写报告
      └─ tests/              # 不接硬件的协议字节和镜像单元测试
```

推荐分层：

| 层         | 工具职责                       | 不应承担            |
| ---------- | ------------------------------ | ------------------- |
| USB-CAN    | 500 kbit/s、收发 `0x7E0/0x7E8` | 不解析 UDS          |
| ISO-TP     | SF/FF/CF/FC、多帧、超时        | 不擦写镜像          |
| UDS Client | 请求、肯定响应、NRC、P2/P2*    | 不关心 USB-CAN 品牌 |
| Flash Flow | 固定的刷写服务顺序和重试规则   | 不自己拼 CAN 帧     |
| Image      | `.bin`、长度、CRC32、地址      | 不连接 ECU          |
| Trace      | 每条 CAN/UDS 报文、时间、结果  | 不修改刷写决策      |

最小实现建议使用：

- `python-can`：隔离 PEAK、Vector、Kvaser、CANable/SLCAN 等 USB-CAN 硬件差异；
- `can-isotp`：处理 ISO-TP 分帧、流控与 N_Bs/N_Cr；
- 自己实现很薄的 UDS 请求层，而不把关键刷写过程隐藏到大型库中。

这样你能逐条看到 `0x10、0x27、0x31、0x34、0x36、0x37、0x11` 如何触发 MCU 内的函数，也便于与你的工程源码一一对应。`python-can` 支持多个 Windows CAN 硬件后端；`can-isotp` 可与它组合，并负责 ISO-TP 时序。[python-can 硬件接口文档](https://python-can.readthedocs.io/en/main/interfaces.html)、[can-isotp v2 文档](https://can-isotp.readthedocs.io/en/latest/)

工具的核心命令应保持简单：

```
probe   ：复位后进入Boot并读取DID，确认总线与UDS链
flash   ：执行完整安全刷写
erase   ：仅用于故障恢复验证，默认需要显式确认
recover ：APP无效后重新发送正确镜像
trace   ：只抓取并保存CAN报文，不写Flash
```

`flash` 不应依赖人工判断“现在能不能发下一包”；它必须根据 ECU 响应自动推进：

```
0x50 02    → 允许进入下一步
0x67 xx    → 已解锁
0x7F 31 78 → 擦除仍在进行，等待最终0x71
0x74 xx    → 读取ECU给出的最大0x36长度
0x76 BSC   → 发送下一块
0x77 CRC   → 比较ECU CRC与PC CRC
0x51 01    → 等待复位与新APP启动
```

其中 `0x34` 成功后，当前 Boot 会公布最大完整 `0x36` 报文长度为 256 字节，工具必须以 ECU 的 `0x74` 响应为准，而不是写死块大小。见 [uds_server.c (line 655)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_server.c:655)。

## 分阶段执行步骤

| 阶段                | 预计时间 | 工作内容                                       | 阅读/操作对象                                       | 关键问题                                | 完成标准                                                     |
| ------------------- | -------- | ---------------------------------------------- | --------------------------------------------------- | --------------------------------------- | ------------------------------------------------------------ |
| 8.0 台架基线        | 0.5 天   | 固定硬件、镜像、CAN 参数，不修改 Boot          | README、`.ioc`、Boot/AppDemo `.bin`                 | CAN A 还是 B？终端是否恰好 120 Ω？      | 确认 CAN A=`FDCAN1`、500 kbit/s、`0x7E0/0x7E8`；保存 Boot Hash |
| 8.1 工具骨架        | 0.5–1 天 | 建立 CLI、镜像读取、CRC、日志与无硬件单元测试  | `Tools/image_crc`、`Shared/boot_contract.h`         | PC 的 CRC 是否与 MCU 一致？             | `.bin` 长度、地址、CRC 和 `0x37` 大端参数均正确              |
| 8.2 CAN/ISO-TP 接入 | 1 天     | 接入实际 USB-CAN；只做抓包与单帧诊断           | `can_if.c`、ISO-TP Port                             | PC 是否能收发 `0x7E0/0x7E8`？           | 抓到 Boot 对 `0x10 02` 的 `0x50 02` 响应                     |
| 8.3 UDS 冒烟验证    | 0.5 天   | `0x10`、`0x22`、`0x27`、`0x3E`，不擦 Flash     | `uds_server.c`                                      | 状态、Seed/Key、S3 是否符合设计？       | 能读状态 DID、正确解锁、错误 Key 得到正确 NRC                |
| 8.4 首次完整刷写    | 1 天     | 擦除、下载、传输、CRC、复位、跳转              | `update_manager.c`、`flash_if.c`、`image_manager.c` | 新 APP 是否只在 `0x37` 后成为有效镜像？ | 新 AppDemo 启动；PC/ECU CRC 一致；Boot 区 Hash 不变          |
| 8.5 单步调试验证    | 1 天     | USB-CAN 发报文，ST-LINK 单步看代码与状态变化   | Boot Debug 工程                                     | 每个 UDS 请求进入哪个函数？             | 保存断点记录、变量快照、CAN 日志                             |
| 8.6 失败恢复验证    | 1–2 天   | 多个中断点复位，再以正确镜像恢复               | 更新状态机与启动状态机                              | 损坏 APP 会不会被跳转？                 | 任一中断点都留在 Boot；正确重刷后恢复                        |
| 9.0 APP 转交 Boot   | 后续     | APP DCM 触发 `AppBoot_Begin()`，肯定响应后复位 | AppDemo/App 实际 DCM                                | 如何完成安全停机与 Tx Complete？        | 运行中 APP 可受 Tester 命令安全进入 Boot                     |

### 阶段 8.0：台架基线

接线和条件：

```
PC USB-CAN ── CANH/CANL ── ECU CAN A
                         └─ PA11/PA12 → FDCAN1
```

当前基础链路使用 CAN A：

- CAN A：PA11/PA12，FDCAN1；
- Classical CAN，500 kbit/s；
- Tester 请求 ID：`0x7E0`；
- ECU 响应 ID：`0x7E8`；
- 不额外并联终端电阻，除非确认当前总线两端不构成约 120 Ω。

先用 ST-LINK 直接下载 Boot 与一个已知有效的 AppDemo，用于建立“正常 APP 可启动”的对照组。然后记录：

- Boot `.bin` 的 SHA-256；
- AppDemo `.bin` 的 SHA-256、文件长度、CRC32；
- 目标板当前 Boot 区读回 Hash；
- USB-CAN 的收发日志。

当前 README 已明确：真实 CAN、真实 Flash、真实 APP 跳转尚未验收；并且现有环境没有识别到可下载的 ST-LINK。必须先恢复 SWD/下载能力，才能开始实板验证。见 [README.md (line 12)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/README.md:12)。

### 阶段 8.1：镜像和刷写工具的离线自测

工具读取的必须是 **AppDemo 的原始 `.bin`**，其首字节应对应 APP 向量表，下载地址固定为：

```
下载地址：0x08020000
下载长度：.bin 实际字节数
CRC范围：.bin 的实际字节数，不包含补齐的Flash尾字节
0x37参数：CRC32 的4字节大端序
```

当前 MCU 端只允许从 APP 基地址开始、长度至少一个 32 字节 Flash Word、且不超过 APP 分区的完整顺序下载。见 [update_manager.c (line 231)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/update_manager.c:231)。

这一阶段先对工具做四项测试：

1. `123456789` 的 CRC 为 `0xCBF43926`；
2. 已知 AppDemo `.bin` 的 CRC 与现有 `image_crc.py` 相同；
3. 非 `0x08020000` 地址被工具自身拒绝；
4. 空镜像、少于 32 字节的镜像、超出 APP 区的镜像被工具拒绝。

### 阶段 8.2：先验证“上电留在 Boot”，不写 Flash

工具运行方式应是：

```
工具先打开 USB-CAN、启动接收线程
    ↓
提示：请按下 ECU Reset 或重新上电
    ↓
工具重复发送 0x10 02，直到收到 0x50 02 或超时
```

ECU 收到目标诊断帧时，`UdsRuntime_Task()` 会调用：

```
BootManager_RequestStay(BOOT_REASON_DIAGNOSTIC);
```

因此不会在一秒窗口结束后跳 APP。见 [uds_runtime.c (line 84)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/uds_runtime.c:84)。

此阶段不要调用擦除服务。只验证：

```
0x10 02 → 0x50 02
0x22 DID → 可读Boot状态
0x27 Seed → 0x67 Seed
0x27 Key  → 0x67 Key
0x3E      → 会话维持
```

### 阶段 8.4：真实完整刷写

刷写工具的自动状态机应严格遵守：

````
```mermaid
flowchart TD
    A["打开USB-CAN并记录日志"] --> B["复位ECU，进入Boot"]
    B --> C["0x10 02"]
    C --> D["0x27 请求Seed/发送Key"]
    D --> E["0x31 01 FF00 擦除APP"]
    E --> F["等待0x78，直到0x71"]
    F --> G["0x34 地址0x08020000 + 文件长度"]
    G --> H["循环0x36：BSC + 数据"]
    H --> I["0x37 + PC CRC32"]
    I --> J{"0x77返回CRC匹配？"}
    J -->|否| K["失败，保留Boot并输出日志"]
    J -->|是| L["0x11 01"]
    L --> M["收到0x51 01后复位"]
    M --> N["Boot校验并跳转新APP"]
```
````

关键安全点：

- `0x31 FF00` 会先使旧 APP 和元数据无效；
- `0x36` 前 32 字节先暂存在 RAM，不能提前成为有效 APP；
- 只有 `0x37` CRC 通过后，才执行“写元数据，再写 APP 首块”的最终提交；
- 若中断，Boot 必须保留并等待下一次重刷。

这一逻辑已经在 [UpdateManager_Write (line 277)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/update_manager.c:277) 和 [UpdateManager_Finish (line 415)](E:/postgraduate/10_Bootloader/H743_UDS_Bootloader/H743_UDS_Boot/App/Src/update_manager.c:415) 中实现；本轮用工具和实板证明它，而不是重写它。

### 阶段 8.5：怎样单步看代码执行

可以。最佳方式是：

```
PC刷写工具：真实发送CAN报文
ST-LINK/CubeIDE：只观察和单步Boot代码
CAN分析仪/工具日志：记录真实总线时间线
```

建议断点顺序：

| 观察点     | 函数                                                    | 你应看到的现象                          |
| ---------- | ------------------------------------------------------- | --------------------------------------- |
| 启动决策   | `BootManager_Init()`                                    | 有效 APP 时状态进入入口窗口             |
| 收到第一帧 | `IsoTp_ProcessIncoming()`                               | 收到 `0x7E0`，诊断活动置位              |
| 锁定 Boot  | `BootManager_RequestStay()`                             | 状态变为 `BOOT_STATE_STAY_REQUESTED`    |
| 编程会话   | `UdsServer_OnSessionControl()`                          | `0x10 02` 切换到 Programming Session    |
| 解锁       | `UdsServer_OnSecuritySeed()` / `...OnSecurityKey()`     | Seed 与 Key 被解析和确认                |
| 擦除       | `UpdateManager_StartErase()` / `UpdateManager_Task()`   | 逐扇区擦除，不阻塞 UDS                  |
| 下载       | `UdsServer_OnRequestDownload()`                         | 地址、长度、最大块长度受检查            |
| 数据写入   | `UpdateManager_Write()`                                 | 首 32 字节保留在 RAM，其余写 Flash      |
| 最终提交   | `UpdateManager_Finish()` / `ImageManager_Commit()`      | CRC、元数据、首块按顺序提交             |
| 重启与跳转 | `UdsServer_ProcessReset()` / `BootJump_ToApplication()` | `0x51 01` 发完才复位；新 APP 校验后跳转 |

调试注意事项：

- 断在 `BootManager_Init()` 时，先单步通过初始化，再让 Boot 正常跑；不能一直停在断点等 CAN，否则 CPU 停止处理接收中断。
- 擦 Flash 时尽量设置断点后立即继续；不要在 Flash HAL 内长时间暂停。
- 复位后在 `BootManager_Init()` 重新命中断点，观察新镜像有效性。
- AppDemo 当前没有完整可视化业务输出；验证“已跳 APP”应先用 APP `main()` 断点确认，后续再增加不影响刷写边界的可观测心跳。

### 当前阶段的完成标准

本阶段不能仅以“代码已编译”结束。至少要取得：

- 完整 CAN 报文日志；
- Boot 与 AppDemo 的本轮 `.elf/.bin/.map`；
- 刷写前后 APP CRC；
- 刷写前后 Boot 区 Hash；
- `0x77` 返回 CRC 与 PC CRC 一致；
- `0x51 01` 先出现、随后才发生复位；
- 复位后在 AppDemo `main()` 命中断点；
- 至少一次“擦除后复位 → 留在 Boot → 正确镜像恢复”的记录。

在完成 8.0–8.6 前，不能声称真实刷写已验证通过。

开工前唯一需要确认的硬件信息是：你将使用哪一种 USB-CAN 适配器，以及当前是否已有可用的 ST-LINK/SWD 下载连接。这个选择会决定 `can_link.py` 的具体后端，但不会影响 UDS、ISO-TP、镜像或刷写状态机的设计。  
