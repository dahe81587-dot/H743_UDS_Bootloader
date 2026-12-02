# PC 便携发行与整机验收说明（第四步）

## 1. 目标与边界

目标是把已实现的 H743 APP 刷写界面交给另一台 Windows x64 电脑：操作者解压完整 ZIP、双击 `H743Flasher.exe`、选 APP BIN 与 USBCAN2 通道，再明确点击刷写。PC 不需要安装 Python。原厂 USBCAN2 驱动和 Microsoft Visual C++ 2008 SP1 x64 MFC 运行库仍是目标电脑的系统依赖。发行包仅面向此项目的原厂 legacy USBCAN2 与既定 CAN/UDS 协议。

静态发行结构：

```text
H743Flasher_win-x64_时间戳/
├─ H743Flasher.exe          操作界面
├─ _internal/               GUI 的 Python/Tk 运行文件
├─ cli/
│  ├─ H743FlasherCLI.exe    唯一 CAN/UDS 刷写入口
│  └─ _internal/             CLI 的运行文件
├─ config/usbcan2.json      设备和协议基准配置
├─ vendor/ControlCANx64/    原厂 64 位 DLL 与 kerneldlls
├─ SHA256SUMS.txt           发行文件摘要
└─ 使用说明.md               操作者说明
```

| 层级 | 位置 | 职责 | 连接关系 |
|---|---|---|---|
| 操作 | `H743Flasher.exe` | 离线检查、显示过程、显式开始 | 以参数数组启动相邻 CLI |
| 协议 | `cli/H743FlasherCLI.exe` | Boot 身份核对、UDS 刷写、日志 | 独占一条 CAN/UDS 事务 |
| 设备 | `vendor/ControlCANx64/` | 原厂 USBCAN2 接口 | 目标系统须有匹配驱动与 VC 运行库 |
| 记录 | `%LOCALAPPDATA%\H743Flasher\records` | 配置快照、逐帧 JSONL | 与发行文件夹分开，普通用户可写 |

```mermaid
flowchart LR
  U[操作者] --> G[H743Flasher.exe]
  G -->|离线检查后明确点击| C[H743FlasherCLI.exe]
  C --> D[ControlCAN.dll 与驱动]
  D --> CAN[USBCAN2 / ECU]
  C --> L[用户记录目录]
```

运行时先向 APP/Boot 请求编程会话。若 APP 响应，PC 等其安全复位后重新建立会话并读取 Boot 专属 F180；身份确认前不擦除。完整刷写完成后仅报告 Boot 提交和复位肯定响应，新 APP 运行需 ECU 侧证据。源码、EXE 和日志目录属于不同部署位置，不能把源码目录路径写死到目标电脑。

## 2. 构建、校验和函数说明

构建入口是 `Tools/uds_flasher/build_release.ps1`。它用 PyInstaller 的文件夹模式分别构建 GUI 和 CLI，复制配置及完整原厂 DLL 目录，生成 SHA-256 清单和 ZIP，最后调用 `verify_release.ps1`。本次构建使用 Python 3.14.2 x64、PyInstaller 6.22.3；构建机才需要这两项。发布前检查 ZIP 内只有一个顶层目录，并保持所有子目录原样。

本次最终交付文件为 `Tools/uds_flasher/dist/H743Flasher_win-x64_20261004T210335.zip`，23,948,786 字节，ZIP SHA-256：`D5506BED5F25C48D45E90226562426D4D3AB67C624220AA53FF9D142FE1FC8D8`。同名发行文件夹便于构建机查看；分发时传整个 ZIP。迁移自检报告 `PORTABLE_VERIFY_PASS files=1072`。最终源码回归记录为 `Tools/uds_flasher/records/software_20261004T130222_689676Z/result.json`。

| 函数或入口 | 作用与验证点 |
|---|---|
| `gui_workflow.default_records_dir()` | 发行版将日志放在当前用户本地数据目录，避免写入只读 EXE 文件夹 |
| `gui_workflow.build_command()` | 发行版定位 `cli/H743FlasherCLI.exe`；源码版仍定位 `uds_flasher.py`；只准环境检查、适配器检测、Boot 检测、正常刷写 |
| `uds_flasher.source_fingerprints()` | 运行记录在发行版保存 CLI EXE 与实际配置的 SHA-256，源码版保存源码与配置摘要 |
| GUI `main(--self-test)` | 创建界面、核对配置和 DLL，并通过子进程调用 CLI `doctor`；不打开 CAN |
| `build_release.ps1` | 生成独立 GUI/CLI 文件夹、配置、原厂 DLL、SHA-256 清单和 ZIP |
| `verify_release.ps1` | 解压到含空格的新目录，逐文件核对摘要，执行 CLI `doctor` 和 GUI→CLI 自检 |

文件夹模式使程序从已解压的相对位置加载资源；不要单独复制 `H743Flasher.exe`。发行 ZIP 也不是安装器，不负责安装原厂驱动或微软运行库。`doctor` 只证明接口可加载，不证明适配器或 ECU 已可通信。

## 3. 本轮证据和待完成的整机验收

| 项目 | 当前结果 | 证据边界 |
|---|---|---|
| 源码软件回归 | 45 项通过 | 不操作真实 CAN/Flash |
| 发行 ZIP | 完整摘要校验及含空格路径迁移自检通过 | 证明本机构建及路径可移植性，不等于另一台电脑已验证 |
| 原厂 DLL | 源码版和发行版 `doctor` 均通过 | 不打开设备 |
| USBCAN II | 发行版 `list-device` 读取板卡、序列号、双通道 | 只验证设备打开与信息读取 |
| Boot 检测 | 条件满足后，发行版收到 APP 的 `7F 10 78`、`50 02`，随后确认 Boot F180，`probe_complete` | 已证实本机打包版 APP→Boot 链路；检测不擦除 |
| 发行版完整刷写 | 13,104 字节、52 块、CRC `0x0559CEA5`、状态 `committed_reset_ack` | Boot 确认提交并返回 `51 01`；CLI 自身没有启动读回 |
| 复位后 APP 响应 | 只读 `22 F180` 收到 `7F 22 11` | 与当前 APP 对未开放 SID 返回 `0x11` 的实现一致，表明 APP 诊断入口已运行；不是 Flash 全区读回 |
| 从运行中 APP 一次完成刷写 | 最终发行版 CLI 一次 `flash` 完成 APP→Boot→编程会话→完整刷写→复位请求 | 逐帧日志为 `20261004T130557_857913Z_flash.jsonl`；本次未由 GUI 按钮直接触发 |
| 另一台电脑 | 尚未执行 | 需按下列验收顺序现场确认 |

最终一键链路的原始记录为 `Tools/uds_flasher/records/20261004T130557_857913Z_flash.jsonl`。当前 APP 首次响应 `10 02 → 50 02`；PC 读到 Boot F180 `H743-UDS-BL-0.3` 后，再发送一次 `10 02 → 50 02`，确认 Boot 编程会话，随后再次读取 F180。之后 `27 01/02` 解锁、`31 01 FF00` 擦除、`34` 建立下载、52 个 `36` 块、`37` CRC、F1A0 状态核对以及 `11 01 → 51 01` 均完成。刷写镜像为 13,104 字节、CRC `0x0559CEA5`、SHA-256 `bdde2677355d5f5591c2a71255fd7d2fe49b02cbb3533c63defca5c9d22c29c8`，结果 `committed_reset_ack`。CLI 结果中的 `app_execution_verified=false` 是其自身未检查启动的边界，不能直接改写为 true。

此前的独立检测记录 `20261004T124204_506758Z_probe.jsonl` 保留为非擦除证据，结果 `probe_complete`、`flash_erased=false`；从 Boot 直接刷写的记录 `20261004T124248_602504Z_flash.jsonl` 保留为早期完整刷写证据。这两次独立操作不代替上述最终一次 `flash` 的证据。

本次实机证据索引另见 `Tools/uds_flasher/records/hardware_20261004_release_acceptance.md`；它汇总原始日志与单独只读查询的证据范围，不替代逐帧原件。

最终 `flash` 收到 `51 01` 后，另以一次只读单帧 `22 F180` 查询当前运行态，收到 `03 7f 22 11 00 00 00 00`，记录在 `Tools/uds_flasher/records/postreset_app_20261004T130647_509936Z.json`。`H743_UDS_AppDemo/Core/Src/app_diag_entry.c` 的 `AppDiag_HandleFrame()` 对非 `0x10` SID 返回 NRC `0x11`；Boot 对 F180 则返回身份数据，因此此响应支持“复位后 APP 诊断入口运行”的结论。该响应不能证明 Flash 每字节与输入文件一致，也不能独立确认精确 APP 固件版本。

早期 `20261004T122652_417287Z_probe.jsonl` 与 `20261004T122724_699650Z_probe.jsonl` 的首帧发送失败发生于 ECU 未上电时；重新上电后的 `20261004T123814_071972Z_probe.jsonl` 收到 `7F 10 22`，符合 APP 升级许可门控未满足。用户将安全条件置为满足后，才执行上述成功的检测与刷写。

先前从运行中 APP 发起的 `flash` 曾收到 `7F 10 22`：`20261004T124833_769890Z_flash.jsonl` 立即被拒，`20261004T124954_781577Z_flash.jsonl` 在约 5 秒准备后被拒；均未发送擦除请求。用户随后确认三个安全条件持续为 true，故这两条历史失败不能描述最终状态。旧发行包另一次 `20261004T125926_219635Z_flash.jsonl` 在识别 Boot 身份后未重新向 Boot 建立编程会话，解锁遭拒且未擦除；PC 侧 `claim_boot()` 已修正并加入回归测试。修复仅涉及 PC 工具，不修改 APP 原程序。

目标电脑的验收顺序：

1. 安装原厂驱动与上述微软运行库；解压整个 ZIP 到普通本地目录，双击 GUI，在高级设置中依次运行“检查 DLL/运行库”和“检测适配器”。
2. 连接稳定电源和 ECU，确认通道及 500 kbit/s；使用 GUI“检测 Boot”确认专属身份和非擦除结果。
3. 在确认旧 APP 已备份且允许擦除后，选择与 `0x08020000` 链接地址一致的 APP BIN，点击刷写，保存逐帧记录与镜像哈希。
4. 核对 Boot 提交、复位响应和 ECU 上新 APP 的独立运行证据。必要时再按项目 48 项验收合同完成掉电恢复、Flash 读回等项目；不以 PC 成功提示替代这些证据。

当前第四步已完成便携发行、本机设备识别，以及最终打包版 CLI 从运行中 APP 一次完成自动切换、Boot 会话、完整刷写和复位后 APP 诊断响应。GUI→CLI 调用已通过软件与迁移自检，GUI 按钮直接触发真实刷写、另一台电脑迁移、独立 Flash 读回和项目其余整机项目尚未执行。APP 原程序保持原状，Release BIN 与修改前备份的 SHA-256 同为 `BDDE2677355D5F5591C2A71255FD7D2FE49B02CBB3533C63DEFCA5C9D22C29C8`。
