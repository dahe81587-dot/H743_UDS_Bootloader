#ifndef STAGE6_FDCAN_STUB_H /* 头文件保护：同一翻译单元重复包含时不重复定义模型类型。 */
#define STAGE6_FDCAN_STUB_H /* 头文件/测试宏在本翻译单元生效，不改变实际目标工程的配置。 */
#include "stm32h7xx_hal.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */
extern FDCAN_HandleTypeDef hfdcan1, hfdcan2; /**< 两个彼此独立的模拟句柄。 */
void MX_FDCAN1_Init(void); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
void MX_FDCAN2_Init(void); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
#endif /* 结束本头文件或条件分支的编译保护。 */
