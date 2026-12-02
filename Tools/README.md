# 工具集中入口

所有工程辅助工具集中在本目录，不放入CubeMX生成代码或生产协议目录。

| 位置 | 用途 | 是否操作ECU |
|---|---|---|
| `build_stage6.ps1` | 构建Boot的CAN A/B、Debug/Release | 否，仅编译链接 |
| `build_app_stage7.ps1` | 构建链接于0x08020000的AppDemo BIN/ELF/MAP | 否，仅编译链接 |
| `image_crc/` | 既有离线BIN CRC工具 | 否 |
| `uds_flasher/` | PC 简易界面、命令行下载工具、配置、软件验证入口、独立运行记录 | GUI“开始刷写”或 CLI `flash` 执行实际擦写；其他操作见其 README |

既有脚本路径不移动，以免破坏历史测试和文档引用。新下载工具的代码、配置、测试、分析与记录均归属同一个`uds_flasher/`目录。
ARM构建输出仍归对应工程的`Build/Stage6`或`Build/Stage7`；PC测试输出归`uds_flasher/records`；历史Boot测试输出仍归`Tests/records`。这些是构建归属，不是三个下载工具。

详细阶段实现说明：`../Docs/验证/构建下载工具，验证boot/00_阅读入口与阶段安排.md`。
