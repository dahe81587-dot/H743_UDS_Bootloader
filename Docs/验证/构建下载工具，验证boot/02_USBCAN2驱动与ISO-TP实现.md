# 工具阶段2实现：USBCAN2驱动如何承接8字节帧，ISO-TP如何传输完整请求

## 1. 为什么需要独立硬件适配层

USBCAN2接收和发送的是CAN帧；UDS擦除、下载和CRC请求是完整诊断报文。驱动不理解“这是APP的第几块”，UDS也不应该知道DLL结构体的对齐。
`ZlgBus`只提供`send(Frame)`和`recv(timeout)`，上层不关心原厂API。将来更换CAN卡，应改适配层，而不是复制一套刷写或CRC算法。

本轮只适配legacy `VCI_USBCAN2=4`。`ControlCAN.dll`是旧式VCI API；`zlgcan.dll`为另一种句柄API，不能靠改文件名替代。CANalyst/其他品牌外形相似不构成兼容证据。

## 2. DLL与Python位数：为什么先检查，再加载

Windows不能在64位Python进程里加载32位DLL，反之亦然。错误通常表现为WinError193，看起来像文件坏了，其实是架构不匹配。

`dll_bits()`不执行DLL，而是读取PE：检查MZ→读取0x3C处的PE偏移→检查PE签名→读取Machine，0x014C为x86，0x8664为x64。与`sizeof(void*)*8`比较后才加载。
通过`os.add_dll_directory()`添加原厂接口目录并保留句柄，使ControlCAN能找到同目录依赖。没有把DLL复制到系统目录，没有改驱动、没有安装未知DLL。

`doctor --dll ...`验证PE、ctypes ABI、导出函数加载，不打开设备；无DLL的doctor返回2明确表示真实接口未就绪，而不是假通过。

本机只发现`F:\Program Files\ZCANPRO`中的安装包与手册，未发现可直接调用的ControlCAN DLL。本轮不自动安装/覆盖系统驱动；需要取得该USBCAN2的原厂接口包，再用同位数Python执行。

## 3. C结构体如何变成Python对象

`ctypes`是在Python进程里构造原厂API期待的C内存。若错误使用主机平台不确定宽度的long、错误压紧结构体、漏掉Reserve字段，DLL可能读取错误地址，甚至破坏内存。

| 结构 | 字段用途 | 实现大小/关键偏移 |
|---|---|---|
| CanObject / VCI_CAN_OBJ | ID、硬件时间戳、发送方式、远程/扩展、DLC、Data[8]、Reserved[3] | 24字节；Data偏移13 |
| InitConfig / VCI_INIT_CONFIG | 验收码/屏蔽码、保留字段、Filter、Timing0/1、Mode | 16字节 |
| BoardInfo / VCI_BOARD_INFO | 硬/固/驱动版本、通道数、序列号、硬件名称、Reserved[4] | 自然对齐80字节；Reserved偏移72 |
| ErrorInfo / VCI_ERR_INFO | 错误码、被动错误数据、仲裁丢失数据 | 8字节 |

显式使用uint8/uint16/uint32，不用随平台变化的c_ulong；函数参数/restype全部声明；`WinDLL`按Windows stdcall加载。运行前校验大小，测试另查偏移。
原厂头文件仍是最终ABI依据：若你取得的包结构/调用约定与这里不同，应停止并核对接口版本，不能靠关闭校验蒙混过去。ABI单元测试不等于实机DLL通过。

## 4. 打开设备的调用顺序与意义

```mermaid
flowchart LR
    A["位数与导出检查"] --> B["OpenDevice"] --> C["ReadBoardInfo"]
    C --> D["InitCAN"] --> E["ClearBuffer"] --> F["StartCAN"]
```

1. `VCI_OpenDevice(4,index,0)`取得设备使用权。失败先查驱动、USB识别、设备索引和ZCANPRO占用，不直接归因ECU协议。
2. `VCI_ReadBoardInfo()`读取实际序列号/名称/通道数，写日志；通道0/1必须小于设备报告的通道数。
3. `InitConfig(AccCode=0,AccMask=FFFFFFFF,Filter=1,Timing0=00,Timing1=1C,Mode=0)`按legacy USBCAN2的500k配置初始化，接收不靠硬件只过滤一个ID，便于日志显示其他总线帧。协议层再筛选7E8标准数据帧。
4. `VCI_ClearBuffer()`丢弃设备旧接收队列，避免上一次工具留下的响应污染新会话。
5. `VCI_StartCAN()`开始通道。失败读取ErrInfo后停止；不会继续调用Programmer。
6. 任意后续异常也走finally清理：ResetCAN/CloseDevice；这是停止PC适配器通道，不是给ECU发送11复位。

500k的Timing0/1来自SJA1000形式legacy API，不是STM32 FDCAN的Prescaler/Seg1/Seg2；两个控制器的参数不能互相复制。参考原厂[CAN接口函数手册](https://www.zlg.cn/data/upload/software/Can/CAN_test_um.pdf)，实际包/型号需现场核对。

## 5. 发送与接收如何实现

发送：创建CanObject，填标准ID、DataLen与Data；SendType=0为正常发送；`VCI_Transmit(...,&obj,1)`返回1才表示驱动接管。随后仍需等UDS应答。
接收：循环`VCI_Receive(...,64,WaitTime=0)`，将每个返回对象复制为不可变Frame，暂存队列。0xFFFFFFFF或数量越界为错误；空队列短等待1ms直到截止。
采用非阻塞短轮询避免DLL长时间卡住PC协议；当前轮询时间、Windows调度及真卡发送行为仍需抓包验证。

工具只会发送11-bit数据帧，不发送扩展/远程帧。收到的其他ID/扩展/远程帧可写日志，但不进入本诊断事务。
`trace`不发送UDS/FC；默认正常模式仍会由CAN控制器ACK，因此不是电气完全被动。`--listen-only`真正只听不ACK；只有它与ECU两个节点时，不能指望ECU正常发送成功，更不能指望它帮助ECU完成多帧应答。
不要为了抓包同时运行第二个工具抢占同一设备。真实flash自身已经记录所有收发帧；如需独立分析仪，使用另一台适配器/独立通道及正确终端。

## 6. 为什么8字节CAN帧还需要ISO-TP

例如`10 02`只有2字节，CAN还要包含ISO-TP的长度字段：

```text
UDS PDU：10 02
CAN 7E0：02 10 02 00 00 00 00 00
          ↑长度2    后面0是填充，不属于UDS
```

`34`是11字节；`36`最大256字节，超过单帧容量。ISO-TP通过首帧声明总长度，再按序发送连续帧。这里采用经典CAN、普通寻址、12-bit长度；不支持FD/扩展寻址/大于4095字节PDU。APP整个BIN可以很大，因为拆成多次独立36 PDU。

| 帧 | PCI含义 | 有效承载 | 本工具处理 |
|---|---|---|---|
| SF | 高半字节0，低半字节长度 | 最多7字节完整UDS | 长度必须1..7 |
| FF | 高半字节1，剩余12bit总长度 | 首6字节UDS | 长度8..4095，先发后等FC |
| CF | 高半字节2，低半字节SN | 每帧最多7字节 | SN1..15→0→1；错序停止 |
| FC | 高半字节3，低半字节FS；再BS、STmin | 不承载APP数据 | CTS继续、WAIT有限等待、Overflow停止 |

## 7. 一块256字节PDU如何发送

`36 01 +254字节Data`总256=0x100，因此：

```text
FF：11 00 36 01 Data[0] Data[1] Data[2] Data[3]
FC：30 08 01 00 00 00 00 00        ECU允许8个CF，间隔>=1ms
CF：21 Data[4..10]
CF：22 Data[11..17]
...
CF：28 ...                        本轮8个CF结束
FC：30 08 01 ...                   还有数据才继续等下一轮FC
...
末CF：按总长度裁剪，多出的填充不写入APP
```

FF已放入6个UDS字节（含SID/BSC和4个Data）；剩250字节需要ceil(250/7)=36个CF，一块共有1FF+36CF，并在开始及每8个CF后按需要等FC。**UDS的BSC是8位块号，ISO-TP的SN是4位帧号，两者不能混淆。**

`IsoTp.send()`记录完整UDS→单帧或FF→等待FC→取对方BS/STmin→循环CF并更新SN/偏移→达到BS且未完成时再等FC。
BS0表示此PDU余下CF不再等待FC，不表示不允许发送。STmin00..7F为毫秒，F1..F9为100..900µs；保留编码拒绝。PC保守发送间隔不小于1ms且不小于对方STmin，不宣称Windows提供微秒精度。[ISO-TP实现参考](https://can-isotp.readthedocs.io/en/v2.0.7/isotp/implementation.html)

## 8. 响应如何重组与防错

`IsoTp.receive()`先按UDS P2/P2*等第一帧：SF直接裁出长度；FF保存首6字节并立即发送PC的FC（默认BS8/STmin1），之后每个CF按1秒N_Cr等。
每个CF核对PCI/SN、检查长度，最多取剩余有效字节；满BS且未收完时再次发FC；达到FF声明长度后一次性交出完整PDU。
孤立CF/FC、太短FF/CF、SF零长、错误SN或超时均停止。不把部分PDU交给UDS，也不自动重发上一块写入请求。

FC等待每次限定1秒，最多接收3个WAIT；Overflow立即停止。收到78是UDS层的等待，与FC WAIT不是同一层，不能用同一计数器解释。

## 9. 本阶段验证与自测

软件测试包括：SF字节、ID/扩展帧过滤、256字节分段、BS8循环、SN回绕、响应FF重组、多轮PC FC、错序、非法长度、WAIT/Overflow/保留STmin、超时与DLL PE/ABI。
交叉测试另把帧送入**实际STM32 C适配代码**，补充同一Python实现两端可能共同犯错的不足。实际ControlCAN导出、驱动接管、CAN ACK/错误帧仍未实机测试。

- 一个256字节36请求为什么需要36个CF而不是ceil(254/7)个？
- FC中的08与36中的BSC=08分别表示什么？
- 为什么trace不发送FC时，不能读取完整多帧UDS应答？
- 为什么发送返回1后仍必须等76？
