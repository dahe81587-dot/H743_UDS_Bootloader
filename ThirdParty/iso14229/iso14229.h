#ifndef ISO14229_H
#define ISO14229_H

#ifdef __cplusplus
extern "C" {
#endif



#define UDS_LIB_VERSION "0.8.1"




#define UDS_SYS_CUSTOM 0
#define UDS_SYS_UNIX 1
#define UDS_SYS_WINDOWS 2
#define UDS_SYS_ARDUINO 3
#define UDS_SYS_ESP32 4

#if !defined(UDS_SYS)

#if defined(__unix__) || defined(__APPLE__)
#define UDS_SYS UDS_SYS_UNIX
#elif defined(_WIN32)
#define UDS_SYS UDS_SYS_WINDOWS
#elif defined(ARDUINO)
#define UDS_SYS UDS_SYS_ARDUINO
#elif defined(ESP_PLATFORM)
#define UDS_SYS UDS_SYS_ESP32
#else
#define UDS_SYS UDS_SYS_CUSTOM
#endif

#endif









#if UDS_SYS == UDS_SYS_CUSTOM

#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#endif

#if UDS_SYS == UDS_SYS_ARDUINO

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <inttypes.h>
#include <Arduino.h>

#ifndef UDS_TP_ISOTP_C
#define UDS_TP_ISOTP_C
#endif

#endif




#if UDS_SYS == UDS_SYS_UNIX

#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>

#endif




#if UDS_SYS == UDS_SYS_WINDOWS

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <time.h>
#include <BaseTsd.h>
typedef SSIZE_T ssize_t;

#ifdef _MSC_VER
#define strncasecmp _strnicmp
#define strcasecmp _stricmp
#endif

#endif




#if UDS_SYS == UDS_SYS_ESP32

#include <string.h>
#include <inttypes.h>
#include <esp_timer.h>

#define UDS_TP_ISOTP_C 1

#endif




/** ISO-TP 最大传输单元；ISO 15765-2 第5.3.3节规定的经典长度上限。 */
#define UDS_ISOTP_MTU (4095)

#ifndef UDS_TP_MTU
#define UDS_TP_MTU UDS_ISOTP_MTU
#endif

#ifndef UDS_SERVER_SEND_BUF_SIZE
#define UDS_SERVER_SEND_BUF_SIZE (UDS_TP_MTU)
#endif

#ifndef UDS_SERVER_RECV_BUF_SIZE
#define UDS_SERVER_RECV_BUF_SIZE (UDS_TP_MTU)
#endif

#ifndef UDS_CLIENT_SEND_BUF_SIZE
#define UDS_CLIENT_SEND_BUF_SIZE (UDS_TP_MTU)
#endif

#ifndef UDS_CLIENT_RECV_BUF_SIZE
#define UDS_CLIENT_RECV_BUF_SIZE (UDS_TP_MTU)
#endif

#ifndef UDS_CLIENT_DEFAULT_P2_MS
#define UDS_CLIENT_DEFAULT_P2_MS (150U)
#endif

#ifndef UDS_CLIENT_DEFAULT_P2_STAR_MS
#define UDS_CLIENT_DEFAULT_P2_STAR_MS (1500U)
#endif

/* ISO 14229-2:2013 表5的默认值：客户端S3会话保持时间为2000 ms。 */
#ifndef UDS_CLIENT_DEFAULT_S3_MS
#define UDS_CLIENT_DEFAULT_S3_MS (2000)
#endif

static_assert(UDS_CLIENT_DEFAULT_P2_STAR_MS > UDS_CLIENT_DEFAULT_P2_MS, "");

#ifndef UDS_SERVER_DEFAULT_POWER_DOWN_TIME_MS
#define UDS_SERVER_DEFAULT_POWER_DOWN_TIME_MS (10)
#endif

/* ISO 14229-2:2013 表4的默认值：服务器P2响应时间为50 ms。 */
#ifndef UDS_SERVER_DEFAULT_P2_MS
#define UDS_SERVER_DEFAULT_P2_MS (50)
#endif

/* ISO 14229-2:2013 表4的默认值：服务器P2*扩展响应时间为5000 ms。 */
#ifndef UDS_SERVER_DEFAULT_P2_STAR_MS
#define UDS_SERVER_DEFAULT_P2_STAR_MS (5000)
#endif

/* ISO 14229-2:2013 表5的默认值：服务器S3会话超时为5100 ms，满足5000 ms的允许偏差。 */
#ifndef UDS_SERVER_DEFAULT_S3_MS
#define UDS_SERVER_DEFAULT_S3_MS (5100)
#endif

static_assert((0 < UDS_SERVER_DEFAULT_P2_MS) &&
                  (UDS_SERVER_DEFAULT_P2_MS < UDS_SERVER_DEFAULT_P2_STAR_MS) &&
                  (UDS_SERVER_DEFAULT_P2_STAR_MS < UDS_SERVER_DEFAULT_S3_MS),
              "");

/* 上电后首次接受0x27 SecurityAccess请求前的等待时间，降低复位后立即暴力尝试的风险。 */
#ifndef UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_BOOT_DELAY_MS
#define UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_BOOT_DELAY_MS (1000)
#endif

/* 0x27认证失败后再次受理请求前的等待时间，用于限制连续错误Key尝试频率。 */
#ifndef UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_AUTH_FAIL_DELAY_MS
#define UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_AUTH_FAIL_DELAY_MS (1000)
#endif

#ifndef UDS_SERVER_DEFAULT_XFER_DATA_MAX_BLOCKLENGTH
/*! ISO 14229-1:2013 表396定义的默认传输块长度。
 * RequestDownload肯定响应通过maxNumberOfBlockLength通知客户端：每个TransferData请求最多可携带
 * 多少字节；该值必须同时受传输层MTU和本库发送缓冲区容量约束。 */
#define UDS_SERVER_DEFAULT_XFER_DATA_MAX_BLOCKLENGTH (UDS_TP_MTU)
#endif

#ifndef UDS_CUSTOM_MILLIS
#define UDS_CUSTOM_MILLIS 0
#endif






#if defined UDS_TP_ISOTP_C_SOCKETCAN
#ifndef UDS_TP_ISOTP_C
#define UDS_TP_ISOTP_C
#endif
#endif

/** 传输层向UDS核心报告的状态位，可按位组合。 */
enum UDSTpStatusFlags {
    UDS_TP_IDLE = 0x0000,          /**< 当前无收发事务。 */
    UDS_TP_SEND_IN_PROGRESS = 0x0001, /**< 仍有PDU分段发送尚未完成。 */
    UDS_TP_RECV_COMPLETE = 0x0002, /**< 已有一条完整重组PDU可供UDSTpRecv读取。 */
    UDS_TP_ERR = 0x0004,           /**< 最近收发事务发生传输层错误。 */
};

typedef uint32_t UDSTpStatus_t; /**< 承载UDSTpStatusFlags组合的无符号状态字。 */

typedef enum {
    UDS_A_MTYPE_DIAG = 0,
    UDS_A_MTYPE_REMOTE_DIAG,        /**< 远程诊断消息类型。 */
    UDS_A_MTYPE_SECURE_DIAG,        /**< 安全诊断消息类型。 */
    UDS_A_MTYPE_SECURE_REMOTE_DIAG, /**< 安全远程诊断消息类型。 */
} UDS_A_Mtype_t;

typedef enum {
    UDS_A_TA_TYPE_PHYSICAL = 0, /**< 物理寻址：一对一发送给指定ECU。 */
    UDS_A_TA_TYPE_FUNCTIONAL,   /**< 功能寻址：一对多广播给满足条件的ECU。 */
} UDS_A_TA_Type_t;

typedef uint8_t UDSTpAddr_t; /**< UDSSDU寻址字段的基础整数类型。 */

/**
 * @brief 定义UDS应用层与传输层之间交换寻址信息的服务数据单元。
 * @Pro UDS服务处理只关心SID、参数和响应，而CAN、ISO-TP或其他传输实现还需要知道源地址、目标地址
 * 及物理/功能寻址方式。本结构把这些与报文负载分离，使UDSTp接口可以在不改变UDS客户端状态机的
 * 前提下传递寻址上下文。
 * 1. 发送方填写消息类别、源地址、目标地址和目标地址类型；
 * 2. UDSTp实现依据这些字段选择物理或功能寻址的传输出口；
 * 3. 接收方在需要时回填实际收到的寻址信息，供上层判断响应来源。
 */
typedef struct {
    UDS_A_Mtype_t A_Mtype;      /**< 消息类别：普通、远程或安全诊断。 */
    uint32_t A_SA;              /**< 应用层源地址。 */
    uint32_t A_TA;              /**< 应用层目标地址。 */
    UDS_A_TA_Type_t A_TA_Type;  /**< 目标寻址类型：物理寻址或功能寻址。 */
    uint32_t A_AE;              /**< 应用层扩展/远程寻址字段，未使用时由传输实现约定处理。 */
} UDSSDU_t;

#define UDS_TP_NOOP_ADDR (0xFFFFFFFF)

/**
 * @brief 定义供UDS客户端和服务器调用的统一传输层抽象接口。
 * @Pro UDS核心不能依赖CAN、SocketCAN或Mock等具体通信方式，因此通过函数指针把发送、接收和
 * 周期轮询交给平台适配层。实现者应把本结构放在自定义传输对象的起始地址，这样UDSTp_t指针可安全
 * 转换回包含私有状态的派生对象。
 * 1. 上层调用send把完整UDS PDU交给传输层；
 * 2. 主循环调用poll推进ISO-TP超时和分段收发；
 * 3. 上层调用recv取得已重组完成的UDS PDU及可选寻址信息。
 * @note 自定义传输对象必须以UDSTp_t作为第一个成员，保证指针转换的地址一致性。
 */
typedef struct UDSTp {
    /**
     * @brief 将一条完整UDS PDU提交给底层传输层发送。
     * @Pro UDS客户端通过此回调把已组装的请求交给ISO-TP或其他传输实现。回调可立即接管全部
     * 数据、返回“仍在发送”状态，或报告失败；调用方据此推进客户端状态机，而不是直接操作CAN硬件。
     * 1. 校验句柄、报文地址和长度；
     * 2. 根据info中的寻址类型选择发送路径，NULL时默认物理寻址；
     * 3. 提交报文并返回实际接管长度、进行中或负错误码。
     * @param hdl 传输层基类句柄，不能为空。
     * @param buf 待发送的完整UDS PDU；可指向调用方发送缓冲区。
     * @param len 待发送字节数。
     * @param info 可选SDU寻址信息；NULL表示物理寻址。
     * @return 正值表示已接管的字节数，0表示发送进行中，负值表示传输失败。
     */
    ssize_t (*send)(struct UDSTp *hdl, uint8_t *buf, size_t len, UDSSDU_t *info);

    /**
     * @brief 从传输层取出一条已经完整重组的UDS PDU。
     * @Pro ISO-TP可能在多个CAN帧中重组一个UDS报文。该回调只在完整报文可用时复制数据，避免
     * UDS服务层读取半包；可选的info使上层能够区分物理响应和功能响应来源。
     * 1. 检查接收队列或重组状态是否已有完整PDU；
     * 2. 校验调用方缓冲区容量后复制完整数据；
     * 3. 若info非NULL，填充本次接收的有效寻址信息；
     * 4. 返回复制长度、无数据或负错误码。
     * @param hdl 传输层基类句柄，不能为空。
     * @param buf 调用方提供的接收缓冲区。
     * @param bufsize 接收缓冲区容量，单位为字节。
     * @param info 可选输出SDU信息；非NULL时实现必须填充有效字段。
     * @return 正值表示接收字节数，0表示当前无完整报文，负值表示传输错误。
     */
    ssize_t (*recv)(struct UDSTp *hdl, uint8_t *buf, size_t bufsize, UDSSDU_t *info);

    /**
     * @brief 周期推进传输层的分段发送、接收超时和完成状态。
     * @Pro 裸机ISO-TP不会自行运行，必须由主循环持续调用本回调以发送连续帧、检查N_Bs/N_Cr等
     * 超时并发布重组完成状态。线程化的SocketCAN实现可不需要实际动作，但仍应返回一致的状态位。
     * 1. 更新与当前Tick相关的收发超时；
     * 2. 在满足STmin和流控条件时继续发送下一帧；
     * 3. 汇总空闲、发送进行中、接收完成或错误状态返回给UDS核心。
     * @param hdl 传输层基类句柄，不能为空。
     * @return UDS_TP_IDLE表示空闲；其余状态位表示发送进行、接收完成或传输错误。
     */
    UDSTpStatus_t (*poll)(struct UDSTp *hdl);
} UDSTp_t;

/** 将完整UDS PDU交给绑定传输层；参数与返回值由UDSTp::send定义。 */
ssize_t UDSTpSend(UDSTp_t *hdl, const uint8_t *buf, ssize_t len, UDSSDU_t *info);
/** 取得一条完整重组PDU；参数与返回值由UDSTp::recv定义。 */
ssize_t UDSTpRecv(UDSTp_t *hdl, uint8_t *buf, size_t bufsize, UDSSDU_t *info);
/** 推进传输层并取得状态位；语义由UDSTp::poll定义。 */
UDSTpStatus_t UDSTpPoll(UDSTp_t *hdl);




typedef enum UDSEvent {
    /* 客户端和服务器共用事件；回调参数类型为UDSErr_t*。 */
    UDS_EVT_Err,

    /* 仅服务器触发的业务事件；每项后的注释说明回调arg的实际类型。 */
    UDS_EVT_DiagSessCtrl,         /**< UDSDiagSessCtrlArgs_t*：处理0x10会话控制。 */
    UDS_EVT_EcuReset,             /**< UDSECUResetArgs_t*：处理0x11复位请求。 */
    UDS_EVT_ReadDataByIdent,      /**< UDSRDBIArgs_t*：处理0x22 DID读取。 */
    UDS_EVT_ReadMemByAddr,        /**< UDSReadMemByAddrArgs_t*：处理0x23内存读取。 */
    UDS_EVT_CommCtrl,             /**< UDSCommCtrlArgs_t*：处理0x28通信控制。 */
    UDS_EVT_SecAccessRequestSeed, /**< UDSSecAccessRequestSeedArgs_t*：请求0x27 Seed。 */
    UDS_EVT_SecAccessValidateKey, /**< UDSSecAccessValidateKeyArgs_t*：校验0x27 Key。 */
    UDS_EVT_WriteDataByIdent,     /**< UDSWDBIArgs_t*：处理0x2E DID写入。 */
    UDS_EVT_RoutineCtrl,          /**< UDSRoutineCtrlArgs_t*：处理0x31例程控制。 */
    UDS_EVT_RequestDownload,      /**< UDSRequestDownloadArgs_t*：处理0x34下载请求。 */
    UDS_EVT_RequestUpload,        /**< UDSRequestUploadArgs_t*：处理0x35上传请求。 */
    UDS_EVT_TransferData,         /**< UDSTransferDataArgs_t*：处理0x36数据块。 */
    UDS_EVT_RequestTransferExit,  /**< UDSRequestTransferExitArgs_t*：处理0x37传输结束。 */
    UDS_EVT_SessionTimeout,       /**< NULL：S3会话超时通知。 */
    UDS_EVT_DoScheduledReset,     /**< uint8_t*：肯定响应发送后执行预定复位。 */
    UDS_EVT_RequestFileTransfer,  /**< UDSRequestFileTransferArgs_t*：处理0x38文件传输。 */
    UDS_EVT_Custom,               /**< UDSCustomArgs_t*：处理未内置的自定义服务。 */

    /* 仅客户端触发的状态事件。 */
    UDS_EVT_Poll,             /**< NULL：每次客户端轮询时通知。 */
    UDS_EVT_SendComplete,     /**< 发送请求已由传输层完成。 */
    UDS_EVT_ResponseReceived, /**< 已收到并完成基本校验的服务器响应。 */
    UDS_EVT_Idle,             /**< NULL：一次客户端事务回到空闲。 */

    UDS_EVT_MAX, /**< 枚举上界，不是可分派事件。 */
} UDSEvent_t;

typedef enum {
    UDS_FAIL = -1, // 通用错误
    UDS_OK = 0,    // 成功

    /* ISO 14229-1:2020附录A.1定义的否定响应码（NRC）。 */
    UDS_PositiveResponse = 0,
    /* 0x01至0x0F由ISO 14229-1保留。 */
    UDS_NRC_GeneralReject = 0x10,
    UDS_NRC_ServiceNotSupported = 0x11,
    UDS_NRC_SubFunctionNotSupported = 0x12,
    UDS_NRC_IncorrectMessageLengthOrInvalidFormat = 0x13,
    UDS_NRC_ResponseTooLong = 0x14,
    /* 0x15至0x20由ISO 14229-1保留。 */
    UDS_NRC_BusyRepeatRequest = 0x21,
    UDS_NRC_ConditionsNotCorrect = 0x22,
    UDS_NRC_RequestSequenceError = 0x24,
    UDS_NRC_NoResponseFromSubnetComponent = 0x25,
    UDS_NRC_FailurePreventsExecutionOfRequestedAction = 0x26,
    /* 0x27至0x30由ISO 14229-1保留。 */
    UDS_NRC_RequestOutOfRange = 0x31,
    /* 0x32由ISO 14229-1保留。 */
    UDS_NRC_SecurityAccessDenied = 0x33,
    UDS_NRC_AuthenticationRequired = 0x34,
    UDS_NRC_InvalidKey = 0x35,
    UDS_NRC_ExceedNumberOfAttempts = 0x36,
    UDS_NRC_RequiredTimeDelayNotExpired = 0x37,
    UDS_NRC_SecureDataTransmissionRequired = 0x38,
    UDS_NRC_SecureDataTransmissionNotAllowed = 0x39,
    UDS_NRC_SecureDataVerificationFailed = 0x3A,
    /* 0x3B至0x4F由ISO 14229-1保留。 */
    UDS_NRC_CertficateVerificationFailedInvalidTimePeriod = 0x50,
    UDS_NRC_CertficateVerificationFailedInvalidSignature = 0x51,
    UDS_NRC_CertficateVerificationFailedInvalidChainOfTrust = 0x52,
    UDS_NRC_CertficateVerificationFailedInvalidType = 0x53,
    UDS_NRC_CertficateVerificationFailedInvalidFormat = 0x54,
    UDS_NRC_CertficateVerificationFailedInvalidContent = 0x55,
    UDS_NRC_CertficateVerificationFailedInvalidScope = 0x56,
    UDS_NRC_CertficateVerificationFailedInvalidCertificate = 0x57,
    UDS_NRC_OwnershipVerificationFailed = 0x58,
    UDS_NRC_ChallengeCalculationFailed = 0x59,
    UDS_NRC_SettingAccessRightsFailed = 0x5A,
    UDS_NRC_SessionKeyCreationOrDerivationFailed = 0x5B,
    UDS_NRC_ConfigurationDataUsageFailed = 0x5C,
    UDS_NRC_DeAuthenticationFailed = 0x5D,
    /* 0x5E至0x6F由ISO 14229-1保留。 */
    UDS_NRC_UploadDownloadNotAccepted = 0x70,
    UDS_NRC_TransferDataSuspended = 0x71,
    UDS_NRC_GeneralProgrammingFailure = 0x72,
    UDS_NRC_WrongBlockSequenceCounter = 0x73,
    /* 0x74至0x77由ISO 14229-1保留。 */
    UDS_NRC_RequestCorrectlyReceived_ResponsePending = 0x78,
    /* 0x79至0x7D由ISO 14229-1保留。 */
    UDS_NRC_SubFunctionNotSupportedInActiveSession = 0x7E,
    UDS_NRC_ServiceNotSupportedInActiveSession = 0x7F,
    /* 0x80由ISO 14229-1保留。 */
    UDS_NRC_RpmTooHigh = 0x81,
    UDS_NRC_RpmTooLow = 0x82,
    UDS_NRC_EngineIsRunning = 0x83,
    UDS_NRC_EngineIsNotRunning = 0x84,
    UDS_NRC_EngineRunTimeTooLow = 0x85,
    UDS_NRC_TemperatureTooHigh = 0x86,
    UDS_NRC_TemperatureTooLow = 0x87,
    UDS_NRC_VehicleSpeedTooHigh = 0x88,
    UDS_NRC_VehicleSpeedTooLow = 0x89,
    UDS_NRC_ThrottlePedalTooHigh = 0x8A,
    UDS_NRC_ThrottlePedalTooLow = 0x8B,
    UDS_NRC_TransmissionRangeNotInNeutral = 0x8C,
    UDS_NRC_TransmissionRangeNotInGear = 0x8D,
    /* 0x8E由ISO 14229-1保留。 */
    UDS_NRC_BrakeSwitchNotClosed = 0x8F,
    UDS_NRC_ShifterLeverNotInPark = 0x90,
    UDS_NRC_TorqueConverterClutchLocked = 0x91,
    UDS_NRC_VoltageTooHigh = 0x92,
    UDS_NRC_VoltageTooLow = 0x93,
    UDS_NRC_ResourceTemporarilyNotAvailable = 0x94,

    /* 0x95至0xEF保留给特定“条件不正确”场景。 */
    /* 0xF0至0xFE为整车制造商自定义的“条件不正确”范围。 */
    /* 0xFF由ISO/SAE保留。 */

    /* 以下为库内部使用的扩展错误，不是ISO标准NRC。 */
    UDS_ERR_TIMEOUT = 0x100,      /**< 请求在P2或P2*等待期内超时。 */
    UDS_ERR_DID_MISMATCH,         /**< 响应DID与请求DID不一致。 */
    UDS_ERR_SID_MISMATCH,         /**< 响应SID与请求SID不匹配。 */
    UDS_ERR_SUBFUNCTION_MISMATCH, /**< 响应子功能与请求子功能不匹配。 */
    UDS_ERR_TPORT,                /**< 传输层失败；应结合具体端口错误进一步判断。 */
    UDS_ERR_RESP_TOO_SHORT,       /**< 响应PDU长度不足，无法解析必填字段。 */
    UDS_ERR_BUFSIZ,               /**< 调用方或库内缓冲区容量不足。 */
    UDS_ERR_INVALID_ARG,          /**< 调用函数时提供了无效参数。 */
    UDS_ERR_BUSY,                 /**< 客户端正处理上一事务，不能开始新请求。 */
    UDS_ERR_MISUSE,               /**< 调用顺序或对象初始化方式不符合库接口约定。 */
} UDSErr_t;

/* ISO 14229-1:2020表25：0x10诊断会话子功能。 */
#define UDS_LEV_DS_DS 01    /**< 默认会话。 */
#define UDS_LEV_DS_PRGS 02  /**< 编程会话。 */
#define UDS_LEV_DS_EXTDS 03 /**< 扩展诊断会话。 */
#define UDS_LEV_DS_SSDS 04  /**< 安全系统诊断会话。 */

/**
 * @brief 定义0x11 ECUReset服务的resetType子功能。
 * @note 数值来自ISO 14229-1:2020表34，用于通知ECU应采用的复位方式。
 */
#define UDS_LEV_RT_HR 01      /**< 硬复位。 */
#define UDS_LEV_RT_KOFFONR 02 /**< 点火关闭再开启式复位。 */
#define UDS_LEV_RT_SR 03      /**< 软件复位。 */
#define UDS_LEV_RT_ERPSD 04   /**< 使能快速断电。 */
#define UDS_LEV_RT_DRPSD 05   /**< 禁用快速断电。 */

/**
 * @brief 定义0x28 CommunicationControl服务的controlType子功能。
 * @note 数值来自ISO 14229-1:2020表54，用于控制接收和发送方向。
 */
#define UDS_LEV_CTRLTP_ERXTX 0  /**< 允许接收和发送。 */
#define UDS_LEV_CTRLTP_ERXDTX 1 /**< 允许接收、禁止发送。 */
#define UDS_LEV_CTRLTP_DRXETX 2 /**< 禁止接收、允许发送。 */
#define UDS_LEV_CTRLTP_DRXTX 3  /**< 禁止接收和发送。 */

/**
 * @brief 定义0x28 CommunicationControl服务的communicationType位组合。
 * @note 数值来自ISO 14229-1:2020表B.1，指出控制对象是普通通信还是网络管理通信。
 */
#define UDS_CTP_NCM 1       /**< 普通通信报文。 */
#define UDS_CTP_NWMCM 2     /**< 网络管理通信报文。 */
#define UDS_CTP_NWMCM_NCM 3 /**< 普通通信与网络管理通信报文。 */

/**
 * @brief 定义0x31 RoutineControl服务的routineControlType子功能。
 */
#define UDS_LEV_RCTP_STR 1  /**< 启动例程。 */
#define UDS_LEV_RCTP_STPR 2 /**< 停止例程。 */
#define UDS_LEV_RCTP_RRR 3  /**< 请求例程结果。 */

/**
 * @brief 定义0x38 RequestFileTransfer服务使用的modeOfOperation参数。
 * @note 数值来自ISO 14229-1:2020表G.1，指定文件操作类型。
 */
#define UDS_MOOP_ADDFILE 1  /**< 添加文件。 */
#define UDS_MOOP_DELFILE 2  /**< 删除文件。 */
#define UDS_MOOP_REPLFILE 3 /**< 替换文件。 */
#define UDS_MOOP_RDFILE 4   /**< 读取文件。 */
#define UDS_MOOP_RDDIR 5    /**< 读取目录。 */
#define UDS_MOOP_RSFILE 6   /**< 恢复中断的文件传输。 */

/**
 * @brief 定义0x85 DTC设置控制服务的dtcSettingType子功能。
 * @note 子功能数值来自ISO 14229-1:2020表128。
 */
#define LEV_DTCSTP_ON 1
#define LEV_DTCSTP_OFF 2

/* ISO 14229-1:2013表2：支持的诊断服务SID最大编号。 */
#define UDS_MAX_DIAGNOSTIC_SERVICES 0x7F

#define UDS_RESPONSE_SID_OF(request_sid) ((request_sid) + 0x40)
#define UDS_REQUEST_SID_OF(response_sid) ((response_sid) - 0x40)

#define UDS_NEG_RESP_LEN 3U
#define UDS_0X10_REQ_LEN 2U
#define UDS_0X10_RESP_LEN 6U
#define UDS_0X11_REQ_MIN_LEN 2U
#define UDS_0X11_RESP_BASE_LEN 2U
#define UDS_0X23_REQ_MIN_LEN 4U
#define UDS_0X23_RESP_BASE_LEN 1U
#define UDS_0X22_RESP_BASE_LEN 1U
#define UDS_0X27_REQ_BASE_LEN 2U
#define UDS_0X27_RESP_BASE_LEN 2U
#define UDS_0X28_REQ_BASE_LEN 3U
#define UDS_0X28_RESP_LEN 2U
#define UDS_0X2E_REQ_BASE_LEN 3U
#define UDS_0X2E_REQ_MIN_LEN 4U
#define UDS_0X2E_RESP_LEN 3U
#define UDS_0X31_REQ_MIN_LEN 4U
#define UDS_0X31_RESP_MIN_LEN 4U
#define UDS_0X34_REQ_BASE_LEN 3U
#define UDS_0X34_RESP_BASE_LEN 2U
#define UDS_0X35_REQ_BASE_LEN 3U
#define UDS_0X35_RESP_BASE_LEN 2U
#define UDS_0X36_REQ_BASE_LEN 2U
#define UDS_0X36_RESP_BASE_LEN 2U
#define UDS_0X37_REQ_BASE_LEN 1U
#define UDS_0X37_RESP_BASE_LEN 1U
#define UDS_0X38_REQ_BASE_LEN 4U
#define UDS_0X38_RESP_BASE_LEN 3U
#define UDS_0X3E_REQ_MIN_LEN 2U
#define UDS_0X3E_REQ_MAX_LEN 2U
#define UDS_0X3E_RESP_LEN 2U
#define UDS_0X85_REQ_BASE_LEN 2U
#define UDS_0X85_RESP_LEN 2U

enum UDSDiagnosticServiceId {
    kSID_DIAGNOSTIC_SESSION_CONTROL = 0x10,
    kSID_ECU_RESET = 0x11,
    kSID_CLEAR_DIAGNOSTIC_INFORMATION = 0x14,
    kSID_READ_DTC_INFORMATION = 0x19,
    kSID_READ_DATA_BY_IDENTIFIER = 0x22,
    kSID_READ_MEMORY_BY_ADDRESS = 0x23,
    kSID_READ_SCALING_DATA_BY_IDENTIFIER = 0x24,
    kSID_SECURITY_ACCESS = 0x27,
    kSID_COMMUNICATION_CONTROL = 0x28,
    kSID_READ_PERIODIC_DATA_BY_IDENTIFIER = 0x2A,
    kSID_DYNAMICALLY_DEFINE_DATA_IDENTIFIER = 0x2C,
    kSID_WRITE_DATA_BY_IDENTIFIER = 0x2E,
    kSID_INPUT_CONTROL_BY_IDENTIFIER = 0x2F,
    kSID_ROUTINE_CONTROL = 0x31,
    kSID_REQUEST_DOWNLOAD = 0x34,
    kSID_REQUEST_UPLOAD = 0x35,
    kSID_TRANSFER_DATA = 0x36,
    kSID_REQUEST_TRANSFER_EXIT = 0x37,
    kSID_REQUEST_FILE_TRANSFER = 0x38,
    kSID_WRITE_MEMORY_BY_ADDRESS = 0x3D,
    kSID_TESTER_PRESENT = 0x3E,
    kSID_ACCESS_TIMING_PARAMETER = 0x83,
    kSID_SECURED_DATA_TRANSMISSION = 0x84,
    kSID_CONTROL_DTC_SETTING = 0x85,
    kSID_RESPONSE_ON_EVENT = 0x86,
};








#ifndef UDS_ASSERT
#include <assert.h>
#define UDS_ASSERT(x) assert(x)
#endif

/**
 * @brief 在32位毫秒计数自然回绕条件下判断时间a是否晚于时间b。
 * @Pro UDS的P2、P2*、S3和安全延迟计时器均使用uint32_t，直接比较a>b会在Tick回绕后失效。本函数通过
 * 有符号差值保留半个计数周期内的先后关系，供客户端、服务器和Mock共用。
 * 1. 计算b减a的无符号差；
 * 2. 将差值解释为有符号32位数；
 * 3. 结果为负表示a已经越过b；
 * 4. 不访问或修改任何全局状态。
 * @param a 当前或待比较时间点。
 * @param b 截止时间点。
 * @return true表示a在b之后；false表示尚未到达或相等。
 */
static inline bool UDSTimeAfter(uint32_t a, uint32_t b) {
    return ((int32_t)((int32_t)(b) - (int32_t)(a)) < 0);
}

/**
 * @brief 返回库使用的单调毫秒时基。
 * @Pro 客户端P2/P2*、服务器S3以及ISO-TP端口超时均以该时基为依据。嵌入式项目可通过
 * UDS_CUSTOM_MILLIS替换默认实现，使库与HAL_GetTick或RTOS时钟保持一致。
 * @return 自系统启动或平台规定起点开始累计的当前毫秒数。
 */
uint32_t UDSMillis(void);
/** 判断0x27安全访问子功能是否处于ISO保留范围。 */
bool UDSSecurityAccessLevelIsReserved(uint8_t securityLevel);
/** 将UDSErr_t或NRC转换为静态可读字符串。 */
const char *UDSErrToStr(UDSErr_t err);
/** 将UDSEvent_t转换为静态可读字符串。 */
const char *UDSEvtToStr(UDSEvent_t evt);




/**
 * @brief 定义库调试、联调和单元测试使用的日志接口。
 * @Pro 日志接口借鉴ESP-IDF的分级输出形式，但不依赖ESP-IDF。量产Bootloader默认可关闭日志，
 * 避免格式化输出占用Flash、栈空间或阻塞诊断时序。
 */






typedef enum {
    UDS_LOG_NONE,    /**< 不输出日志。 */
    UDS_LOG_ERROR,   /**< 只输出错误。 */
    UDS_LOG_WARN,    /**< 输出警告和错误。 */
    UDS_LOG_INFO,    /**< 输出信息、警告和错误。 */
    UDS_LOG_DEBUG,   /**< 输出调试、信息、警告和错误。 */
    UDS_LOG_VERBOSE, /**< 输出全部详细日志。 */
} UDS_LogLevel_t;

#ifndef UDS_LOG_LEVEL
#define UDS_LOG_LEVEL UDS_LOG_NONE
#endif

#if UDS_CONFIG_LOG_COLORS
#define UDS_LOG_COLOR_BLACK "30"
#define UDS_LOG_COLOR_RED "31"
#define UDS_LOG_COLOR_GREEN "32"
#define UDS_LOG_COLOR_BROWN "33"
#define UDS_LOG_COLOR_BLUE "34"
#define UDS_LOG_COLOR_PURPLE "35"
#define UDS_LOG_COLOR_CYAN "36"
#define LOG_COLOR(COLOR) "\033[0;" COLOR "m"
#define LOG_BOLD(COLOR) "\033[1;" COLOR "m"
#define UDS_LOG_RESET_COLOR "\033[0m"
#define UDS_LOG_COLOR_E LOG_COLOR(UDS_LOG_COLOR_RED)
#define UDS_LOG_COLOR_W LOG_COLOR(UDS_LOG_COLOR_BROWN)
#define UDS_LOG_COLOR_I LOG_COLOR(UDS_LOG_COLOR_GREEN)
#define UDS_LOG_COLOR_D
#define UDS_LOG_COLOR_V
#else /* UDS_CONFIG_LOG_COLORS：关闭ANSI颜色转义序列。 */
#define UDS_LOG_COLOR_E
#define UDS_LOG_COLOR_W
#define UDS_LOG_COLOR_I
#define UDS_LOG_COLOR_D
#define UDS_LOG_COLOR_V
#define UDS_LOG_RESET_COLOR
#endif /* UDS_CONFIG_LOG_COLORS */

#define UDS_LOG_FORMAT(letter, format)                                                             \
    UDS_LOG_COLOR_##letter #letter " (%" PRIu32 ") %s: " format UDS_LOG_RESET_COLOR "\n"

#define UDS_LOG_AT_LEVEL(level, tag, format, ...)                                                  \
    do {                                                                                           \
        if (level == UDS_LOG_ERROR) {                                                              \
            UDS_LogWrite(UDS_LOG_ERROR, tag, UDS_LOG_FORMAT(E, format), UDSMillis(), tag,          \
                         ##__VA_ARGS__);                                                           \
        } else if (level == UDS_LOG_WARN) {                                                        \
            UDS_LogWrite(UDS_LOG_WARN, tag, UDS_LOG_FORMAT(W, format), UDSMillis(), tag,           \
                         ##__VA_ARGS__);                                                           \
        } else if (level == UDS_LOG_INFO) {                                                        \
            UDS_LogWrite(UDS_LOG_INFO, tag, UDS_LOG_FORMAT(I, format), UDSMillis(), tag,           \
                         ##__VA_ARGS__);                                                           \
        } else if (level == UDS_LOG_DEBUG) {                                                       \
            UDS_LogWrite(UDS_LOG_DEBUG, tag, UDS_LOG_FORMAT(D, format), UDSMillis(), tag,          \
                         ##__VA_ARGS__);                                                           \
        } else if (level == UDS_LOG_VERBOSE) {                                                     \
            UDS_LogWrite(UDS_LOG_VERBOSE, tag, UDS_LOG_FORMAT(V, format), UDSMillis(), tag,        \
                         ##__VA_ARGS__);                                                           \
        } else {                                                                                   \
            ;                                                                                      \
        }                                                                                          \
    } while (0)

#define UDS_LOG_AT_LEVEL_LOCAL(level, tag, format, ...)                                            \
    do {                                                                                           \
        if (UDS_LOG_LEVEL >= level)                                                                \
            UDS_LOG_AT_LEVEL(level, tag, format, ##__VA_ARGS__);                                   \
    } while (0)

#define UDS_LOGE(tag, format, ...) UDS_LOG_AT_LEVEL_LOCAL(UDS_LOG_ERROR, tag, format, ##__VA_ARGS__)
#define UDS_LOGW(tag, format, ...) UDS_LOG_AT_LEVEL_LOCAL(UDS_LOG_WARN, tag, format, ##__VA_ARGS__)
#define UDS_LOGI(tag, format, ...) UDS_LOG_AT_LEVEL_LOCAL(UDS_LOG_INFO, tag, format, ##__VA_ARGS__)
#define UDS_LOGD(tag, format, ...) UDS_LOG_AT_LEVEL_LOCAL(UDS_LOG_DEBUG, tag, format, ##__VA_ARGS__)
#define UDS_LOGV(tag, format, ...)                                                                 \
    UDS_LOG_AT_LEVEL_LOCAL(UDS_LOG_VERBOSE, tag, format, ##__VA_ARGS__)

#define UDS_LOG_SDU(tag, buffer, buff_len, info)                                                   \
    do {                                                                                           \
        if (UDS_LOG_LEVEL >= (UDS_LOG_DEBUG)) {                                                    \
            UDS_LogSDUInternal(UDS_LOG_DEBUG, tag, buffer, buff_len, info);                        \
        }                                                                                          \
    } while (0)

#if defined(__GNUC__) || defined(__clang__)
#define UDS_PRINTF_FORMAT(fmt_index, first_arg)                                                    \
    __attribute__((format(printf, fmt_index, first_arg)))
#else
#define UDS_PRINTF_FORMAT(fmt_index, first_arg)
#endif

void UDS_LogWrite(UDS_LogLevel_t level, const char *tag, const char *format, ...)
    UDS_PRINTF_FORMAT(3, 4);
void UDS_LogSDUInternal(UDS_LogLevel_t level, const char *tag, const uint8_t *buffer,
                        size_t buff_len, UDSSDU_t *info);









#define UDS_SUPPRESS_POS_RESP 0x1  /**< 请求中置位“抑制肯定响应”位。 */
#define UDS_FUNCTIONAL 0x2         /**< 以功能寻址而非物理寻址发送请求。 */
#define UDS_IGNORE_SRV_TIMINGS 0x8 /**< 不采用服务器在0x10响应中声明的P2/P2*。 */

/** 客户端完整状态机对象；调用UDSClientInit后再绑定tp与fn。 */
typedef struct UDSClient {
    uint16_t p2_ms;      /**< 普通肯定/否定响应的P2等待时间，单位ms。 */
    uint32_t p2_star_ms; /**< 收到0x78后使用的扩展P2*等待时间，单位ms。 */
    UDSTp_t *tp;         /**< 已绑定的传输层基类，负责PDU收发。 */

    uint32_t p2_timer; /**< 当前请求等待响应的绝对截止Tick。 */
    uint8_t state;      /**< 私有客户端请求状态机编号，仅由changeState维护。 */

    uint8_t options;          /**< 下一条请求可设置的寻址与响应选项。 */
    uint8_t defaultOptions;   /**< 空闲时恢复给options的默认选项。 */
    uint8_t _options_copy;    /**< 请求提交瞬间冻结的选项，防止事务中被外部改写。 */

    int (*fn)(struct UDSClient *client, UDSEvent_t evt, void *ev_data); /**< 客户端事件回调。 */
    void *fn_data; /**< 由调用方持有并供回调关联的私有上下文。 */

    uint16_t recv_size; /**< recv_buf中当前完整响应的有效字节数。 */
    uint16_t send_size; /**< send_buf中当前待发送请求的有效字节数。 */
    uint8_t recv_buf[UDS_CLIENT_RECV_BUF_SIZE]; /**< 接收传输层完整PDU的固定缓冲区。 */
    uint8_t send_buf[UDS_CLIENT_SEND_BUF_SIZE]; /**< 组装下一条UDS请求的固定缓冲区。 */
} UDSClient_t;

/** 0x27肯定响应的零拷贝解析结果，指针在客户端接收缓冲区被覆盖前有效。 */
struct SecurityAccessResponse {
    uint8_t securityAccessType; /**< 服务器回显的安全访问子功能。 */
    const uint8_t *securitySeed; /**< 指向recv_buf中Seed首字节；无Seed时为NULL。 */
    uint16_t securitySeedLength; /**< securitySeed的有效字节数。 */
};

/** 0x34肯定响应的传输块长度协商结果。 */
struct RequestDownloadResponse {
    size_t maxNumberOfBlockLength; /**< 单个TransferData请求允许的最大总长度。 */
};

/** 0x31肯定响应的例程标识及可选状态记录视图。 */
struct RoutineControlResponse {
    uint8_t routineControlType; /**< 回显的例程控制子功能。 */
    uint16_t routineIdentifier; /**< 大端解析得到的16位例程标识符。 */
    const uint8_t *routineStatusRecord; /**< 指向recv_buf中状态记录；无记录时为NULL。 */
    uint16_t routineStatusRecordLength; /**< 状态记录长度。 */
};

/** 描述一个期望从0x22响应中解包的DID及其目标存储。 */
typedef struct {
    uint16_t did; /**< 期望按请求顺序出现的DID。 */
    uint16_t len; /**< 该DID数据记录的预期长度。 */
    void *data; /**< 业务层目标缓冲区。 */
    void *(*UnpackFn)(void *dst, const void *src, size_t n); /**< 可选数据解包/字节序转换回调。 */
} UDSRDBIVar_t;

/** 初始化客户端状态和默认P2/P2*定时参数；client不能为空。 */
UDSErr_t UDSClientInit(UDSClient_t *client);
/** 推进客户端收发事务、超时判断和回调分派；应在主循环中周期调用。 */
UDSErr_t UDSClientPoll(UDSClient_t *client);
/** 将已完整组装的原始UDS PDU提交为一次客户端事务。 */
UDSErr_t UDSSendBytes(UDSClient_t *client, const uint8_t *data, uint16_t size);
/** 组装并发送0x11 ECUReset；type为ISO定义的resetType。 */
UDSErr_t UDSSendECUReset(UDSClient_t *client, uint8_t type);
/** 组装并发送0x10 DiagnosticSessionControl；mode为目标会话子功能。 */
UDSErr_t UDSSendDiagSessCtrl(UDSClient_t *client, uint8_t mode);
/** 组装并发送0x27 SecurityAccess；data保存请求Seed或Key附加数据。 */
UDSErr_t UDSSendSecurityAccess(UDSClient_t *client, uint8_t level, uint8_t *data, uint16_t size);
/** 组装并发送0x28 CommunicationControl；ctrl和comm分别指定控制类型与通信类型。 */
UDSErr_t UDSSendCommCtrl(UDSClient_t *client, uint8_t ctrl, uint8_t comm);
/** 组装并发送0x22 ReadDataByIdentifier；didList按请求顺序给出一个或多个DID。 */
UDSErr_t UDSSendRDBI(UDSClient_t *client, const uint16_t *didList,
                     const uint16_t numDataIdentifiers);
/** 组装并发送0x2E WriteDataByIdentifier；data为待写入的DID数据记录。 */
UDSErr_t UDSSendWDBI(UDSClient_t *client, uint16_t dataIdentifier, const uint8_t *data,
                     uint16_t size);
/** 发送0x3E TesterPresent，用于刷新服务器S3会话保持计时器。 */
UDSErr_t UDSSendTesterPresent(UDSClient_t *client);
/** 组装并发送0x31 RoutineControl；type指定启动、停止或读取例程结果。 */
UDSErr_t UDSSendRoutineCtrl(UDSClient_t *client, uint8_t type, uint16_t routineIdentifier,
                            const uint8_t *data, uint16_t size);

/** 组装并发送0x34 RequestDownload，声明目标地址、长度和数据格式。 */
UDSErr_t UDSSendRequestDownload(UDSClient_t *client, uint8_t dataFormatIdentifier,
                                uint8_t addressAndLengthFormatIdentifier, size_t memoryAddress,
                                size_t memorySize);

/** 组装并发送0x35 RequestUpload，声明源地址、长度和数据格式。 */
UDSErr_t UDSSendRequestUpload(UDSClient_t *client, uint8_t dataFormatIdentifier,
                              uint8_t addressAndLengthFormatIdentifier, size_t memoryAddress,
                              size_t memorySize);
/** 组装并发送0x36 TransferData；blockSequenceCounter应与服务器期望序号一致。 */
UDSErr_t UDSSendTransferData(UDSClient_t *client, uint8_t blockSequenceCounter,
                             const uint16_t blockLength, const uint8_t *data, uint16_t size);
/** 从文件流读取一块数据并发送0x36；用于主机端大镜像传输。 */
UDSErr_t UDSSendTransferDataStream(UDSClient_t *client, uint8_t blockSequenceCounter,
                                   const uint16_t blockLength, FILE *fd);
/** 发送0x37 RequestTransferExit，结束当前下载或上传事务。 */
UDSErr_t UDSSendRequestTransferExit(UDSClient_t *client);

/** 组装并发送0x38 RequestFileTransfer；用于文件添加、删除、读取等操作。 */
UDSErr_t UDSSendRequestFileTransfer(UDSClient_t *client, uint8_t mode, const char *filePath,
                                    uint8_t dataFormatIdentifier, uint8_t fileSizeParameterLength,
                                    size_t fileSizeUncompressed, size_t fileSizeCompressed);

/** 组装并发送0x85 ControlDTCSetting，控制DTC记录是否继续更新。 */
UDSErr_t UDSCtrlDTCSetting(UDSClient_t *client, uint8_t dtcSettingType,
                           uint8_t *dtcSettingControlOptionRecord, uint16_t len);
/** 按vars定义的DID顺序解析0x62响应，并复制到调用方目标缓冲区。 */
UDSErr_t UDSUnpackRDBIResponse(UDSClient_t *client, UDSRDBIVar_t *vars, uint16_t numVars);
/** 解析0x67 SecurityAccess肯定响应并返回Seed视图。 */
UDSErr_t UDSUnpackSecurityAccessResponse(const UDSClient_t *client,
                                         struct SecurityAccessResponse *resp);
/** 解析0x74 RequestDownload肯定响应中的maxNumberOfBlockLength。 */
UDSErr_t UDSUnpackRequestDownloadResponse(const UDSClient_t *client,
                                          struct RequestDownloadResponse *resp);
/** 解析0x71 RoutineControl肯定响应中的例程标识和状态记录视图。 */
UDSErr_t UDSUnpackRoutineControlResponse(const UDSClient_t *client,
                                         struct RoutineControlResponse *resp);

/** 保存后续0x34下载请求参数，供客户端分块传输流程复用。 */
UDSErr_t UDSConfigDownload(UDSClient_t *client, uint8_t dataFormatIdentifier,
                           uint8_t addressAndLengthFormatIdentifier, size_t memoryAddress,
                           size_t memorySize, FILE *fd);









/**
 * @brief 保存服务器正在处理的一条UDS请求及其待发送响应。
 * @Pro UDSServerPoll在接收、分派和发送之间跨多个主循环周期工作，必须把原始PDU、响应PDU和寻址信息
 * 作为一个整体保存。本结构只由服务器状态机维护，业务回调通过参数结构访问受控字段而不直接改写长度。
 */
typedef struct {
    uint8_t recv_buf[UDS_SERVER_RECV_BUF_SIZE]; /**< 当前请求的完整PDU缓冲区。 */
    uint8_t send_buf[UDS_SERVER_SEND_BUF_SIZE]; /**< 当前响应的组装缓冲区。 */
    size_t recv_len; /**< recv_buf中当前有效请求长度。 */
    size_t send_len; /**< send_buf中待发送响应长度，零表示抑制响应。 */
    size_t send_buf_size; /**< send_buf实际可用容量，供safe_copy边界检查。 */
    UDSSDU_t info; /**< 本次请求从传输层带来的寻址上下文。 */
} UDSReq_t;

/** UDS服务器运行状态；调用UDSServerInit后绑定tp与fn，再由UDSServerPoll持续推进。 */
typedef struct UDSServer {
    UDSTp_t *tp; /**< 已绑定的传输层基类。 */
    UDSErr_t (*fn)(struct UDSServer *srv, UDSEvent_t event, void *arg); /**< 项目UDS业务回调。 */
    void *fn_data; /**< 调用方为业务回调保留的私有上下文。 */

    /** 服务器在当前诊断会话中承诺的时间参数，单位均为毫秒。 */
    uint16_t p2_ms;      /**< 正常响应允许使用的P2_server_max。 */
    uint32_t p2_star_ms; /**< 发送0x78后允许使用的扩展P2*_server_max。 */
    uint16_t s3_ms;      /**< 无诊断活动后退出非默认会话的S3超时。 */

    uint8_t ecuResetScheduled;            /**< 非零表示已接受0x11，等待安排实际复位。 */
    uint32_t ecuResetTimer;               /**< 等待肯定响应发送完毕后才允许复位的截止Tick。 */
    uint32_t p2_timer;                    /**< 限制服务器响应节奏的P2截止Tick。 */
    uint32_t s3_session_timeout_timer;    /**< 当前诊断会话的S3绝对超时Tick。 */
    uint32_t sec_access_auth_fail_timer;  /**< 0x27认证失败后的再次受理截止Tick，用于限速。 */
    uint32_t sec_access_boot_delay_timer; /**< 上电后限制0x27请求的截止Tick，用于抗暴力尝试。 */

    /** 0x36处理需要维护的传输事务状态，符合ISO 14229-1对块序号的规定。 */
    bool xferIsActive; /**< true表示0x34/0x35已经建立且尚未由0x37结束的传输。 */
    uint8_t xferBlockSequenceCounter; /**< 下一条0x36应接收或发送的块序号；初值为0x01。 */
    size_t xferTotalBytes;  /**< 0x34/0x35协商的总传输字节数。 */
    size_t xferByteCounter; /**< 已累计完成的传输字节数。 */
    size_t xferBlockLength; /**< 最近协商的单块长度，供0x36接口使用。 */

    uint8_t sessionType;   /**< 当前0x10诊断会话类型。 */
    uint8_t securityLevel; /**< 当前0x27已解锁安全级别。 */

    bool RCRRP;             /**< 已正确接收请求，但响应尚未完成 */
    bool requestInProgress; /**<表示服务器正在为刚收到的请求准备响应，尚未结束这一轮请求处理。 */

    /**
     * @brief 表示服务器暂不接受新的ISO-TP请求数据。
     * @Pro ISO 14229规定服务器在响应挂起或禁止接收/发送的条件下不能继续处理新请求。
     * 该标志置位时UDSServerPoll不从传输层取新PDU，避免新请求覆盖正在处理的事务。
     */
    bool notReadyToReceive;

    UDSReq_t r; /**< 当前正在处理的请求/响应上下文。 */
} UDSServer_t;

typedef struct {
    const uint8_t type;  /**< Tester请求的目标诊断会话类型。 */
    uint16_t p2_ms;      /**< 业务层可选覆盖的P2_server_max，零表示保持默认。 */
    uint32_t p2_star_ms; /**< 业务层可选覆盖的P2*_server_max，零表示保持默认。 */
} UDSDiagSessCtrlArgs_t;

typedef struct {
    const uint8_t type; /**< Tester请求的0x11复位类型。 */
    uint32_t powerDownTimeMillis; /**< 肯定响应后等待该时长再触发UDS_EVT_DoScheduledReset。 */
} UDSECUResetArgs_t;

typedef struct {
    const uint16_t dataId; /**< 0x22 ReadDataByIdentifier请求的DID。 */
    uint8_t (*copy)(UDSServer_t *srv, const void *src,
                    uint16_t count); /**< 把业务数据复制到响应缓冲区的受边界检查回调。 */
} UDSRDBIArgs_t;

typedef struct {
    const void *memAddr; /**< 0x23请求读取的起始内存地址。 */
    const size_t memSize; /**< 从起始地址读取的字节数。 */
    uint8_t (*copy)(UDSServer_t *srv, const void *src,
                    uint16_t count); /**< 将指定内存内容复制到响应缓冲区的回调。 */
} UDSReadMemByAddrArgs_t;

typedef struct {
    uint8_t ctrlType; /**< 0x28控制类型，例如允许或禁止Rx/Tx。 */
    uint8_t commType; /**< 0x28通信类型，例如普通通信或网络管理通信。 */
} UDSCommCtrlArgs_t;

typedef struct {
    const uint8_t level;             /**< 请求Seed的安全访问级别。 */
    const uint8_t *const dataRecord; /**< 指向请求附加数据记录，可为NULL。 */
    const uint16_t len;              /**< dataRecord长度。 */
    uint8_t (*copySeed)(UDSServer_t *srv, const void *src,
                        uint16_t len); /**< 将业务层生成的Seed复制到肯定响应的回调。 */
} UDSSecAccessRequestSeedArgs_t;

typedef struct {
    const uint8_t level;      /**< 需要校验的安全级别。 */
    const uint8_t *const key; /**< Tester发送的Key首地址。 */
    const uint16_t len;       /**< Key长度。 */
} UDSSecAccessValidateKeyArgs_t;

typedef struct {
    const uint16_t dataId;     /**< 0x2E WriteDataByIdentifier请求的DID。 */
    const uint8_t *const data; /**< 待写入数据记录首地址。 */
    const uint16_t len;        /**< 数据记录长度。 */
} UDSWDBIArgs_t;

typedef struct {
    const uint8_t ctrlType;      /**< 0x31例程控制子功能。 */
    const uint16_t id;           /**< 16位例程标识符。 */
    const uint8_t *optionRecord; /**< 可选例程控制参数记录。 */
    const uint16_t len;          /**< optionRecord长度。 */
    uint8_t (*copyStatusRecord)(UDSServer_t *srv, const void *src,
                                uint16_t len); /**< 复制例程状态记录到响应的回调。 */
} UDSRoutineCtrlArgs_t;

typedef struct {
    const void *addr;                   /**< 0x34下载目标起始地址。 */
    const size_t size;                  /**< 期望下载的总字节数。 */
    const uint8_t dataFormatIdentifier; /**< 数据压缩/加密格式标识，0表示未指定。 */
    uint16_t maxNumberOfBlockLength;    /**< 响应给Tester的单条0x36最大总长度。 */
} UDSRequestDownloadArgs_t;

typedef struct {
    const void *addr;                   /**< 0x35上传源起始地址。 */
    const size_t size;                  /**< 期望上传的总字节数。 */
    const uint8_t dataFormatIdentifier; /**< 数据压缩/加密格式标识，0表示未指定。 */
    uint16_t maxNumberOfBlockLength;    /**< 响应给Tester的单条0x36最大总长度。 */
} UDSRequestUploadArgs_t;

typedef struct {
    const uint8_t *const data; /**< 当前0x36携带的数据块首地址。 */
    const uint16_t len;        /**< 数据块长度，不含SID和块序号。 */
    const uint16_t maxRespLen; /**< copyResponse最多允许写入的响应字节数。 */
    uint8_t (*copyResponse)(
        UDSServer_t *srv, const void *src,
        uint16_t len); /**< 可选回调：复制0x76响应附加数据。 */
} UDSTransferDataArgs_t;

typedef struct {
    const uint8_t *const data; /**< 0x37请求附加数据首地址。 */
    const uint16_t len;        /**< 请求附加数据长度。 */
    uint8_t (*copyResponse)(UDSServer_t *srv, const void *src,
                            uint16_t len); /**< 可选回调：复制0x77响应附加数据。 */
} UDSRequestTransferExitArgs_t;

typedef struct {
    const uint8_t modeOfOperation;      /**< 0x38文件操作类型。 */
    const uint16_t filePathLen;         /**< 文件路径字段长度。 */
    const uint8_t *filePath;            /**< 请求的文件路径及名称。 */
    const uint8_t dataFormatIdentifier; /**< 数据格式标识。 */
    const size_t fileSizeUnCompressed;  /**< 未压缩文件大小。 */
    const size_t fileSizeCompressed;    /**< 压缩后文件大小。 */
    uint16_t maxNumberOfBlockLength;    /**< 后续TransferData最大块长度。 */
} UDSRequestFileTransferArgs_t;

typedef struct {
    const uint16_t sid;          /**< 未内置服务的请求SID。 */
    const uint8_t *optionRecord; /**< SID之后的可选参数记录。 */
    const uint16_t len;          /**< optionRecord长度。 */
    uint8_t (*copyResponse)(UDSServer_t *srv, const void *src,
                            uint16_t len); /**< 可选回调：复制自定义肯定响应数据。 */
} UDSCustomArgs_t;

/** 初始化服务器默认时序和传输状态；调用方随后应绑定tp与fn。 */
UDSErr_t UDSServerInit(UDSServer_t *srv);
/** 周期处理接收PDU、服务分派、响应发送、P2与S3计时；应在主循环调用。 */
void UDSServerPoll(UDSServer_t *srv);

#if defined(UDS_TP_ISOTP_C)
#define ISO_TP_USER_SEND_CAN_ARG 1
#ifndef ISOTPC_CONFIG_H
#define ISOTPC_CONFIG_H

/* 接收端在一个FlowControl块内允许连续接收的最大CF数量；应与CAN驱动队列容量协调。 */
#define ISO_TP_DEFAULT_BLOCK_SIZE   8

/* STmin指定连续帧之间的最小发送间隔；0表示发送端无需额外等待。 */
#define ISO_TP_DEFAULT_ST_MIN_US    0

/* 接收端连续发送FC.Wait的最大次数，超过后发送端应终止本次传输。 */
#define ISO_TP_MAX_WFT_NUMBER       1

/* 多帧发送等待FC或多帧接收等待CF时使用的默认超时，单位微秒。 */
#define ISO_TP_DEFAULT_RESPONSE_TIMEOUT_US 100000

/* 是否默认把ISO-TP CAN帧填充到固定长度；取消注释后启用。 */
//#define ISO_TP_FRAME_PADDING

/* 启用ISO_TP_FRAME_PADDING时用于补齐未使用字节的固定数值。 */
#ifndef ISO_TP_FRAME_PADDING_VALUE
#define ISO_TP_FRAME_PADDING_VALUE 0xAA
#endif

/* 是否在isotp_user_send_can原型中附加端口私有上下文参数；由适配层决定。 */
//#define ISO_TP_USER_SEND_CAN_ARG

#endif // ISOTPC_CONFIG_H

#ifndef ISOTPC_USER_DEFINITIONS_H
#define ISOTPC_USER_DEFINITIONS_H

#include <stdint.h>

/**************************************************************
 * 编译器相关定义
 *************************************************************/
#ifdef __GNUC__
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define ISOTP_BYTE_ORDER_LITTLE_ENDIAN
#elif __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#else
#error "不支持的字节序"
#endif
#endif

/**************************************************************
 * 操作系统相关定义
 *************************************************************/
#ifdef _WIN32
#define snprintf _snprintf
#endif

#ifdef _WIN32
#include <windows.h>
#define ISOTP_BYTE_ORDER_LITTLE_ENDIAN
#define __builtin_bswap8  _byteswap_uint8
#define __builtin_bswap16 _byteswap_uint16
#define __builtin_bswap32 _byteswap_uint32
#define __builtin_bswap64 _byteswap_uint64
#endif

/**************************************************************
 * 库内部使用的定义
 *************************************************************/
#define ISOTP_RET_OK           0
#define ISOTP_RET_ERROR        -1
#define ISOTP_RET_INPROGRESS   -2
#define ISOTP_RET_OVERFLOW     -3
#define ISOTP_RET_WRONG_SN     -4
#define ISOTP_RET_NO_DATA      -5
#define ISOTP_RET_TIMEOUT      -6
#define ISOTP_RET_LENGTH       -7
#define ISOTP_RET_NOSPACE      -8

/* 回绕安全的时间比较：a在b之后时返回true。 */
#define IsoTpTimeAfter(a,b) ((int32_t)((int32_t)(b) - (int32_t)(a)) < 0)

/* 非法Block Size标记，用于表示尚未收到有效FlowControl。 */
#define ISOTP_INVALID_BS       0xFFFF

/* ISO-TP发送状态机的状态枚举。 */
typedef enum {
    ISOTP_SEND_STATUS_IDLE,
    ISOTP_SEND_STATUS_INPROGRESS,
    ISOTP_SEND_STATUS_ERROR,
} IsoTpSendStatusTypes;

/* ISO-TP接收状态机的状态枚举。 */
typedef enum {
    ISOTP_RECEIVE_STATUS_IDLE,
    ISOTP_RECEIVE_STATUS_INPROGRESS,
    ISOTP_RECEIVE_STATUS_FULL,
} IsoTpReceiveStatusTypes;

/* 经典CAN中ISO-TP PCI字段的位域描述；按CPU字节序分别定义。 */
#if defined(ISOTP_BYTE_ORDER_LITTLE_ENDIAN)
typedef struct {
    uint8_t reserve_1:4;
    uint8_t type:4;
    uint8_t reserve_2[7];
} IsoTpPciType;

typedef struct {
    uint8_t SF_DL:4;
    uint8_t type:4;
    uint8_t data[7];
} IsoTpSingleFrame;

typedef struct {
    uint8_t FF_DL_high:4;
    uint8_t type:4;
    uint8_t FF_DL_low;
    uint8_t data[6];
} IsoTpFirstFrame;

typedef struct {
    uint8_t SN:4;
    uint8_t type:4;
    uint8_t data[7];
} IsoTpConsecutiveFrame;

typedef struct {
    uint8_t FS:4;
    uint8_t type:4;
    uint8_t BS;
    uint8_t STmin;
    uint8_t reserve[5];
} IsoTpFlowControl;

#else

typedef struct {
    uint8_t type:4;
    uint8_t reserve_1:4;
    uint8_t reserve_2[7];
} IsoTpPciType;

/*
* 单帧格式：PCI低4位给出有效负载长度。
* +-------------------------+-----+
* | byte #0                 | ... |
* +-------------------------+-----+
* | nibble #0   | nibble #1 | ... |
* +-------------+-----------+ ... +
* | PCIType = 0 | SF_DL     | ... |
* +-------------+-----------+-----+
*/
typedef struct {
    uint8_t type:4;
    uint8_t SF_DL:4;
    uint8_t data[7];
} IsoTpSingleFrame;

/*
* 首帧格式：12位FF_DL声明完整多帧PDU长度。
* +-------------------------+-----------------------+-----+
* | byte #0                 | byte #1               | ... |
* +-------------------------+-----------+-----------+-----+
* | nibble #0   | nibble #1 | nibble #2 | nibble #3 | ... |
* +-------------+-----------+-----------+-----------+-----+
* | PCIType = 1 | FF_DL                             | ... |
* +-------------+-----------+-----------------------+-----+
*/
typedef struct {
    uint8_t type:4;
    uint8_t FF_DL_high:4;
    uint8_t FF_DL_low;
    uint8_t data[6];
} IsoTpFirstFrame;

/*
* 连续帧格式：SN用于检测丢帧、重复帧和乱序帧。
* +-------------------------+-----+
* | byte #0                 | ... |
* +-------------------------+-----+
* | nibble #0   | nibble #1 | ... |
* +-------------+-----------+ ... +
* | PCIType = 0 | SN        | ... |
* +-------------+-----------+-----+
*/
typedef struct {
    uint8_t type:4;
    uint8_t SN:4;
    uint8_t data[7];
} IsoTpConsecutiveFrame;

/*
* 流控帧格式：FS、BS和STmin共同约束发送端后续CF行为。
* +-------------------------+-----------------------+-----------------------+-----+
* | byte #0                 | byte #1               | byte #2               | ... |
* +-------------------------+-----------+-----------+-----------+-----------+-----+
* | nibble #0   | nibble #1 | nibble #2 | nibble #3 | nibble #4 | nibble #5 | ... |
* +-------------+-----------+-----------+-----------+-----------+-----------+-----+
* | PCIType = 1 | FS        | BS                    | STmin                 | ... |
* +-------------+-----------+-----------------------+-----------------------+-----+
*/
typedef struct {
    uint8_t type:4;
    uint8_t FS:4;
    uint8_t BS;
    uint8_t STmin;
    uint8_t reserve[5];
} IsoTpFlowControl;

#endif

typedef struct {
    uint8_t ptr[8];
} IsoTpDataArray;

typedef struct {
    union {
        IsoTpPciType          common;
        IsoTpSingleFrame      single_frame;
        IsoTpFirstFrame       first_frame;
        IsoTpConsecutiveFrame consecutive_frame;
        IsoTpFlowControl      flow_control;
        IsoTpDataArray        data_array;
    } as;
} IsoTpCanMessage;

/**************************************************************
 * ISO-TP协议专用定义
 *************************************************************/

/* PCI类型：用于识别一条ISO-TP CAN帧属于单帧、首帧、连续帧还是流控帧。 */
typedef enum {
    ISOTP_PCI_TYPE_SINGLE             = 0x0,
    ISOTP_PCI_TYPE_FIRST_FRAME        = 0x1,
    TSOTP_PCI_TYPE_CONSECUTIVE_FRAME  = 0x2,
    ISOTP_PCI_TYPE_FLOW_CONTROL_FRAME = 0x3
} IsoTpProtocolControlInformation;

/* FlowControl的FS取值：继续发送、等待或接收端缓冲区溢出。 */
typedef enum {
    PCI_FLOW_STATUS_CONTINUE = 0x0,
    PCI_FLOW_STATUS_WAIT     = 0x1,
    PCI_FLOW_STATUS_OVERFLOW = 0x2
} IsoTpFlowStatus;

/* ISO-TP网络层处理结果，用于记录超时、序号、流控和容量错误。 */
#define ISOTP_PROTOCOL_RESULT_OK            0
#define ISOTP_PROTOCOL_RESULT_TIMEOUT_A    -1
#define ISOTP_PROTOCOL_RESULT_TIMEOUT_BS   -2
#define ISOTP_PROTOCOL_RESULT_TIMEOUT_CR   -3
#define ISOTP_PROTOCOL_RESULT_WRONG_SN     -4
#define ISOTP_PROTOCOL_RESULT_INVALID_FS   -5
#define ISOTP_PROTOCOL_RESULT_UNEXP_PDU    -6
#define ISOTP_PROTOCOL_RESULT_WFT_OVRN     -7
#define ISOTP_PROTOCOL_RESULT_BUFFER_OVFLW -8
#define ISOTP_PROTOCOL_RESULT_ERROR        -9

#endif // ISOTPC_USER_DEFINITIONS_H
#ifndef ISOTPC_USER_H
#define ISOTPC_USER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 由端口实现的调试输出接口；量产系统可实现为空函数。 */
void isotp_user_debug(const char* message, ...);

/**
 * @brief 由端口实现的CAN帧发送接口。
 * @Pro ISO-TP只负责组装PCI和8字节N_PDU，不直接依赖特定CAN驱动。本回调由平台把数据
 * 提交到CAN控制器；控制器暂时无发送空间时必须返回ISOTP_RET_NOSPACE，使isotp_poll稍后重试。
 * @return 成功返回ISOTP_RET_OK；可重试的发送繁忙返回ISOTP_RET_NOSPACE；不可恢复失败返回ISOTP_RET_ERROR。
 */
int  isotp_user_send_can(const uint32_t arbitration_id,
                         const uint8_t* data, const uint8_t size
#if ISO_TP_USER_SEND_CAN_ARG
,void *arg
#endif                         
                         );

/**
 * @brief 由端口实现的单调微秒时基，用于STmin和ISO-TP超时判断。
 */
uint32_t isotp_user_get_us(void);

#ifdef __cplusplus
}
#endif

#endif // ISOTPC_USER_H


#ifndef ISOTPC_H
#define ISOTPC_H

#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
#include <stdint.h>

extern "C" {
#endif





/**
 * @brief 保存一条ISO-TP物理或功能链路的全部收发状态。
 * @Pro ISO-TP多帧发送和接收跨越多个CAN帧与轮询周期，需要同时保存缓冲区、序号、块计数、STmin和
 * 超时状态。本结构不拥有收发缓冲区内存，只记录调用方提供的地址；因此适合无动态内存的Bootloader。
 * 1. isotp_init_link清零并绑定收发缓冲区和默认仲裁ID；
 * 2. isotp_send/isotp_poll更新发送侧字段；
 * 3. isotp_on_can_message/isotp_receive更新接收侧字段；
 * 4. 上层只能通过公开API推进状态，避免直接破坏序号和计时器不变量。
 */
typedef struct IsoTpLink {
    uint32_t send_arbitration_id; /**< 当前PDU发送及后续CF使用的CAN仲裁ID。 */
    uint8_t *send_buffer; /**< 调用方提供的待发送完整PDU缓冲区。 */
    uint16_t send_buf_size; /**< send_buffer容量。 */
    uint16_t send_size; /**< 当前PDU总长度。 */
    uint16_t send_offset; /**< 已封装/发送的PDU偏移。 */
    uint8_t send_sn; /**< 下一条CF应使用的4位序号。 */
    uint16_t send_bs_remain; /**< 当前FlowControl块内剩余可发送CF数。 */
    uint32_t send_st_min_us; /**< 对端要求的CF最小间隔，单位us。 */
    uint8_t send_wtf_count; /**< 已收到的连续FC.Wait数量。 */
    uint32_t send_timer_st; /**< 下一条CF允许发送的绝对时间。 */
    uint32_t send_timer_bs; /**< 等待下一条FlowControl的绝对截止时间。 */
    int send_protocol_result; /**< 最近发送侧ISO-TP协议结果。 */
    uint8_t send_status; /**< ISO-TP发送状态机状态。 */
    uint32_t receive_arbitration_id; /**< 预留的接收仲裁ID记录字段。 */
    uint8_t *receive_buffer; /**< 调用方提供的重组后PDU缓冲区。 */
    uint16_t receive_buf_size; /**< receive_buffer容量。 */
    uint16_t receive_size; /**< FirstFrame声明的完整接收PDU长度。 */
    uint16_t receive_offset; /**< 已重组到receive_buffer中的字节数。 */
    uint8_t receive_sn; /**< 下一条期望CF的4位序号。 */
    uint8_t receive_bs_count; /**< 到再次发送CTS前还可接收的CF数量。 */
    uint32_t receive_timer_cr; /**< 等待下一条CF的N_Cr绝对截止时间。 */
    int receive_protocol_result; /**< 最近接收侧ISO-TP协议结果。 */
    uint8_t receive_status; /**< ISO-TP接收状态机状态。 */

#if defined(ISO_TP_USER_SEND_CAN_ARG)
    void *user_send_can_arg; /**< 透传给isotp_user_send_can的端口层私有上下文。 */
#endif
} IsoTpLink;

/**
 * @brief 初始化一条ISO-TP链路并绑定调用方提供的收发缓冲区。
 * @Pro 本函数只建立状态机上下文，不分配动态内存也不启动CAN硬件。调用方必须保证link、
 * sendbuf和recvbuf在链路使用期间持续有效，随后由isotp_send、isotp_on_can_message和isotp_poll推进收发。
 * @param link 用于收发数据的IsoTpLink实例。
 * @param sendid 向其他CAN节点发送数据时默认使用的仲裁ID。
 * @param sendbuf 保存待分段发送PDU的缓冲区地址。
 * @param sendbufsize 发送缓冲区容量，单位字节。
 * @param recvbuf 保存重组接收PDU的缓冲区地址。
 * @param recvbufsize 接收缓冲区容量，单位字节。
 */
void isotp_init_link(IsoTpLink *link, uint32_t sendid, 
                     uint8_t *sendbuf, uint16_t sendbufsize,
                     uint8_t *recvbuf, uint16_t recvbufsize);

/**
 * @brief 周期推进ISO-TP超时、FlowControl等待和连续帧发送。
 * @Pro 多帧ISO-TP依赖轮询而不是阻塞等待；主循环应持续调用本函数，以便在STmin到期时发送CF，
 * 并在N_Bs/N_Cr超时时终止无效事务。
 * @param link 要推进的IsoTpLink实例。
 */
void isotp_poll(IsoTpLink *link);

/**
 * @brief 接收一帧CAN数据并按PCI类型推进ISO-TP接收或发送状态。
 * @Pro 本函数会检查帧长度和PCI类型，再把SF、FF、CF或FC分派到对应处理路径。调用方应先完成
 * CAN标识符过滤，确保data属于该诊断链路。
 * @param link 用于收发数据的IsoTpLink实例。
 * @param data 从CAN控制器取得的数据区首地址。
 * @param len data的实际字节长度。
 */
void isotp_on_can_message(IsoTpLink *link, const uint8_t *data, uint8_t len);

/**
 * @brief 使用初始化时配置的默认仲裁ID发送一条ISO-TP PDU。
 * @Pro 7字节及以下PDU在本函数内直接发送单帧；超过7字节时先发送首帧，后续连续帧由isotp_poll
 * 在收到FlowControl且满足STmin后继续发送。payload长度最大为经典12位FF长度4095字节。
 * @param link 用于收发数据的IsoTpLink实例。
 * @param payload 待发送的完整上层PDU。
 * @param size payload长度，最大4095字节。
 * @return ISOTP_RET_OK、ISOTP_RET_INPROGRESS、ISOTP_RET_OVERFLOW，或端口发送接口返回的错误码。
 */
int isotp_send(IsoTpLink *link, const uint8_t payload[], uint16_t size);

/**
 * @brief 与isotp_send相同，但允许调用方为本次PDU显式指定仲裁ID。
 * @note 该接口通常用于功能寻址；ISO标准限定功能寻址仅支持单帧，因此超长PDU应由调用方拒绝。
 */
int isotp_send_with_id(IsoTpLink *link, uint32_t id, const uint8_t payload[], uint16_t size);

/**
 * @brief 取出已完整重组的ISO-TP PDU并复制给调用方。
 * @param link 用于收发数据的IsoTpLink实例。
 * @param payload 调用方提供的输出缓冲区。
 * @param payload_size 输出缓冲区容量。
 * @param out_size 输出实际复制的PDU长度。
 * @return 有完整PDU时返回ISOTP_RET_OK；尚无完整数据返回ISOTP_RET_NO_DATA；容量不足时返回相应错误。
 */
int isotp_receive(IsoTpLink *link, uint8_t *payload, const uint16_t payload_size, uint16_t *out_size);

#ifdef __cplusplus
}
#endif

#endif // ISOTPC_H

#endif


#if defined(UDS_TP_ISOTP_C)







/** 内置ISO-TP C与UDSTp之间的嵌入式适配器对象。 */
typedef struct {
    UDSTp_t hdl; /**< 必须位于首部，供UDS核心向下转换。 */
    IsoTpLink phys_link; /**< 物理寻址ISO-TP链路。 */
    IsoTpLink func_link; /**< 功能寻址ISO-TP链路。 */
    uint8_t send_buf[UDS_ISOTP_MTU]; /**< 两条链路复用的静态发送缓冲区。 */
    uint8_t recv_buf[UDS_ISOTP_MTU]; /**< ISO-TP重组使用的静态接收缓冲区。 */
    uint32_t phys_sa, phys_ta; /**< 物理链路本机源地址与对端目标地址。 */
    uint32_t func_sa, func_ta; /**< 功能链路本机源地址与对端目标地址。 */
} UDSISOTpC_t;

/** 初始化UDSISOTpC_t所需的物理和功能CAN寻址配置。 */
typedef struct {
    uint32_t source_addr; /**< 物理寻址本机源/接收地址。 */
    uint32_t target_addr; /**< 物理寻址对端目标地址。 */
    uint32_t source_addr_func; /**< 功能寻址本机源/接收地址。 */
    uint32_t target_addr_func; /**< 功能寻址对端目标地址。 */
} UDSISOTpCConfig_t;

/** 初始化纯C ISO-TP适配器，并绑定物理与功能寻址CAN地址。 */
UDSErr_t UDSISOTpCInit(UDSISOTpC_t *tp, const UDSISOTpCConfig_t *cfg);

/** 清理纯C ISO-TP适配器运行状态；不释放调用方静态对象。 */
void UDSISOTpCDeinit(UDSISOTpC_t *tp);

#endif




#if defined(UDS_TP_ISOTP_C_SOCKETCAN)




/** SocketCAN RAW与内置ISO-TP C之间的主机传输适配器对象。 */
typedef struct {
    UDSTp_t hdl; /**< 必须为首成员，供UDS核心使用。 */
    IsoTpLink phys_link; /**< 物理寻址ISO-TP链路。 */
    IsoTpLink func_link; /**< 功能寻址ISO-TP链路。 */
    uint8_t send_buf[UDS_ISOTP_MTU]; /**< 发送PDU静态缓冲区。 */
    uint8_t recv_buf[UDS_ISOTP_MTU]; /**< 接收重组静态缓冲区。 */
    int fd; /**< 已绑定的Linux CAN RAW套接字。 */
    uint32_t phys_sa, phys_ta; /**< 物理寻址源/目标CAN ID。 */
    uint32_t func_sa, func_ta; /**< 功能寻址源/目标CAN ID。 */
    char tag[16]; /**< 日志显示名称。 */
} UDSTpISOTpC_t;

/** 打开SocketCAN RAW接口并初始化内置ISO-TP C传输适配器。 */
UDSErr_t UDSTpISOTpCInit(UDSTpISOTpC_t *tp, const char *ifname, uint32_t source_addr,
                         uint32_t target_addr, uint32_t source_addr_func,
                         uint32_t target_addr_func);
/** 关闭SocketCAN RAW描述符并使适配器回到未初始化状态。 */
void UDSTpISOTpCDeinit(UDSTpISOTpC_t *tp);

#endif


#if defined(UDS_TP_ISOTP_SOCK)





/** Linux内核CAN_ISOTP套接字与UDSTp之间的适配器对象。 */
typedef struct {
    UDSTp_t hdl; /**< 必须为首成员的传输层基类。 */
    uint8_t recv_buf[UDS_ISOTP_MTU]; /**< 内核接收PDU的缓存空间。 */
    uint8_t send_buf[UDS_ISOTP_MTU]; /**< 预留的发送PDU缓存空间。 */
    size_t recv_len; /**< 最近接收PDU长度记录。 */
    UDSSDU_t recv_info; /**< 最近接收PDU的寻址信息。 */
    int phys_fd; /**< 物理寻址CAN_ISOTP套接字。 */
    int func_fd; /**< 功能寻址CAN_ISOTP套接字。 */
    uint32_t phys_sa, phys_ta; /**< 物理链路源/目标CAN ID。 */
    uint32_t func_sa, func_ta; /**< 功能链路源/目标CAN ID。 */
    char tag[16]; /**< 用于日志的角色名称。 */
} UDSTpIsoTpSock_t;

/** 以服务器角色打开Linux CAN_ISOTP套接字，绑定物理和功能接收地址。 */
UDSErr_t UDSTpIsoTpSockInitServer(UDSTpIsoTpSock_t *tp, const char *ifname, uint32_t source_addr,
                                  uint32_t target_addr, uint32_t source_addr_func);
/** 以客户端角色打开Linux CAN_ISOTP套接字，绑定Tester使用的发送和接收地址。 */
UDSErr_t UDSTpIsoTpSockInitClient(UDSTpIsoTpSock_t *tp, const char *ifname, uint32_t source_addr,
                                  uint32_t target_addr, uint32_t target_addr_func);
/** 关闭Linux CAN_ISOTP物理/功能套接字并清理对象。 */
void UDSTpIsoTpSockDeinit(UDSTpIsoTpSock_t *tp);

#endif


/**
 * @file isotp_mock.h
 * @brief 用于测试的进程内ISO 15765（ISO-TP）传输层实现。
 * @date 2023-10-21
 *
 */
#if defined(UDS_TP_ISOTP_MOCK)





/** 内存Mock网络中的一个虚拟UDS传输端点。 */
typedef struct ISOTPMock {
    UDSTp_t hdl; /**< 必须为首成员，直接交给UDS客户端或服务器。 */
    uint8_t recv_buf[UDS_TP_MTU]; /**< 等待测试代码消费的完整PDU。 */
    uint8_t send_buf[UDS_TP_MTU]; /**< 预留的虚拟发送缓冲区。 */
    size_t recv_len; /**< recv_buf当前有效长度，零表示空闲。 */
    UDSSDU_t recv_info; /**< 最近投递PDU的寻址信息。 */
    uint32_t sa_phys; /**< 物理寻址本端源地址。 */
    uint32_t ta_phys; /**< 物理寻址本端目标地址。 */
    uint32_t sa_func; /**< 功能寻址本端源地址。 */
    uint32_t ta_func; /**< 功能寻址本端目标地址。 */
    uint32_t send_tx_delay_ms; /**< 从排队到投递的模拟延迟。 */
    uint32_t send_buf_size; /**< 预留的模拟发送容量参数。 */
    char name[32]; /**< 日志和断言中显示的端点名称。 */
} ISOTPMock_t;

typedef struct {
    uint32_t sa_phys; // source address - physical messages are sent from this address
    uint32_t ta_phys; // target address - physical messages are sent to this address
    uint32_t sa_func; // source address - functional messages are sent from this address
    uint32_t ta_func; // target address - functional messages are sent to this address
} ISOTPMockArgs_t;

/**
 * @brief 创建一个连接到进程内Mock广播网络的虚拟传输端点。
 * @Pro Mock端点用于不依赖真实CAN硬件的客户端、服务器和异常路径测试。新端点默认能与同一进程中
 * 已注册的其他Mock端点按地址规则交换PDU；名称仅用于日志和断言定位。
 * @param name 可选端点名称；NULL时使用默认名称。
 * @param args 物理/功能寻址参数；NULL时使用默认地址配置。
 * @return 成功返回可作为UDSTp_t使用的端点指针；失败返回NULL。
 */
UDSTp_t *ISOTPMockNew(const char *name, ISOTPMockArgs_t *args);
void ISOTPMockFree(UDSTp_t *tp);

/**
 * @brief 将后续Mock网络报文记录写入指定文件。
 * @note 时间戳来自UDSMillis；同名文件会被覆盖。
 * @param filename 日志文件路径。
 */
void ISOTPMockLogToFile(const char *filename);
void ISOTPMockLogToStdout(void);

/**
 * @brief 清除全部Mock端点和排队报文，并关闭当前日志文件。
 */
void ISOTPMockReset(void);

#endif


#ifdef __cplusplus
}
#endif

#endif
