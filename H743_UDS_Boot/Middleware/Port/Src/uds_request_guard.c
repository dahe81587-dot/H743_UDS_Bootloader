#include "uds_request_guard.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */

/**
 * @brief 在iso14229分派业务服务前验证H743 Boot请求的完整长度合同。
 * @Pro 通用iso14229允许服务携带OEM参数，但本工程没有实现这些参数。若只检查最小长度，
 * 带尾随垃圾的复位、擦除或下载请求也可能执行动作。本函数作为构建桥安装的前置门禁，
 * 先限定真实接收容量，再按项目已支持的SID精确验证格式，保证拒绝发生在任何Flash副作用之前。
 * 1. 检查Server、Request、非零长度和真实接收数组容量，非法时返回NRC 0x13；
 * 2. 读取已确认存在的SID，按服务路由到对应长度规则；
 * 3. 固定长度服务只接受合同长度；DID请求必须由完整的两字节DID组成；
 * 4. 安全访问区分seed与key长度，例程区分FF00无参数与FF01四字节CRC；
 * 5. 下载只接受1..4字节地址和1..4字节大小编码，并核对实际总长度；
 * 6. 数据块要求至少一字节数据，且完整PDU不得超过0x34公布的块上限；
 * 7. TransferExit只接受无参数或四字节CRC；其他SID保留给原协议层决定是否支持。
 * @param server 当前协议服务器，只读访问协商后的块长度。
 * @param request 完整重组后的请求，不修改请求或任何升级状态。
 * @return 合法返回UDS_PositiveResponse；非法返回长度NRC 0x13或范围NRC 0x31。
 */
UDSErr_t UdsRequestGuard_Validate(const UDSServer_t *server, const UDSReq_t *request)
{
  size_t length;                   /**< 已确认不超过接收对象容量的完整UDS PDU长度。 */
  uint8_t sid;                     /**< 当前服务标识，只在长度非零后读取。 */
  uint8_t subfunction;             /**< 清除抑制响应位后的服务子功能。 */
  uint16_t routine;                /**< RoutineControl请求中的大端例程ID。 */
  size_t address_bytes;            /**< ALFI低四位声明的地址字段长度。 */
  size_t size_bytes;               /**< ALFI高四位声明的大小字段长度。 */

  if ((server == NULL) || (request == NULL)) /* 空对象不能参加任何格式解析。 */
  {
    return UDS_NRC_IncorrectMessageLengthOrInvalidFormat; /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
  }
  length = request->recv_len;      /* 只信任真实数组能够容纳的长度。 */
  if ((length == 0U) || (length > sizeof(request->recv_buf))) /* 先检查完整逻辑长度，再允许访问对应字段或执行格式规则。 */
  {
    return UDS_NRC_IncorrectMessageLengthOrInvalidFormat; /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
  }
  sid = request->recv_buf[0];      /* 非零长度检查保证SID确实存在。 */
  switch (sid) /* 按SID选择项目支持的格式合同，未知服务交回原协议支持检查。 */
  {
    case kSID_DIAGNOSTIC_SESSION_CONTROL: /* 本项目不接受OEM会话选项。 */
    case kSID_ECU_RESET:                  /* HardReset只含SID和子功能。 */
    case kSID_TESTER_PRESENT:             /* TesterPresent同样固定两字节。 */
      return (length == 2U) ? UDS_PositiveResponse /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
                            : UDS_NRC_IncorrectMessageLengthOrInvalidFormat;

    case kSID_READ_DATA_BY_IDENTIFIER:    /* SID之后必须为一个或多个完整DID。 */
      return ((length >= 3U) && (((length - 1U) % 2U) == 0U)) /* 返回当前接口约定结果，控制权交回真实上层流程。 */
                 ? UDS_PositiveResponse : UDS_NRC_IncorrectMessageLengthOrInvalidFormat;

    case kSID_SECURITY_ACCESS: /* 按SID选择项目支持的格式合同，未知服务交回原协议支持检查。 */
      if (length < 2U)                   /* 子功能存在后才允许索引第二字节。 */
      {
        return UDS_NRC_IncorrectMessageLengthOrInvalidFormat; /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
      }
      subfunction = request->recv_buf[1] & 0x7FU; /* Bit7不是安全等级的一部分。 */
      return (length == (((subfunction & 1U) != 0U) ? 2U : 6U)) /* 返回当前接口约定结果，控制权交回真实上层流程。 */
                 ? UDS_PositiveResponse : UDS_NRC_IncorrectMessageLengthOrInvalidFormat;

    case kSID_ROUTINE_CONTROL: /* 按SID选择项目支持的格式合同，未知服务交回原协议支持检查。 */
      if (length < 4U)                   /* 例程最小格式为SID、子功能和两字节RID。 */
      {
        return UDS_NRC_IncorrectMessageLengthOrInvalidFormat; /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
      }
      routine = (uint16_t)(((uint16_t)request->recv_buf[2] << 8U) |
                           request->recv_buf[3]); /* 按网络大端序合成RID。 */
      if (((routine == 0xFF00U) && (length != 4U)) || /* 先检查完整逻辑长度，再允许访问对应字段或执行格式规则。 */
          ((routine == 0xFF01U) && (length != 8U))) /* 擦除无选项，校验有四字节CRC。 */
      {
        return UDS_NRC_IncorrectMessageLengthOrInvalidFormat; /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
      }
      return UDS_PositiveResponse;       /* 未知RID由业务层返回RequestOutOfRange。 */

    case kSID_REQUEST_DOWNLOAD: /* 按SID选择项目支持的格式合同，未知服务交回原协议支持检查。 */
      if (length < 3U)                   /* ALFI位于第三字节，读取前先验证。 */
      {
        return UDS_NRC_IncorrectMessageLengthOrInvalidFormat; /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
      }
      address_bytes = request->recv_buf[2] & 0x0FU; /* 地址长度来自ALFI低四位。 */
      size_bytes = request->recv_buf[2] >> 4U;       /* 镜像大小长度来自ALFI高四位。 */
      if ((address_bytes == 0U) || (address_bytes > 4U) || /* 按当前用例条件选择测试分支，分支结果仍由后续实际断言核对。 */
          (size_bytes == 0U) || (size_bytes > 4U)) /* H743地址空间和镜像大小为32位。 */
      {
        return UDS_NRC_RequestOutOfRange; /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
      }
      return (length == (3U + address_bytes + size_bytes)) /* 返回当前接口约定结果，控制权交回真实上层流程。 */
                 ? UDS_PositiveResponse : UDS_NRC_IncorrectMessageLengthOrInvalidFormat;

    case kSID_TRANSFER_DATA: /* 按SID选择项目支持的格式合同，未知服务交回原协议支持检查。 */
      if ((length < 3U) ||                /* 两字节前缀之外至少应有一字节镜像数据。 */
          (server->xferIsActive && (length > server->xferBlockLength)))
      {
        return UDS_NRC_IncorrectMessageLengthOrInvalidFormat; /* 按已检查的项目格式合同返回许可或NRC；这里只校验，不执行任何Flash副作用。 */
      }
      return UDS_PositiveResponse;        /* BSC和总量继续由协议层及UpdateManager检查。 */

    case kSID_REQUEST_TRANSFER_EXIT:      /* 当前合同为无CRC参数或完整四字节CRC。 */
      return ((length == 1U) || (length == 5U)) /* 返回当前接口约定结果，控制权交回真实上层流程。 */
                 ? UDS_PositiveResponse : UDS_NRC_IncorrectMessageLengthOrInvalidFormat;

    default: /* 按SID选择项目支持的格式合同，未知服务交回原协议支持检查。 */
      return UDS_PositiveResponse;        /* 不扩展SID集合，不绕过原服务支持检查。 */
  }
}
