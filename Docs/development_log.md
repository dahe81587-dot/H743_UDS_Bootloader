# 开发记录

## 260912：阶段6、阶段7与整体验收收尾

- 阶段6：编译期CAN A/FDCAN1、CAN B/FDCAN2适配；非法通道构建拒绝；ISO-TP超时/乱序/缓冲与HAL失败测试；UDS精确长度门禁、NRC 0x73及S3事务中止。CAN差异集中在适配层，无UDS核心分叉复制。
- 阶段7：新增完整UDS事务模型，20轮经会话与真实seed/key、异步擦除、下载、CRC、元数据/首块提交、肯定响应发送确认及模型复位；使用真实ImageManager，不把RAM夹具复位冒充芯片复位或APP执行。
- 最终检查先复现MSP下界错误：SRAM起点及AXI共享请求区可能被标为合法空栈；修复下界为严格比较并排除共享BootRequest，新增有效/非法栈与复位入口边界断言。原有函数注释原文不改。
- 配置收尾：FDCAN1/2 Message RAM偏移0/81写回.ioc参数；CubeMX版本不兼容仍未重新生成，不将人工同步写成CubeMX验收通过。
- 证据：最终主机回归、六配置ARM构建、真实CubeIDE四配置Clean Build、探针枚举及逐项验收记录统一保存在Tests/records/final_20260912_163008/，具体状态以实际日志与JSON为准。
- 发布边界：没有ST-LINK目标、真实CAN记录、Flash读回、物理掉电及看门狗波形；ASAN/UBSAN运行库不可用。软件模型/编译通过不能消除这些阻塞条件，不宣布整个项目已完成。
- 交付边界：仅同步现有README/日志/上游补丁记录及机器验收证据，不新增函数说明文件；不执行Git检查、提交、标签，也不删除用户旧工程副本。

## 260906：阶段5软件实现与回归

- 诊断：F1A0保留当前升级状态兼容；新增F1A1启动/RCC复位、F1A2安全等待、F1A3外部看门狗、F1A4最近升级失败状态，所有32位字段按大端编码并固定格式版本。失败历史跨下一轮StartErase保留，但掉电清除。
- 安全：0x27每个seed只允许一次key；前两次错误返回0x35，第三次返回0x36并启动10秒延时；延时期间返回0x37，退出编程会话和S3超时重新上锁但不清延时，防止会话切换绕过。
- 看门狗：Boot/AppDemo统一记录实际WDI边沿、最大间隔、500ms迟到次数与长操作；Flash同步擦写使用Begin/End；SetServiceEnabled仅作为调试器受控停喂入口，不通过普通UDS开放。
- 测试：run_tests.ps1六项PASS，新增DID字节合同、安全延时/会话防绕过和看门狗策略测试；普通MinGW测试不等同于sanitizer。
- 构建：四配置通过，0 warning。text/data/bss：Boot Debug=50456/108/3716，Release=28796/108/3716；AppDemo Debug=19520/16/1848，Release=11112/16/1848 B。
- 依据：板上器件记录为STM706TM6F，PB5连接WDI；ST资料给出WDI任一跳变清计时和约1.6s标称超时。100ms周期、500ms软件预警仍须实板验证最小超时裕量。
- 未解决：真实CAN读取DID、PB5/NRST波形、故意停喂复位、RCC标志、Flash最坏耗时和极限环境未验证；0x27计数仍为RAM且开发算法不能作为量产安全。
- 交付：阶段5函数说明与验收记录。未执行Git操作，不标记扩展版本发布。下一阶段为第二CAN与鲁棒性负向测试，同时保留阶段0至5板级验收。

## 260906：阶段4软件实现与回归

- Boot：本次02 51 01绑定HAL最新Tx buffer掩码，TXBRP/TXBTO确认后复位；1000ms无确认取消计划并保持接收锁定，人工复位恢复；明确拒绝0x11 81。
- APP：新增Begin/ConfirmResponse与PREPARING/WAIT_TX状态，升级许可、输出安全、NVM保存均默认false；令牌区分本次响应，准备5秒/发送1秒超时清请求。
- 启动：保存RCC->RSR并清硬件标志，仅软件复位且非POR/BOR才允许消费BootRequest；保留用户行内说明及已有@Pro。
- 测试：run_tests.ps1五项PASS，新增APP事务和Boot复位处理器；真实FDCAN寄存器、RCC、Cache和CAN时序尚待板测。
- 构建：四配置通过、未报告警告。text/data/bss：Boot Debug=49052/108/3668，Release=28152/108/3668；AppDemo Debug=19248/16/1824，Release=10968/16/1824 B。
- 交付：阶段4函数说明与基础验收记录。未执行Git操作，未标记基础版验收发布。下一阶段为诊断与看门狗扩展，保留阶段0至4未完成的板级验收。

## 260831：阶段 0

- 改动：建立正确命名的 H743 Boot/AppDemo 基线；统一 50 MHz FDCAN kernel clock、500 kbit/s、PA11/PA12 和链接工程。
- 构建：Boot/AppDemo Debug、Release 均通过。
- 未解决：旧 `H732_UDS_BOOT` 当时被 CubeMX 占用；未做真实 CAN 波特率验证。
- 下一阶段入口：固定内存图、BootRequest、APP 检查与跳转。

## 260831：阶段 1

- 改动：实现 BootManager、向量检查、64 字节 BootRequest、Cache 同步、安全跳转、PB5 看门狗和 AppDemo 安全复位入口。
- 构建：Boot/AppDemo Debug、Release 均为 0 error、0 warning。
- 未解决：未做板卡跳转、坏 APP、跨复位请求和 PB5 波形验收；整镜像 CRC/元数据未实现。
- 下一阶段入口：FDCAN 完整启动、ISO-TP 和固定 iso14229 接入。

## 260901：阶段 2

- 改动：增加 `App/can_if`、`Middleware/Port/iso14229_stm32_fdcan`、`App/uds_runtime`；FDCAN exact filter/global reject/start/notification；静态 ISO-TP SF/FF/CF/FC；固定 iso14229 `0.9.0+e9f34ce`；记录 MIT/来源/哈希；修复 0x27 短报文边界和公共子功能入口；增加主机测试。
- 构建：STM32CubeIDE 2.2.0 Boot Debug/Release 0 error、0 warning；AppDemo Debug/Release 通过。阶段2最终Boot Debug text/data/bss=`41404/108/3492` B，Release=`23796/108/3492` B。
- 测试：`Tests/host/run_tests.ps1` 阶段2两项 PASS，覆盖 SF、FF、CF、FC、SN 回卷/乱序、N_Bs/N_Cr、256/257 字节边界、0x27 长度 0/1/2及动态长度安全边界。MinGW 缺少 sanitizer 运行库，sanitizer 未执行。
- 未解决：尚无 CAN 分析仪/板卡记录；bus-off 仅记录状态，不自动恢复；阶段2 UDS业务回调仍是占位拒绝。
- 下一阶段入口：实现会话、安全算法、0x31/0x34/0x36/0x37、Flash driver、镜像 CRC 和元数据提交。

## 260901：阶段 3

- 改动：新增 `image_format`、`crc32`、`flash_if`、`update_manager`、`uds_server`；实现开发级seed-key、基础DID、逐扇区擦除、APP首地址限定下载、32字节Flash Word拼包、CRC校验、元数据和首块最后提交；增加只读CRC工具。
- 注释：全部项目手写函数补充作用、参数、返回值和注意事项；关键状态、位运算、对齐、Cache、环形队列及防溢出逻辑增加就地说明。自动生成与第三方文件不机械改写。
- 测试：阶段2原两项测试继续PASS；新增CRC32和UpdateManager主机测试PASS，覆盖标准向量、15步擦除、地址拒绝、跨Flash Word分块、延迟首块、正确/错误CRC。
- 构建：STM32CubeIDE 2.2.0 Boot Debug/Release 均为 0 error、0 warning；最终 Debug text/data/bss=`48612/108/3652` B，Release=`27872/108/3652` B，均未超过 128 KB Boot 链接区。
- 未解决：没有真实H743 Flash擦写、CAN刷写、总线`0x78`记录、Flash dump和掉电断点证据；`0x11`等待Tx Complete属于阶段4。
- 下一阶段入口：阶段3硬件验收后，阶段4完善APP BootRequest、肯定响应Tx完成确认和基础版本整体验收。

## 260901：函数注释深化

- 原因：原函数注释偏向一句话摘要，未充分说明函数存在原因、内部步骤、模块联系和安全意义。
- 改动：为Boot核心、CAN/ISO-TP、UDS、Flash/CRC、UpdateManager及AppDemo安全复位共115个自研生产函数增加详细`@Pro`；随后将37个主机测试函数和3个Python CRC工具函数纳入同一规范，共155个自写函数。AppDemo及测试中原无说明的函数同步补齐`@brief/@param/@return`。
- 保护规则：用户已经编写的`@Pro`不允许自动修改；CubeMX、HAL/CMSIS和iso14229上游代码保持不变。
- 规范：新增`Docs/函数注释规范.md`，规定后续新增函数必须同时提供摘要、完整原理、参数和返回值说明。
- 验证：Boot与AppDemo的Debug/Release四配置均重新构建通过；ISO-TP、iso14229边界、CRC32/UpdateManager三项主机测试PASS；CRC工具标准向量为`0xCBF43926`；最终`@Pro`扫描为155/155，缺失0。
