# H743 APP 刷写工具（Windows x64 便携版）

## 开始使用

1. 将整个 ZIP 解压到本地文件夹，保持 `H743Flasher.exe`、`cli/`、`config/`、`vendor/` 和 `_internal/` 的相对位置。目标电脑不需要安装 Python。
2. 安装原厂 USBCAN2 驱动，并安装 [Microsoft Visual C++ 2008 SP1 x64 MFC Security Update](https://www.microsoft.com/en-us/download/details.aspx?id=26368)。这两项是原厂接口所需的系统组件；复制 DLL 不能代替驱动安装。已安装的电脑无需重复安装。
3. 接通稳定电源、CAN 接线与终端，关闭其他占用 USBCAN2 的软件。双击 `H743Flasher.exe`，选择链接到 `0x08020000` 的 APP `.bin` 和实际 USBCAN2 通道。
4. 点击“开始刷写（擦除旧 APP）”。工具自动请求进入 Boot、核对 Boot 专属身份、擦写、校验并默认请求复位。仅选择 BIN 不会发送 CAN，也不会擦除。

“检测 Boot”会发 `0x10 02`，可能触发运行中的 APP 安全复位，但不会擦除 Flash。高级设置可调整入口等待时间或提交后留在 Boot。当前工具只支持 Windows x64、原厂 legacy USBCAN2、Classical CAN 500 kbit/s 和项目约定的 `0x7E0/0x7E8`；PC 通道 0/1 与 ECU CAN A/B 应按实际接线分别核对。

运行记录写入当前用户的 `%LOCALAPPDATA%\H743Flasher\records`，因此发行文件夹可放在普通只读位置。高级设置中的“检查 DLL/运行库”只验证接口依赖；“检测适配器”会打开 USBCAN2 并读取板卡信息，不向 ECU 发送 CAN 帧。若另一台电脑提示 DLL/驱动错误，先检查原厂驱动和上述微软运行库。

刷写成功提示表示 Boot 确认镜像提交并返回复位肯定响应；新 APP 的真实运行仍需 ECU 运行状态或调试器验证。供电中断或部分写入后，旧 APP 可能无效，需要重新进入 Boot 完整刷写。
