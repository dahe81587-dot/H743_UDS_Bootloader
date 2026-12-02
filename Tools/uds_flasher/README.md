# H743 UDS PC下载工具

目标：用周立功legacy USBCAN2从上电Boot入口或运行中的APP受控切换后下载APP；保留现有Boot协议与Flash算法。
现有命令行保留为唯一刷写实现；简易 GUI 调用它，供台架操作。第四步已生成可解压运行的 Windows x64 EXE；APP侧的最小 `0x10 02` 入口和安全复位状态机见 `../../Docs/APP最小诊断入口函数说明.md`。

## 1. 文件归属

```text
uds_flasher/
├─ start_gui.cmd         源码版双击启动简易界面
├─ uds_flasher_gui.py    选文件、操作按钮、过程与结果
├─ uds_flasher.py        命令入口、上电捕获、逐步操作
├─ flasher/
│  ├─ gui_workflow.py    GUI离线预检、配置快照、命令构造
│  ├─ core.py            BIN检查、日志、ISO-TP、UDS、刷写编排
│  └─ zlg.py             原厂ControlCAN DLL/ABI/USBCAN2
├─ vendor/ControlCANx64/ 内置64位原厂ControlCAN.dll与kerneldlls
├─ config/usbcan2.json   type4/device0/channel0/500k/7E0-7E8
├─ tests/               单元测试、Python ECU、独立C Boot桥接模型
├─ run_tests.py         PC软件测试（包含20轮Python模型）
├─ verify_c_boot.py     重新编译实际C Boot模型并互操作
├─ verify.ps1           集中软件验证入口
├─ build_release.ps1    构建 GUI/CLI EXE、ZIP、校验清单
├─ verify_release.ps1   解压、验哈希、迁移目录、GUI→CLI 自检
├─ PORTABLE_README.md   随发行包复制的操作说明原稿
├─ analyze_log.py       离线解释一份逐帧记录
├─ dist/                带时间戳的便携发行目录及ZIP
└─ records/             源码版每次独立jsonl、结果、编译日志与模型EXE
```

## 2. 环境准备与安全边界

### 简易界面（推荐台架操作者）

发行版：解压 `dist/H743Flasher_win-x64_*.zip` 的**完整文件夹**，双击其中的 `H743Flasher.exe`，目标电脑无需 Python；源码版仍可双击 `start_gui.cmd`。原厂 64 位 `ControlCAN.dll` 已随工具放在 `vendor/ControlCANx64/`，启动时自动选择；日常只需选择 APP `.bin` 和 USBCAN2 通道，然后点击“开始刷写（擦除旧 APP）”。“更换 DLL”仅供使用其他原厂包时选择。选文件本身不会向 ECU 发送请求；点击后程序自动请求进入 Boot、重新确认 Boot 身份、擦写校验并默认请求复位。也可先点“检测 Boot”，它可能使运行中的 APP 安全复位，但不会擦除。高级设置默认收起，可调 Boot 等待时间、提交后留在 Boot；其中“检查 DLL/运行库”不打开设备，“检测适配器”打开 USBCAN2 但不发 CAN。过程与记录路径显示在窗口中。发行版日志写入 `%LOCALAPPDATA%\H743Flasher\records`。详见 `../../Docs/PC简易刷写界面函数说明.md` 和 `../../Docs/PC便携发行与整机验收说明.md`。

当前仓库 AppDemo 的升级许可、输出安全、NVM 完成变量默认关闭；未接入真实业务信号时，APP 会拒绝自动切换。本轮用户将三个条件置为 true 后，最终发行版 CLI 已从运行中的 APP 一次完成自动切换、在 Boot 重新建立编程会话、13,104 字节刷写及复位请求；复位后 APP 诊断入口也已响应。实机本次使用打包版 CLI；GUI 调用该 CLI 的路径已通过迁移自检和软件测试，尚未实际点击 GUI 按钮做刷写。具体证据见第四步验收说明。

### 命令行与设备要求

Python建议3.10或更新，仅使用标准库，无pip依赖。已内置用户提供的原厂 legacy ControlCAN x64 包及其 `kerneldlls` 目录；当前 Python 必须为 64 位。不要用CANalyst兼容DLL、其他型号DLL或`zlgcan.dll`替代。

内置 DLL 的 PE 头、位数和所需 VCI 导出已核对；本机源码版及打包版 `doctor` 均已成功加载。其他电脑仍需原厂 USBCAN2 驱动与 [Microsoft Visual C++ 2008 SP1 x64 MFC Security Update](https://www.microsoft.com/en-us/download/details.aspx?id=26368)。系统运行库和驱动属于机器安装项，不能靠复制 `ControlCAN.dll` 代替。本机打包版 `list-device` 已读出真实板卡信息，并已完成实机 `probe` 与刷写；换电脑仍需单独验收。

关闭ZCANPRO/CANtest等设备占用程序。选择USBCAN2的0/1通道与ECU的CAN A/B是两套编号：PC channel0不代表Boot编译选CAN A，接线和Boot构建必须另行对应。

在本文件夹打开PowerShell：

```powershell
Set-Location 'E:\postgraduate\10_Bootloader\H743_UDS_Bootloader\Tools\uds_flasher'
python -X utf8 -B .\uds_flasher.py --help
python -X utf8 -B .\uds_flasher.py doctor
python -X utf8 -B .\uds_flasher.py inspect '..\..\H743_UDS_AppDemo\Build\Stage7\Release\H743_UDS_AppDemo.bin'
```

不带 `--dll` 时默认使用内置 DLL。`doctor` 会加载接口验证导出，但不调用 OpenDevice，也不发送 CAN；加载 DLL 本身会执行原厂初始化代码。本机当前检查已通过；换电脑后先在 GUI 高级设置中运行环境检查。

```powershell
python -X utf8 -B .\uds_flasher.py doctor
python -X utf8 -B .\uds_flasher.py list-device
python -X utf8 -B .\uds_flasher.py probe --entry-wait 30
```

`--entry-wait` 限制 Boot 身份重新发现的总时间，包括 APP 返回 `0x78` 后的单次 UDS 等待；身份核对成功前不会开始擦除。

`probe` 可以先运行再给 ECU 上电，也可以在运行中的 AppDemo 上请求受控切换。它会发送 `10 02`；如果先收到 APP 的 `50 02`，必须等 APP 复位后再次建立会话并读到 Boot 专属 F180 身份，才算进入 Boot。`probe` **不擦除 Flash**，但并非被动观察。AppDemo 的升级许可、输出安全和 NVM 完成默认均为 `false`；未接入真实业务条件或未在台架中显式设置时，APP 会用 NRC `0x22` 拒绝切换。

## 3. 实际刷写

先备份Boot/旧APP/元数据，确认稳定供电、接线、终端与500k。选择`flash`即请求实际擦除APP和元数据；不自动打开设备刷写，不自动备份、不假装具有CAN Boot读回服务。

```powershell
# 自动完整刷写：先启动命令，再上电ECU。
python -X utf8 -B .\uds_flasher.py flash '..\..\H743_UDS_AppDemo\Build\Stage7\Release\H743_UDS_AppDemo.bin'
# 推荐首次台架：在UDS事务边界暂停，保活期间ECU自由运行。
python -X utf8 -B .\uds_flasher.py flash '..\..\H743_UDS_AppDemo\Build\Stage7\Release\H743_UDS_AppDemo.bin' --step
# 每个TransferData块都暂停，适合小镜像学习，不适合20轮性能验收。
python -X utf8 -B .\uds_flasher.py flash '..\..\H743_UDS_AppDemo\Build\Stage7\Release\H743_UDS_AppDemo.bin' --step --step-each-block
```

`--step`按Enter继续，q/Ctrl+C停止；暂停时每秒发送带肯定应答的`3E 00`，不另开CAN接收线程，也不在`0x78`等待中插入保活。
不要在真实ECU上长时间SWD挂起：CAN/P2/N_Cr可能超时，外部STM706不一定随内核暂停。PC步进不是CPU单步。
`--no-reset`省略`11 01`，最终提交后仍在Boot；命令退出后不再保活，不代表写入了跨上电任务或APP BootRequest。

刷写顺序：`10 02 → 22 F180 → 27 01/02 → 31 01 FF00 → 34 → 36循环 → 37+CRC → 22 F1A0 → 11 01`。
只有本项目Boot ID匹配才允许擦除。CRC和向量检查不等于镜像签名认证。

## 4. 故障验证（会破坏旧APP，必须单独明确执行）

```powershell
python -X utf8 -B .\uds_flasher.py flash '<实际APP.bin路径>' --stop-after-erase
python -X utf8 -B .\uds_flasher.py flash '<实际APP.bin路径>' --stop-after-block 2
python -X utf8 -B .\uds_flasher.py flash '<实际APP.bin路径>' --wrong-crc
```

前两项有意停止，日志状态`intentional_stop_*`不表示完整刷写通过。错误CRC预期NRC0x72、非零退出码，并记录failure；需将实际NRC和“APP不可启动”联合判断为该负向用例通过。以上不是物理掉电模拟，物理掉电需按阶段4指南单独验证。
写请求超时/错序/NRC均立即停止，绝不自动重发`31/34/36/37`。恢复需要重新建立会话、解锁、全区擦除和完整下载，没有断点续传。

## 5. 软件验证与日志

```powershell
.\verify.ps1
.\verify.ps1 -ModelCycles 20 -RunBootRegression
# 不具备MinGW时只执行PC测试；不会把C模型记录为通过。
.\verify.ps1 -SkipCModel
python -X utf8 -B .\analyze_log.py '<records中实际jsonl路径>'
```

PC测试使用Python ECU模型；C互操作测试实际执行项目C协议/更新/镜像算法，但CAN使用进程管道、Flash使用内存数组、复位使用计数桩，不执行真正APP。
若系统PowerShell策略不允许执行ps1，不必修改执行策略：用已有pwsh运行脚本，或直接执行`python -X utf8 -B .\run_tests.py`与`python -X utf8 -B .\verify_c_boot.py --cycles 2`。C模型需Windows/MinGW；编译器不在默认位置时传`--compiler '<gcc.exe完整路径>'`。
每次创建新记录，禁止覆盖既有CAN证据。jsonl的`can`是8字节帧，`uds`是完整PDU，`block`是已肯定应答的数据块，`stage`是操作边界。
正常输出`committed_reset_ack`表示镜像已提交且收到51，不表示真实MCU完成复位、跳转或运行APP；`app_execution_verified`始终false，实板证据另行填写。

详细实现与台架教程在`../../Docs/验证/构建下载工具，验证boot/`；先阅读00索引，再按01→04进行。
