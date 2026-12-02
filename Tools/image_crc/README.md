# 镜像 CRC 工具

该目录不是 PC 端 UDS 刷写器，只提供 APP `.bin` 的 CRC-32/ISO-HDLC 计算。

```powershell
python .\image_crc.py path\to\H743_UDS_AppDemo.bin
```

输出的 `uds_0x37_parameter` 是 4 字节大端 CRC，可作为阶段3基础协议的 `RequestTransferExit` 参数。标准测试向量 `123456789` 必须得到 `0xCBF43926`。
