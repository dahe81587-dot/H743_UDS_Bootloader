#ifndef UPDATE_MANAGER_H
#define UPDATE_MANAGER_H

/**
 * @file update_manager.h
 * @brief 单槽可恢复下载状态机。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** 下载生命周期状态；状态变化只能由 UpdateManager API 完成。 */
typedef enum
{
  UPDATE_STATE_IDLE = 0,   /**< 尚未开始擦除。 */
  UPDATE_STATE_ERASING,    /**< 主循环正在逐扇区擦除。 */
  UPDATE_STATE_ERASED,     /**< APP 与元数据区域已经擦除。 */
  UPDATE_STATE_DOWNLOADING,/**< 已接受 0x34，正在处理 0x36。 */
  UPDATE_STATE_READY,      /**< 已收到全部字节，等待 CRC 验证。 */
  UPDATE_STATE_VERIFIED,   /**< 待提交镜像 CRC 已通过。 */
  UPDATE_STATE_COMMITTED,  /**< 元数据及 APP 首 Flash Word 已提交。 */
  UPDATE_STATE_ERROR       /**< 操作失败，必须重新擦除才能恢复。 */
} update_state_t;

/** 更新管理器结果，上层据此选择准确的 UDS NRC。 */
typedef enum
{
  UPDATE_RESULT_OK = 0,       /**< 操作成功。 */
  UPDATE_RESULT_PENDING,      /**< 长操作仍在进行，应返回 NRC 0x78。 */
  UPDATE_RESULT_INVALID_ARG,  /**< 空指针、零长度或格式参数非法。 */
  UPDATE_RESULT_INVALID_STATE,/**< 调用顺序不符合刷写状态机。 */
  UPDATE_RESULT_RANGE_ERROR,  /**< 下载地址或长度不在 APP 单槽范围。 */
  UPDATE_RESULT_LENGTH_ERROR, /**< 数据总长度超出 0x34 声明长度。 */
  UPDATE_RESULT_FLASH_ERROR,  /**< 擦除、编程或读回失败。 */
  UPDATE_RESULT_CRC_ERROR,    /**< 待提交镜像 CRC 不匹配。 */
  UPDATE_RESULT_VECTOR_ERROR, /**< 镜像向量表不合法，拒绝最终提交。 */
  UPDATE_RESULT_TRANSPORT_ERROR /**< 首个等待响应未成功发出，擦除不得开始。 */
} update_result_t;

/** 提供给 DID、日志和测试的只读状态快照。 */
typedef struct
{
  update_state_t state;       /**< 当前更新状态。 */
  update_result_t last_result;/**< 最近一次操作结果。 */
  uint32_t download_address;  /**< 0x34 声明的下载首地址。 */
  uint32_t total_size;        /**< 0x34 声明的镜像字节数。 */
  uint32_t received_size;     /**< 已由 0x36 接收并接管的字节数。 */
  uint32_t calculated_crc32;  /**< 最近一次 MCU 计算得到的镜像 CRC。 */
  uint32_t update_counter;    /**< 本次成功提交后写入元数据的计数。 */
  uint32_t flash_hal_error;   /**< 最近底层 HAL Flash 错误位。 */
  update_state_t last_failure_state; /**< 最近一次失败发生前所处的更新状态。 */
  update_result_t last_failure_result; /**< 最近一次非OK/PENDING失败结果。 */
  uint32_t last_failure_flash_hal_error; /**< 最近Flash失败对应的HAL错误位。 */
  uint32_t failure_counter;   /**< 本次上电累计记录的失败次数，饱和不回绕。 */
  uint32_t last_failure_update_counter; /**< 最近失败所属的升级计数。 */
} update_status_t;

/**
 * @brief 初始化下载状态机并读取已有升级计数。
 * @return 无返回值；初始化后状态为 UPDATE_STATE_IDLE。
 */
void UpdateManager_Init(void);

/**
 * @brief 启动一次全 APP+元数据异步擦除。
 * @return UPDATE_RESULT_PENDING 表示任务已经开始。
 */
update_result_t UpdateManager_StartErase(void);

/**
 * @brief 推进一个擦除步骤；主循环每次调用最多擦除一个扇区。
 * @return 无返回值。
 */
void UpdateManager_Task(void);

/**
 * @brief 首个擦除等待响应发送失败时，仅在未擦除任何扇区前终止事务。
 * @return true 表示已从 ERASING 转为 ERROR；其他状态或已擦除扇区返回 false。
 */
bool UpdateManager_AbortUnstartedErase(void);

/**
 * @brief 建立新的顺序下载上下文。
 * @param address 必须等于 APP_FLASH_BASE_ADDRESS。
 * @param size 完整镜像字节数，范围为 32..APP 分区大小。
 * @return UPDATE_RESULT_OK 或详细拒绝原因。
 */
update_result_t UpdateManager_BeginDownload(uint32_t address, size_t size);

/**
 * @brief 接收一块顺序镜像数据并按 32 字节 Flash Word 写入。
 * @param data 本块数据。
 * @param length 本块数据字节数。
 * @return UPDATE_RESULT_OK 或详细失败原因。
 */
update_result_t UpdateManager_Write(const uint8_t *data, size_t length);

/**
 * @brief 计算待提交镜像读回 CRC，但不写元数据和首 Flash Word。
 * @param expected_crc32 Tester 提供的 CRC-32/ISO-HDLC。
 * @return UPDATE_RESULT_OK、CRC_ERROR 或 Flash/状态错误。
 */
update_result_t UpdateManager_Verify(uint32_t expected_crc32);

/**
 * @brief 完成 CRC 验证和掉电安全提交。
 * @param expected_crc32 Tester 提供的 CRC；未提供时该值被忽略。
 * @param crc_is_provided true 表示本次 0x37 带 4 字节 CRC。
 * @param app_version 写入元数据的 APP 版本；基础版传 0。
 * @return UPDATE_RESULT_OK 或详细失败原因。
 */
update_result_t UpdateManager_Finish(uint32_t expected_crc32,
                                     bool crc_is_provided,
                                     uint32_t app_version);

/**
 * @brief 中止当前下载上下文并保持 APP 不可启动。
 * @return 无返回值。
 */
void UpdateManager_Abort(void);

/**
 * @brief 判断是否处于擦除、下载或待提交状态。
 * @return true 表示不允许 ECU Reset 或跳转 APP。
 */
bool UpdateManager_IsBusy(void);

/**
 * @brief 获取当前更新状态。
 * @return update_state_t 枚举值。
 */
update_state_t UpdateManager_GetState(void);

/**
 * @brief 复制当前状态快照。
 * @param status 输出结构体；NULL 输入被忽略。
 * @return 无返回值。
 */
void UpdateManager_GetStatus(update_status_t *status);

#endif /* UPDATE_MANAGER_H */
