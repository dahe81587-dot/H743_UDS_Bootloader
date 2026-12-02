# 阶段 2～5 主机测试

这些测试不替代真实 CAN 总线、Flash和STM706硬件验收。它们用于在 PC 上快速检查 ISO-TP 分段、序号回卷、流控、超时、最大长度、`0x27` 报文边界与失败延时、状态DID字节合同、CRC32、单槽下载状态机、APP升级请求协调和外部看门狗软件策略。

执行 `run_tests.ps1` 后应看到六项 `PASS`；任何非零退出码均视为失败。如果本机 GCC 带有 sanitizer 运行库，再使用 `run_tests.ps1 -Sanitize` 启用 AddressSanitizer 和 UndefinedBehaviorSanitizer。当前已知的 MinGW GCC 8.1.0 不附带 `libasan/libubsan`，因此普通运行与 sanitizer 运行必须在报告中分别记录，不能把前者写成内存检测已通过。

六项测试依次覆盖：ISO-TP、iso14229边界补丁、CRC/UpdateManager、APP协作、Boot复位与阶段5 UDS策略、阶段5看门狗策略。主机测试把`g_watchdog_fault_injection_stop`置为true后只验证“不再调用GPIO”；真实约1.6秒后的外部复位必须按`Docs/阶段5验收记录.md`在安全台架完成。
