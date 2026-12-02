# 本地补丁记录

本目录保留上游 MIT 许可证。所有偏离固定发布附件的修改均记录如下。

## P001：自定义嵌入式平台标准类型头文件

- 文件：`iso14229.h`
- 原因：`UDS_SYS_CUSTOM` 分支未包含 `bool`、`size_t`、`uint32_t`、`ssize_t`、`static_assert` 等声明所需的标准头文件，裸机 ARM 构建无法独立使用。
- 修改：只在 `UDS_SYS == UDS_SYS_CUSTOM` 时包含 C 标准头及 `sys/types.h`。
- 行为边界：不改变 UDS 协议逻辑，不影响 Unix、Windows、Arduino、ESP32 分支。

## P002：0x27 SecurityAccess 短报文长度防护

- 文件：`iso14229.c`
- 依据：GHSA-36r7-c6f4-gj9g / CVE-2026-54413。
- 原因：原实现先读取 `recv_buf[1]`，后续再使用 `recv_len - UDS_0X27_REQ_BASE_LEN`；长度为 0 或 1 时可能发生越界语义访问和无符号下溢。
- 修改：`Handle_0x27_SecurityAccess()` 在读取子功能之前要求 `recv_len >= UDS_0X27_REQ_BASE_LEN`，否则返回 NRC `0x13`。
- 保持的合法行为：长度为 2 的 RequestSeed/SendKey 请求仍进入原有分支；更长的合法 securityAccessDataRecord/key 仍由原回调处理。

## P003：所有带子功能服务的统一第二字节防护

- 文件：`iso14229.c`
- 原因：服务处理函数返回后，公共分派逻辑还会读取 `recv_buf[1]` 的 suppressPosRspMsgIndicationBit。短报文即使已得到 NRC，也不应继续读取逻辑长度之外的数据。
- 修改：在带子功能服务分派入口统一要求 `recv_len >= 2`，否则直接返回 NRC `0x13`。
- 审阅范围：`0x10/0x11/0x27/0x28/0x31/0x3E/0x85`；各处理函数原有更严格长度检查继续保留。

## 验证要求

- `0x27` 长度 0、1：返回 NRC `0x13`，不得调用安全回调。
- `0x27` 长度 2：不得崩溃或越界；按子功能和回调结果正常响应。
- 超过 256 字节：在 ISO-TP 层拒绝，不得写入 UDS 接收缓冲区。
- 启用 AddressSanitizer/UndefinedBehaviorSanitizer 运行主机负向测试。

## P004：同类动态长度与实际缓冲容量审计

- 文件：`iso14229.c`
- 服务端：把 `0x11/0x28/0x36` 的固定长度检查移到索引或减法之前；`0x36` 字节计数使用减法式上界判断；`0x38` 在每次动态索引前验证路径长度、游标、模式字节和两个文件大小字段。
- 客户端：负响应至少要求 3 字节；`0x34` 响应验证 LFI 声明长度；`UDSSendTransferData` 与 stream 版本同时受 `blockLength` 和实际 `send_buf` 容量限制。
- 原则：调用者声明的长度不能替代实际对象容量；任何 `base + variable` 形式的索引先改为“variable <= remaining”，再计算游标。

## P005：RDBI 容量比较类型一致化

- 文件：`iso14229.c`
- 修改：把 `offset + 2` 与 `sizeof(send_buf)` 的比较统一为 `size_t`，消除 MinGW 主机测试中的 signed/unsigned 警告；不改变容量边界。

## P006：下载响应移位与文件传输块长度不变量

- 文件：`iso14229.c`
- 客户端：解析 `0x34` 多字节 `maxNumberOfBlockLength` 时，先把输入字节转换为 `size_t` 再移位，避免最高位为 1 时触发有符号 `int` 左移未定义行为或 64 位符号扩展。
- 服务端：`0x38` 的块长度以 `UDS_SERVER_DEFAULT_XFER_DATA_MAX_BLOCKLENGTH` 初始化；回调返回后先约束到 transport MTU 和实际发送缓冲容量，再验证其至少能容纳 `0x36` 基础响应及 1 字节数据，最后才保存到 `srv->xferBlockLength`。
- 保持的合法行为：回调未覆盖块长度时使用项目默认值；回调给出过大值时按实际容量截断；给出 0、1、2 时返回 NRC `0x72`，不会把下溢后的虚假 `maxRespLen` 传给后续回调。

## P007：0x27上游逐次限流可编译关闭

- 文件：`iso14229.c`、项目构建桥`iso14229_vendor_build.c`。
- 原因：上游默认每次key失败后先限流1秒并返回NRC `0x36`；阶段5业务层另有“前三次计数、第三次后10秒、等待期间返回0x37”策略。两层同时开启会导致业务回调收不到连续尝试，且总线NRC与项目合同不一致。
- 修改：仅当`UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_AUTH_FAIL_DELAY_MS > 0`时编译上游认证失败计时检查与赋值。宏默认值仍为1000ms，不改变上游默认行为；H743 Boot构建桥明确设为0，由`uds_server.c`统一管理失败计数和10秒延时。
- 保留行为：上电后的`UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_BOOT_DELAY_MS`仍为1000ms；短报文边界、seed/key事件和解锁逻辑不变。
- 验证要求：上游默认宏的原边界测试继续通过；项目业务测试必须验证0x35、0x35、0x36、随后0x37及10秒恢复序列。

## P008：中央长度门禁及项目可选格式校验（阶段6）

- 文件：`iso14229.c`；项目桥接：`iso14229_vendor_build.c`、`uds_request_guard.c`。
- 原因：读取SID、服务参数或长度减法之前必须确认真实接收容量；各ECU支持的精确格式不应硬编码到通用上游核心。
- 修改：中央分派拒绝零逻辑长度及超过真实接收缓冲区的长度；增加可选 `UDS_SERVER_REQUEST_VALIDATION` 钩子，H743构建桥安装项目格式门禁。
- 边界：零长度无SID可回显，静默拒绝；已启用SID按项目格式返回NRC；未安装钩子的平台不引入H743业务规则。
- 验证：`test_stage6_uds.c` 长度矩阵及 `test_stage7_cycle.c` 完整事务；ASAN/UBSAN须另有实际运行记录。

## P009：错误TransferData块序号返回NRC 0x73（阶段6）

- 文件：`iso14229.c`。
- 修改：`0x36` 错误BSC返回 `WrongBlockSequenceCounter`（0x73），不再误报 `RequestSequenceError`（0x24）；不因错误、重复或跳号块推进期望序号。
- 验证：`test_stage6_uds.c` 覆盖重复、跳号、回卷；项目不把“重复块重发”自动视为已成功接受。
- 机器清单：`LOCAL_PATCHES.json` 补充P008/P009；P001～P007以本文件历史记录为准，固定上游commit及MIT原文保持不变。
