# APP 最小诊断入口：函数说明与软件验收

## 1. 目标、合同与边界

运行中的 APP 接收物理寻址 `0x7E0` 上的 `0x10 02`，安全准备期间回复 `0x7F 10 78`，准备完成后回复 `0x50 02 00 32 01 F4`（P2=50 ms、P2*=5000 ms）。只有本次最终响应对应的 FDCAN Tx Buffer 已成功发送，APP 才通过共享 BootRequest 请求软件复位。复位后 Boot 消费一次性请求并留守；PC 必须重新建立编程会话并核对 Boot 专属 F180 身份，才能继续解锁或擦除。

这个交接合同沿用阶段 4 的“APP 发最终肯定响应”。AUTOSAR DCM 还规定了 APP 发 `0x78`、Boot 发最终响应的配置路径；若以后采用该路径，需要同步修改 Boot 的跨复位待答事务和 PC 客户端。本文件不把当前实现称作完整 AUTOSAR DCM。参考：[AUTOSAR CP Diagnostic Communication Manager](https://www.autosar.org/fileadmin/standards/R24-11/CP/AUTOSAR_CP_SWS_DiagnosticCommunicationManager.pdf)。

第二步的 APP 入口仅支持 Classical CAN、11 位物理 ID、ISO-TP 单帧 `0x10 02`；它不处理多帧 UDS 请求，不提供 `0x27/0x31/0x34/0x36/0x37` 刷写服务。后续真实 ECU APP 可以用完整 DCM/ISO-TP 替换本入口，但须保持下面的安全交接合同。AppDemo 目前没有执行器、电压或 NVM 业务驱动，因此三个条件输入默认 `false`；真实 APP 必须以实际驱动完成信号更新，不能将它们永久设为 `true`。

当前 AppDemo 只配置 FDCAN1/CAN A（PA11/PA12）；若 Boot 使用 CAN B 构建，运行中 APP 的这个入口不能通过 CAN B 被触发。量产 ECU 还应把进入编程的授权或维护模式纳入 `g_app_demo_upgrade_allowed` 的来源；Boot 的 `0x27` 只保护后续刷写服务，不能替代 APP 对停机请求的准入控制。

## 2. 静态结构

```text
H743_UDS_AppDemo/Core/
├─ Src/main.c                 初始化与主循环调度
├─ Src/app_diag_entry.c       物理请求过滤、最小 UDS、响应及 Tx 确认
├─ Src/app_boot_control.c     安全准备、BootRequest、超时及复位
└─ Src/boot_request.c         共享 RAM 写入、CRC、Cache 维护
Shared/Inc/boot_contract.h    Boot/APP 地址与原因码合同
H743_UDS_Boot/Core/Src/boot_manager.c  复位后一次性消费请求
Tools/uds_flasher/uds_flasher.py         Boot 身份重新发现
Tests/app_diag_host/          APP 诊断入口的主机桩验证
```

CubeMX 生成的 `fdcan.c` 只配置外设，不承担过滤、启动或诊断服务。APP 入口使用 FDCAN FIFO 主循环轮询；ISR 不执行协议解析。Boot 与 APP 分别链接，BootRequest 位于双方合同约定的 `0x24000000`、64 字节 `NOLOAD` RAM；它不是 Flash 镜像的一部分。

## 3. 运行时主路径

```mermaid
sequenceDiagram
    participant T as Tester
    participant D as APP诊断入口
    participant A as AppBoot
    participant R as 共享BootRequest
    participant B as BootManager
    T->>D: 0x10 02
    D->>A: Begin(DIAGNOSTIC,true)
    D-->>T: 0x7F 10 78
    loop 安全准备仍在进行
        D-->>T: 必要时续发0x78
    end
    D-->>T: 0x50 02 + P2/P2*
    D->>D: 本次Tx Buffer完成且未bus-off
    D->>A: ConfirmResponse(token)
    A->>A: 复核条件
    A->>R: 写入请求并清理Cache
    A->>A: 系统复位
    B->>R: 校验、消费、清除
    T->>B: 重新发0x10 02并读取F180
```

`0x78` 是正在处理的响应，不能当作最终成功。`0x50 02` 是 APP 交接响应，也不能当作 Boot 身份；PC 读取 F180 成功前不得执行擦除。硬件 Tx 完成只证明总线上成功发送，不证明 Tester 应用已处理该帧。

## 4. 函数与连接关系

| 函数 | 职责与关键顺序 | 上下游 |
|---|---|---|
| `AppDiag_Init()` | 清状态、配置精确过滤与全局拒绝、启动 FDCAN；失败时不开入口 | `main()` → HAL FDCAN |
| `AppDiag_HandleFrame()` | 校验 CAN 与单帧格式、只接收 `0x10 02`、建立令牌事务、立即回复 `0x78` | `AppDiag_Task()` → `AppBoot_Begin()` |
| `AppDiag_Send()` | 构造零填充单帧，入 Tx FIFO 并可返回本次 Buffer 位掩码 | 诊断入口 → HAL FDCAN |
| `AppDiag_CanOperate()` | 读取 bus-off 状态；发送和最终 Tx 确认都依赖它 | 诊断入口 → HAL FDCAN |
| `AppDiag_Task()` | 接收预算内请求、续发 `0x78`、发送最终响应、检查 `TXBRP/TXBTO`，回传令牌 | `main()` → `AppBoot_ConfirmResponse()` |
| `AppBoot_Cancel()` | 当首个 `0x78` 不能入队时撤销事务、清除 BootRequest 与旧确认 | `AppDiag_HandleFrame()` → `BootRequest_Clear()` |
| `AppBoot_Task()` | 等待真实许可、输出和 NVM 条件；收到匹配确认后复核，紧接复位前写 BootRequest | `main()` → BootRequest/系统复位 |
| `claim_boot()` | 每次会话响应后读 Boot F180；入口总时限约束单次请求；身份错误立即停止 | PC 工具 → `UdsClient.enter/identify` |

新 C 函数均按 `Docs/函数注释规范.md` 写了 `@brief`、`@Pro`、编号步骤、参数及返回说明。历史用户手写 `@Pro` 保持原文；`AppBoot_RequestBootloader()` 旧返回描述与现实现不一致，已用追加的 `@note` 明确“排入后立即返回”。

## 5. 失败路径及限制

| 事件 | 软件动作 |
|---|---|
| 不支持的 SID / 子功能 / 长度 | 分别回复 NRC `0x11/0x12/0x13`，不建立事务 |
| 升级许可不足 | 回复 NRC `0x22`，保持 APP |
| 已有事务中的重复请求 | 最终响应入队前回复 NRC `0x21`；入队后忽略新请求以保护 Tx Buffer 绑定 |
| 首个 `0x78` 不能入队 | 取消 AppBoot 事务、清 BootRequest，不复位 |
| 准备超时或条件撤销 | `AppBoot_Task()` 清 BootRequest 并进入 FAILED；尚未排最终响应时尝试回复 `0x22` |
| 最终响应已排队后超时或条件撤销 | 请求取消该 Tx Buffer，不再排相反的 NRC；不确认复位，PC 的 Boot 身份核验仍会阻止擦写 |
| 最终响应未发送、bus-off、Tx 取消或超时 | 不调用 `AppBoot_ConfirmResponse()`；BootRequest 尚未发布，AppBoot 超时后留在 APP |
| APP 已回 `0x50 02` 但尚未复位 | PC 的 F180 读取可能超时；只重试无擦写入口，不误判为 Boot |

`g_app_demo_upgrade_allowed`、`g_app_demo_outputs_safe`、`g_app_demo_nvm_saved` 是真实 APP 的集成接口。升级许可应综合供电与运行约束；输出安全应来自执行器停机反馈；NVM 完成应来自持久化完成确认。当前 AppDemo 不具备这些硬件/业务输入，默认拒绝切换是有意的安全默认值。外部 STM706 尚未贴装，本轮没有外部看门狗实机结论。

## 6. 本轮验证与实板验收

- APP 全源码 ARM Debug/Release 构建通过，分别为 31 个 C 源文件，编译警告 0。
- `Tests/app_diag_host/test_app_diag_entry.c` 主机桩通过：`0x78`、续发、`0x50 02`、旧完成位、仅排队未完成、bus-off、长度/子功能/许可拒绝、失败最终响应及排队后取消。
- PC 回归 39 项通过；用例验证 APP 交接期间重新读取 Boot 身份、APP 不提供 F180 时重试、错误 Boot 身份立即停止及单次 `0x78` 等待受入口时限约束。
- 上述属于软件证据。实板仍须用 CAN trace 看到 `0x78 → 0x50 02 → 软件复位 → Boot F180`，用调试器确认 BootRequest 消费及 APP/Boot 执行位置，并验证无 ACK、bus-off、条件撤销和 NVM 延时。未完成真实输出/NVM驱动接入前，不标记“真实 ECU APP 闭环通过”。

可复现入口分别为 `Tools/build_app_stage7.ps1`、`Tests/host/run_tests.ps1`（现已包含 APP 诊断桩）和 `Tools/uds_flasher/run_tests.py`。本轮 PC 测试记录保存在 `Tools/uds_flasher/records/software_20261003T133859_269633Z/result.json`，其中 `hardware_validated=false`。
