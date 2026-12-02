# PC 简易刷写界面：操作、函数与边界

## 1. 目标与实际操作

第三步给台架操作者一个基本界面：选择链接到 `0x08020000` 的 APP `.bin` 和 USBCAN2 通道，然后点击“开始刷写（擦除旧 APP）”。原厂 64 位 `ControlCAN.dll` 及 `kerneldlls` 已随工具放置，启动时自动选择；需要更换原厂包时仍可点击“更换 DLL”。选择文件只做离线检查，不会发送 CAN 或擦除 ECU。界面也提供“检测 Boot”；它会发送诊断请求，运行中的 APP 可能因此安全复位，所以不是被动监听。

点击刷写后，PC 自动请求编程会话；若当前运行 APP，则等待 APP 安全准备、最终响应和软件复位，再重新建立会话并核对 Boot 专属 F180。只有身份一致，才继续解锁、擦除、下载、CRC/状态确认和 `0x11 01` 复位。默认 30 秒内无法确认 Boot 身份会停止，不自动擦除。当前 AppDemo 的升级许可、输出安全和 NVM 完成输入默认 `false`，未接入真实业务信号时会以 `NRC 0x22` 拒绝切换。

| 操作 | 用户动作 | ECU 影响 |
|---|---|---|
| 选择 APP BIN | 文件对话框选择 `.bin` | 离线向量、长度与 CRC 检查；不接触 ECU |
| 更换原厂 DLL | 仅在更换内置包时选择 | 只读 PE 头及位数；不加载 DLL |
| 检测 Boot | 点击检测按钮 | 打开 CAN，可能请求 APP 切换；不擦除 |
| 开始刷写 | 点击标有“擦除旧 APP”的按钮 | 自动执行完整刷写及默认复位请求 |
| 检查 DLL/运行库 | 展开高级设置后点击检查 | 加载原厂接口并核对配置；不打开 CAN 设备 |
| 检测适配器 | 展开高级设置后点击检测 | 打开 USBCAN2 并读取板卡信息；不向 ECU 发 CAN 帧 |

基础模式固定 USBCAN2 type 4、设备索引 0、500 kbit/s、物理 `0x7E0/0x7E8`。通道可选 0/1。高级设置默认收起，仅提供 Boot 等待 10/30/60 秒以及“提交后留在 Boot”供 SWD 读回。故障注入和逐块暂停保留在命令行，不出现在简单界面。

## 2. 静态归属与运行链

```text
Tools/uds_flasher/
├─ start_gui.cmd             源码版双击启动入口
├─ build_release.ps1         构建便携 GUI/CLI、ZIP 和摘要清单
├─ verify_release.ps1        换目录解压、校验摘要及 GUI→CLI 自检
├─ uds_flasher_gui.py        Tk 界面、工作线程、状态与进度显示
├─ flasher/gui_workflow.py   离线检查、单次配置快照、CLI 参数构造
├─ uds_flasher.py            唯一真实 CAN/UDS 刷写入口
├─ flasher/core.py           BIN、ISO-TP、UDS 与刷写编排
├─ flasher/zlg.py            原厂 USBCAN2 适配
├─ vendor/ControlCANx64/      原厂 64 位 DLL 与 kerneldlls
├─ records/                  源码版每次操作的独立配置与逐帧记录
└─ dist/                     Windows x64 发行文件夹与 ZIP
```

| 层级 | 位置 | 职责 | 连接关系 |
|---|---|---|---|
| 操作界面 | `uds_flasher_gui.py` | 选文件、显式启动、展示状态/进度 | 经参数列表调用现有 CLI |
| 离线预检 | `gui_workflow.py` | 检查镜像、DLL 位数、通道快照 | 复用 `Image.load()` 与 `dll_bits()` |
| 下载编排 | `uds_flasher.py`、`core.py` | Boot 身份、解锁、擦写、校验、复位 | 独占 UDS 客户端 |
| 设备层 | `zlg.py` | 加载原厂 DLL、打开 USBCAN2、收发 CAN | 独占选定物理通道 |

```mermaid
flowchart LR
  Select[选择 BIN 内置 DLL] --> Check[离线检查]
  Check --> Click[点击开始刷写]
  Click --> CLI[现有 CLI]
  CLI --> Claim[请求会话并核对 Boot F180]
  Claim -->|身份一致| Flash[解锁 擦除 下载 校验]
  Claim -->|超时或拒绝| Stop[停止且不擦除]
  Flash --> Reset[请求 ECU 复位]
```

```mermaid
sequenceDiagram
  participant U as 操作者
  participant G as GUI
  participant P as PC UDS
  participant A as 运行中的 APP
  participant B as Boot
  U->>G: 选择 BIN、点击开始刷写
  G->>G: 离线检查 BIN 与 DLL
  G->>P: 启动现有 flash 流程
  P->>A: 10 02
  A-->>P: 7F 10 78 / 50 02
  A->>B: 安全准备后软件复位
  P->>B: 重新请求 10 02 与 22 F180
  B-->>P: Boot 专属身份
  P->>B: 27 / 31 / 34 / 36 / 37 / 22 F1A0 / 11 01
  P-->>G: 过程、结果与记录路径
  G-->>U: 显示结果
```

## 3. 函数说明

| 函数 | 作用与限制 |
|---|---|
| `inspect_selection()` | 调用现有 `Image.load()` 和 `dll_bits()`；只做离线预检，不运行 DLL |
| `inspect_adapter()` | 只读 DLL PE 格式和位数，选文件时不加载原厂代码 |
| `FlasherWindow._use_bundled_dll()` | 启动时离线检查并选用内置原厂 DLL；失败时提示更换 |
| `save_channel_config()` | 从基准配置生成每次独立的通道快照，不覆盖原配置 |
| `build_command()` | 只接受 `doctor`、`list-device`、`probe` 或正常 `flash`；源码版调用 Python，发行版调用相邻 CLI EXE，均用参数数组传路径 |
| `default_records_dir()` | 源码版记录仍在项目内；发行版写当前用户本地数据目录，发行文件夹可只读 |
| `FlasherWindow._start()` | 再次读取 BIN 并核对 SHA-256 后，启动单个工作线程 |
| `FlasherWindow._run_cli()` | 独占子进程标准输出；CAN/UDS 始终由 CLI 单线程处理 |
| `FlasherWindow._drain_events()` | Tk 主线程显示进度、记录路径和错误，不跨线程直接改控件 |
| `FlasherWindow._finish()` | 依据 CLI 退出码显示结果；收到 `0x51` 仍不声称 APP 已实际运行 |
| `claim_boot()` | APP 切换后重新发现 Boot；首次读到 Boot F180 后还要向 Boot 发送第二次 `10 02` 建立编程会话，并再次核对 F180，身份及会话成立前不准擦除 |

## 4. 使用与验收边界

源码版双击 `Tools/uds_flasher/start_gui.cmd`，便携版解压完整 ZIP 后双击 `H743Flasher.exe`。本机源码版与便携版 `doctor` 均已成功加载内置 DLL；其他电脑仍须安装原厂驱动及 Microsoft Visual C++ 2008 SP1 x64 MFC 运行库。应先连接稳定电源和原厂 USBCAN2，确认驱动、接线、终端及 Boot 编译选用的 CAN 引脚；GUI 的 PC 通道 0/1 不等同于 ECU 的 CAN A/B。若仍运行未接入安全条件的 AppDemo，可以选择文件并打开 GUI，但不能自动从 APP 切换。也可在 Boot 上电入口窗口内启动刷写。

软件测试和 GUI 创建只证明界面、预检、命令构造及原有模拟刷写链能够运行。真实设备打开、APP 安全反馈、CAN `0x78 → 0x50 02 → Boot F180`、Flash 读回和新 APP 运行均需实板验收。记录中的 `committed_reset_ack` 表示 Boot 确认提交并回了复位肯定响应，不代表 MCU 已完成新 APP 启动。

第三步原记录 `Tools/uds_flasher/records/software_20261003T145956_443577Z/result.json` 为当时 41 项源码软件测试。第四步最终记录 `Tools/uds_flasher/records/software_20261004T130222_689676Z/result.json` 为 45 项通过，并通过 ZIP 换目录及含空格路径的 GUI→CLI 自检。用户确认 APP 安全条件满足后，最终打包版 CLI 从运行中的 APP 一次完成切换、Boot 会话、13,104 字节刷写和复位请求；复位后 APP 诊断入口对只读查询作出预期响应。GUI 的刷写按钮尚未在实机上直接点击验收。完整发行和验收证据见 [PC便携发行与整机验收说明](PC便携发行与整机验收说明.md)。
