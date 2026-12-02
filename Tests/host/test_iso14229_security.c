#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t s_now_ms = 100U;

/**
 * @brief 向被测iso14229源码提供可控毫秒时基。
 * @Pro 主机测试不能依赖真实SysTick，否则安全访问延迟相关用例会受PC调度影响。本桩返回测试变量
 * s_now_ms，使每个用例能精确设置协议时间并得到可重复结果。
 * 1. 读取测试控制的 s_now_ms；
 * 2. 原样返回给被测 iso14229 定时逻辑。
 * @return 当前测试设定的毫秒值。
 */
uint32_t UDSMillis(void) { return s_now_ms; }

/* 与H743 Boot构建桥一致：阶段5的失败计数和等待由项目UdsServer统一管理。 */
#define UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_AUTH_FAIL_DELAY_MS (0)
#include "../../ThirdParty/iso14229/iso14229.c"

static unsigned s_event_calls;
static bool s_reject_key;

/**
 * @brief 模拟项目业务层处理iso14229安全访问事件。
 * @Pro 边界测试关注iso14229在请求长度合法后是否才调用业务回调。本函数累计调用次数，并只为请求seed
 * 事件复制固定两字节seed；因此测试既能验证错误短报文未越界进入业务层，也能验证合法报文的响应拼装。
 * 1. 累计业务事件调用次数；
 * 2. seed 事件构造固定两字节挑战并调用协议栈复制函数；
 * 3. 配置为拒绝 key 时返回 InvalidKey；
 * 4. 其他事件返回肯定响应。
 * @param srv 被测UDS Server。
 * @param event iso14229产生的业务事件。
 * @param arg 事件专用参数结构。
 * @return seed请求返回复制结果，其他事件返回肯定响应。
 */
static UDSErr_t security_event(UDSServer_t *srv, UDSEvent_t event, void *arg)
{
  s_event_calls++;
  if (event == UDS_EVT_SecAccessRequestSeed)
  {
    const uint8_t seed[2] = {0x12, 0x34};
    UDSSecAccessRequestSeedArgs_t *seed_args = arg;
    return seed_args->copySeed(srv, seed, sizeof(seed));
  }
  if ((event == UDS_EVT_SecAccessValidateKey) && s_reject_key)
  {
    return UDS_NRC_InvalidKey;
  }
  return UDS_PositiveResponse;
}

/**
 * @brief 为一条0x27边界用例建立确定的Server和请求缓冲。
 * @Pro 各长度用例必须从完全相同的初始状态开始，才能证明差异只来自recv_len。本函数清空Server，安装
 * 测试回调，解除启动和失败延迟，设置SID、子功能及响应容量，并清零回调计数后返回内部请求对象。
 * 1. 清零 Server 并取得其内部请求对象；
 * 2. 安装测试回调并解除两个安全等待计时；
 * 3. 填写接收长度、SID、子功能和发送缓冲容量；
 * 4. 清零回调计数与拒绝开关，返回请求指针。
 * @param srv 待初始化的Server对象。
 * @param length 本用例声明的接收长度。
 * @return 指向srv内部请求上下文的指针。
 */
static UDSReq_t *init_case(UDSServer_t *srv, size_t length)
{
  memset(srv, 0, sizeof(*srv));
  UDSReq_t *req = &srv->r;
  srv->fn = security_event;
  srv->sec_access_boot_delay_timer = 1U;
  srv->sec_access_auth_fail_timer = 1U;
  req->recv_len = length;
  req->recv_buf[0] = kSID_SECURITY_ACCESS;
  req->recv_buf[1] = 0x01U;
  req->send_buf_size = sizeof(req->send_buf);
  s_event_calls = 0U;
  s_reject_key = false;
  return req;
}

/**
 * @brief 执行iso14229短报文和长度溢出回归测试集合。
 * @Pro 本入口覆盖0x27长度0/1/2、过短否定响应、0x34响应中的大块长度、0x36超载荷、0x28/0x38短报文
 * 以及文件传输块长度边界，专门验证固定上游补丁没有越界读写或整数截断。所有断言通过才打印PASS。
 * 1. 依次验证 0x27 的 0、1、2 字节长度边界及回调次数；
 * 2. 验证连续错误 key 仍到达项目回调；
 * 3. 验证否定响应与 0x34 响应解包长度边界；
 * 4. 验证过大 0x36 参数和 0x28、0x36、0x38 短报文被拒绝；
 * 5. 验证合法文件删除请求的块长度保持在发送缓冲范围；
 * 6. 全部断言通过后输出 PASS 并返回 0。
 * @return 全部断言通过返回0；任一断言失败由运行库终止进程。
 */
int main(void)
{
  UDSServer_t srv;
  UDSReq_t *req;
  UDSErr_t result;

  req = init_case(&srv, 0U);
  result = Handle_0x27_SecurityAccess(&srv, req);
  assert(result == UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
  assert(s_event_calls == 0U);

  req = init_case(&srv, 1U);
  result = Handle_0x27_SecurityAccess(&srv, req);
  assert(result == UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
  assert(s_event_calls == 0U);

  req = init_case(&srv, 2U);
  result = Handle_0x27_SecurityAccess(&srv, req);
  assert(result == UDS_PositiveResponse);
  assert(s_event_calls == 1U);
  assert(req->send_len == 4U);
  assert(req->send_buf[2] == 0x12U && req->send_buf[3] == 0x34U);

  /*
   * P007关闭上游逐次1秒限流后，即使auth_fail_timer指向未来，同一Tick的错误key也必须继续交给
   * 项目回调；否则项目层无法观察并累计第二、第三次失败。
   */
  req = init_case(&srv, 2U);
  req->recv_buf[1] = 0x02U;
  srv.sec_access_auth_fail_timer = UINT32_MAX;
  s_reject_key = true;
  assert(Handle_0x27_SecurityAccess(&srv, req) == UDS_NRC_InvalidKey);
  assert(s_event_calls == 1U);
  assert(Handle_0x27_SecurityAccess(&srv, req) == UDS_NRC_InvalidKey);
  assert(s_event_calls == 2U);

  {
    UDSClient_t client;
    memset(&client, 0, sizeof(client));
    client.send_buf[0] = kSID_SECURITY_ACCESS;
    client.recv_size = 2U;
    client.recv_buf[0] = 0x7FU;
    client.recv_buf[1] = kSID_SECURITY_ACCESS;
    assert(ValidateServerResponse(&client) == UDS_ERR_RESP_TOO_SHORT);

    client.recv_size = 2U;
    client.recv_buf[0] = UDS_RESPONSE_SID_OF(kSID_REQUEST_DOWNLOAD);
    client.recv_buf[1] = 0x20U;
    struct RequestDownloadResponse response;
    assert(UDSUnpackRequestDownloadResponse(&client, &response) == UDS_ERR_RESP_TOO_SHORT);

    client.recv_size = 6U;
    client.recv_buf[0] = UDS_RESPONSE_SID_OF(kSID_REQUEST_DOWNLOAD);
    client.recv_buf[1] = 0x40U;
    client.recv_buf[2] = 0x80U;
    client.recv_buf[3] = 0x00U;
    client.recv_buf[4] = 0x00U;
    client.recv_buf[5] = 0x00U;
    assert(UDSUnpackRequestDownloadResponse(&client, &response) == UDS_OK);
    assert(response.maxNumberOfBlockLength == (size_t)UINT32_C(0x80000000));

    uint8_t oversized[257] = {0};
    UDSTp_t dummy_transport = {0};
    client.state = STATE_IDLE;
    client.tp = &dummy_transport;
    assert(UDSSendTransferData(&client, 1U, 259U, oversized, sizeof(oversized)) ==
           UDS_ERR_INVALID_ARG);
  }

  memset(&srv, 0, sizeof(srv));
  req = &srv.r;
  req->recv_buf[0] = kSID_COMMUNICATION_CONTROL;
  req->recv_len = 2U;
  assert(Handle_0x28_CommunicationControl(&srv, req) ==
         UDS_NRC_IncorrectMessageLengthOrInvalidFormat);

  memset(&srv, 0, sizeof(srv));
  req = &srv.r;
  srv.xferIsActive = true;
  req->recv_buf[0] = kSID_TRANSFER_DATA;
  req->recv_len = 1U;
  assert(Handle_0x36_TransferData(&srv, req) == UDS_NRC_IncorrectMessageLengthOrInvalidFormat);

  memset(&srv, 0, sizeof(srv));
  req = &srv.r;
  req->recv_buf[0] = kSID_REQUEST_FILE_TRANSFER;
  req->recv_buf[1] = UDS_MOOP_ADDFILE;
  req->recv_buf[2] = 0xFFU;
  req->recv_buf[3] = 0xFFU;
  req->recv_len = 4U;
  assert(Handle_0x38_RequestFileTransfer(&srv, req) ==
         UDS_NRC_IncorrectMessageLengthOrInvalidFormat);

  memset(&srv, 0, sizeof(srv));
  srv.fn = security_event;
  req = &srv.r;
  req->recv_buf[0] = kSID_REQUEST_FILE_TRANSFER;
  req->recv_buf[1] = UDS_MOOP_DELFILE;
  req->recv_buf[2] = 0x00U;
  req->recv_buf[3] = 0x01U;
  req->recv_buf[4] = 'a';
  req->recv_len = 5U;
  req->send_buf_size = sizeof(req->send_buf);
  assert(Handle_0x38_RequestFileTransfer(&srv, req) == UDS_PositiveResponse);
  assert(srv.xferBlockLength >= (UDS_0X36_RESP_BASE_LEN + 1U));
  assert(srv.xferBlockLength <= sizeof(req->send_buf));
  assert(req->send_len <= sizeof(req->send_buf));

  puts("iso14229 boundary tests: PASS");
  return 0;
}
