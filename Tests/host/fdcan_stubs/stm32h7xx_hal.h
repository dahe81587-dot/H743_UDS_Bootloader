#ifndef STAGE6_FDCAN_HAL_STUB_H /* 头文件保护：同一翻译单元重复包含时不重复定义模型类型。 */
#define STAGE6_FDCAN_HAL_STUB_H /* 头文件/测试宏在本翻译单元生效，不改变实际目标工程的配置。 */
#include <stdint.h> /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */

typedef enum { HAL_OK = 0, HAL_ERROR = 1 } HAL_StatusTypeDef; /**< HAL成功/失败模型。 */
typedef struct {
  uint32_t TXBRP; /**< 未完成发送请求位。 */
  uint32_t TXBTO; /**< 成功发送记录位。 */
} FDCAN_GlobalTypeDef;
typedef struct {
  FDCAN_GlobalTypeDef *Instance; /**< 指向当前模拟控制器寄存器。 */
} FDCAN_HandleTypeDef;
typedef struct {
  uint32_t IdType, FilterIndex, FilterType, FilterConfig, FilterID1, FilterID2; /**< 标准过滤器字段。 */
} FDCAN_FilterTypeDef;
typedef struct {
  uint32_t Identifier, IdType, TxFrameType, DataLength; /**< ID、帧种类及DLC。 */
  uint32_t ErrorStateIndicator, BitRateSwitch, FDFormat, TxEventFifoControl, MessageMarker; /**< 发送格式控制。 */
} FDCAN_TxHeaderTypeDef;
typedef struct {
  uint32_t Identifier, IdType, RxFrameType, DataLength; /**< 接收合法性复核字段。 */
} FDCAN_RxHeaderTypeDef;

#define FDCAN_STANDARD_ID 0U /* 标准11位ID模型常量。 */
#define FDCAN_FILTER_MASK 1U /* 按掩码匹配的过滤模式。 */
#define FDCAN_FILTER_TO_RXFIFO0 2U /* 匹配帧进入接收FIFO0。 */
#define FDCAN_REJECT 3U /* 全局过滤拒绝未匹配的数据帧。 */
#define FDCAN_REJECT_REMOTE 4U /* 拒绝远程帧，避免它进入UDS数据路径。 */
#define FDCAN_DATA_FRAME 0U /* Classical CAN数据帧类型。 */
#define FDCAN_DLC_BYTES_8 8U /* 模型用8代表8字节DLC，不是STM32寄存器编码。 */
#define FDCAN_ESI_ACTIVE 0U /* 正常错误状态标志模型值。 */
#define FDCAN_BRS_OFF 0U /* 不启用CAN FD位速率切换。 */
#define FDCAN_CLASSIC_CAN 0U /* 使用Classical CAN而非CAN FD。 */
#define FDCAN_NO_TX_EVENTS 0U /* 不依赖发送事件FIFO，改用TXBRP/TXBTO确认。 */
#define FDCAN_RX_FIFO0 0U /* 诊断使用接收FIFO0。 */
#define FDCAN_IT_RX_FIFO0_NEW_MESSAGE (1U << 0U) /* 接收新消息通知的独立模拟位。 */
#define FDCAN_IT_TX_COMPLETE (1U << 1U) /* 发送完成通知的独立模拟位。 */
#define FDCAN_IT_BUS_OFF (1U << 2U) /* 控制器bus-off状态通知位。 */
#define FDCAN_IT_ERROR_PASSIVE (1U << 3U) /* 被动错误状态通知位。 */
#define FDCAN_IT_ERROR_WARNING (1U << 4U) /* 错误警告状态通知位。 */

HAL_StatusTypeDef HAL_FDCAN_ConfigFilter(FDCAN_HandleTypeDef *, FDCAN_FilterTypeDef *); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
HAL_StatusTypeDef HAL_FDCAN_ConfigGlobalFilter(FDCAN_HandleTypeDef *, uint32_t, uint32_t, uint32_t, uint32_t); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
HAL_StatusTypeDef HAL_FDCAN_Start(FDCAN_HandleTypeDef *); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
HAL_StatusTypeDef HAL_FDCAN_Stop(FDCAN_HandleTypeDef *); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
HAL_StatusTypeDef HAL_FDCAN_DeInit(FDCAN_HandleTypeDef *); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
HAL_StatusTypeDef HAL_FDCAN_ActivateNotification(FDCAN_HandleTypeDef *, uint32_t, uint32_t); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
uint32_t HAL_FDCAN_GetTxFifoFreeLevel(FDCAN_HandleTypeDef *); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
HAL_StatusTypeDef HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef *, FDCAN_TxHeaderTypeDef *, uint8_t *); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
uint32_t HAL_FDCAN_GetLatestTxFifoQRequestBuffer(FDCAN_HandleTypeDef *); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
uint32_t HAL_FDCAN_GetRxFifoFillLevel(FDCAN_HandleTypeDef *, uint32_t); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
HAL_StatusTypeDef HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef *, uint32_t, FDCAN_RxHeaderTypeDef *, uint8_t *); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
void HAL_FDCAN_RxFifo0Callback(FDCAN_HandleTypeDef *, uint32_t); /* 调用真实接收回调，验证是否消费当前控制器的FIFO。 */
void HAL_FDCAN_ErrorCallback(FDCAN_HandleTypeDef *); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */
void HAL_FDCAN_ErrorStatusCallback(FDCAN_HandleTypeDef *, uint32_t); /* 向真实错误回调发布控制器状态，检查异通道事件隔离。 */
#endif /* 结束本头文件或条件分支的编译保护。 */
