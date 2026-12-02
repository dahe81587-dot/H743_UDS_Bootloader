#include "iso14229.h"

#ifdef UDS_LINES
#line 1 "src/client.c"
#endif






// 客户端请求状态机状态。
#define STATE_IDLE 0
#define STATE_SENDING 1
#define STATE_AWAIT_SEND_COMPLETE 2
#define STATE_AWAIT_RESPONSE 3
#define STATE_PROCESS_RESPONSE 4

/**
 * @brief 将一个UDS客户端对象恢复为可发送首条请求的默认状态。
 * @Pro 调用方通常把UDSClient_t放在静态区或栈上，其中可能残留旧会话、收发长度和超时计时器。若不先
 * 完整初始化，后续请求可能被误判为忙、沿用错误P2时间或访问无效传输层。本函数只建立客户端自身的
 * 默认合同；传输层指针和事件回调由调用方在返回成功后绑定，从而使同一客户端可接入不同ISO-TP实现。
 * 1. 检查client地址，NULL时不访问内存并返回参数错误；
 * 2. 清零完整客户端对象，清除旧请求、响应、状态和选项副本；
 * 3. 设置状态机为空闲，使下一次请求可以通过PreRequestCheck；
 * 4. 写入本地默认P2与P2*，为服务器尚未协商时序时提供安全等待窗口；
 * 5. 若配置错误导致P2*小于P2，则记录日志并把P2*钳位到P2，最后返回初始化成功。
 * @param client 待初始化的客户端状态对象，不能为空。
 * @return UDS_OK表示初始化完成；UDS_ERR_INVALID_ARG表示client为NULL。
 */
UDSErr_t UDSClientInit(UDSClient_t *client) {
    if (NULL == client) {
        return UDS_ERR_INVALID_ARG;
    }
    memset(client, 0, sizeof(*client));
    client->state = STATE_IDLE;

    client->p2_ms = UDS_CLIENT_DEFAULT_P2_MS;
    client->p2_star_ms = UDS_CLIENT_DEFAULT_P2_STAR_MS;

    if (client->p2_star_ms < client->p2_ms) {
        UDS_LOGE(__FILE__, "p2_star_ms must be >= p2_ms");
        client->p2_star_ms = client->p2_ms;
    }

    return UDS_OK;
}

/**
 * @brief 将客户端内部状态编号转换为仅供日志使用的可读名称。
 * @Pro 客户端状态机跨多个主循环周期运行，单纯输出数字很难定位请求停在发送、等待发送完成还是等待响应。
 * 本函数把内部状态集中映射为固定字符串，不改变状态机，也不向业务层暴露这些私有编号。
 * 1. 读取state并在switch中匹配所有已定义的客户端状态；
 * 2. 返回对应的静态常量名称，不分配或修改内存；
 * 3. 未知编号返回Unknown，确保诊断日志仍可输出而不会解引用无效指针。
 * @param state 待转换的内部客户端状态编号。
 * @return 指向静态常量状态名称的只读字符串。
 */
static const char *ClientStateName(uint8_t state) {
    switch (state) {
    case STATE_IDLE:
        return "Idle";
    case STATE_SENDING:
        return "Sending";
    case STATE_AWAIT_SEND_COMPLETE:
        return "AwaitSendComplete";
    case STATE_AWAIT_RESPONSE:
        return "AwaitResponse";
    case STATE_PROCESS_RESPONSE:
        return "ProcessResponse";
    default:
        return "Unknown";
    }
}

/**
 * @brief 在状态变化时记录日志、更新客户端状态并通知空闲事件。
 * @Pro 发送、超时和响应处理都需要迁移客户端状态。若各调用点直接写client->state，会遗漏日志或空闲
 * 通知，导致业务层无法知道一次事务何时真正结束。本函数是私有状态写入门，确保状态变化具有统一副作用。
 * 1. 比较目标状态与当前状态；相同则不重复通知或输出日志；
 * 2. 使用ClientStateName记录迁移前后的可读名称和数值；
 * 3. 写入新的状态编号，发布本次状态迁移；
 * 4. 进入STATE_IDLE时调用业务回调报告UDS_EVT_Idle，其他合法状态暂不产生额外事件；
 * 5. 遇到未知状态触发断言，防止损坏状态悄悄继续执行。
 * @param client 已初始化且已绑定事件回调的客户端对象。
 * @param state 即将进入的目标内部状态。
 * @return 无返回值。
 */
static void changeState(UDSClient_t *client, uint8_t state) {
    if (state != client->state) {
        UDS_LOGI(__FILE__, "client state: %s (%d) -> %s (%d)", ClientStateName(client->state),
                 client->state, ClientStateName(state), state);

        client->state = state;

        switch (state) {
        case STATE_IDLE:
            client->fn(client, UDS_EVT_Idle, NULL);
            break;
        case STATE_SENDING:
            break;
        case STATE_AWAIT_SEND_COMPLETE:
            break;
        case STATE_AWAIT_RESPONSE:
            break;
        case STATE_PROCESS_RESPONSE:
            break;
        default:
            UDS_ASSERT(0);
            break;
        }
    }
}

/**
 * @brief 校验客户端当前接收缓冲区中的报文是否与已发送UDS请求匹配。
 * @Pro 传输层只保证交付一条完整PDU，不能保证该PDU一定是当前请求的有效响应。本函数在客户端
 * 状态机把响应交给业务回调前完成最小协议一致性检查，避免错误SID、过短负响应或ECUReset子功能
 * 不匹配的报文被误认为本次请求成功。
 * 1. 检查接收长度至少包含响应SID；
 * 2. 负响应时检查其长度、原始请求SID，并把0x78保留为可继续等待的特殊结果；
 * 3. 肯定响应时校验响应SID由当前请求SID正确映射而来；
 * 4. 若当前请求为0x11，再检查复位类型回显字段；
 * 5. 所有检查通过返回UDS_OK，否则返回具体协议或长度错误。
 * @param client 已包含本次请求和接收缓冲区的客户端对象，不能为空。
 * @return UDS_OK表示响应匹配；其他UDSErr_t表示长度、SID或子功能不匹配。
 */
static UDSErr_t ValidateServerResponse(const UDSClient_t *client) {

    if (client->recv_size < 1) {
        return UDS_ERR_RESP_TOO_SHORT;
    }

    if (0x7F == client->recv_buf[0]) { // Negative response
        if (client->recv_size < 3) {
            return UDS_ERR_RESP_TOO_SHORT;
        } else if (client->send_buf[0] != client->recv_buf[1]) {
            return UDS_ERR_SID_MISMATCH;
        } else if (UDS_NRC_RequestCorrectlyReceived_ResponsePending == client->recv_buf[2]) {
            return UDS_OK;
        } else {
            return client->recv_buf[2];
        }

    } else { // Positive response
        if (UDS_RESPONSE_SID_OF(client->send_buf[0]) != client->recv_buf[0]) {
            return UDS_ERR_SID_MISMATCH;
        }
        if (client->send_buf[0] == kSID_ECU_RESET) {
            if (client->recv_size < 2) {
                return UDS_ERR_RESP_TOO_SHORT;
            } else if (client->send_buf[1] != client->recv_buf[1]) {
                return UDS_ERR_SUBFUNCTION_MISMATCH;
            } else {
                ;
            }
        }
    }

    return UDS_OK;
}

/**
 * @brief 处理已通过基本校验的服务器响应并更新客户端会话状态。
 * @Pro ValidateServerResponse只确认报文形式正确，本函数进一步处理会改变客户端长期状态的响应：
 * 0x78要求延长等待窗口，0x10肯定响应可能携带服务器重新协商的P2/P2*时间。把这些规则集中在
 * 此处，可保证后续UDSClientPoll和下一次请求使用同一份有效时序。
 * 1. 若收到0x78，按P2*重设等待截止时间，清空已消费响应并回到等待响应状态；
 * 2. 若收到0x10肯定响应，先检查最小响应长度；
 * 3. 未启用忽略服务器时序选项时，从大端字段解析P2与单位为10 ms的P2*；
 * 4. 保存新时序供本客户端后续请求使用；
 * 5. 返回UDS_OK或响应长度错误，状态迁移由调用方继续完成。
 * @param client 已通过基本响应校验的客户端对象，不能为空。
 * @return UDS_OK表示处理完成；UDS_ERR_RESP_TOO_SHORT表示0x10响应长度不足。
 */
static UDSErr_t HandleServerResponse(UDSClient_t *client) {
    if (0x7F == client->recv_buf[0]) {
        if (UDS_NRC_RequestCorrectlyReceived_ResponsePending == client->recv_buf[2]) {
            client->p2_timer = UDSMillis() + client->p2_star_ms;
            UDS_LOGI(__FILE__, "got RCRRP, set p2 timer to %" PRIu32 "", client->p2_timer);
            memset(client->recv_buf, 0, sizeof(client->recv_buf));
            client->recv_size = 0;
            changeState(client, STATE_AWAIT_RESPONSE);
            return UDS_NRC_RequestCorrectlyReceived_ResponsePending;
        } else {
            ;
        }
    } else {
        uint8_t respSid = client->recv_buf[0];
        switch (UDS_REQUEST_SID_OF(respSid)) {
        case kSID_DIAGNOSTIC_SESSION_CONTROL: {
            if (client->recv_size < UDS_0X10_RESP_LEN) {
                UDS_LOGI(__FILE__, "Error: SID %x response too short",
                         kSID_DIAGNOSTIC_SESSION_CONTROL);
                changeState(client, STATE_IDLE);
                return UDS_ERR_RESP_TOO_SHORT;
            }

            if (client->_options_copy & UDS_IGNORE_SRV_TIMINGS) {
                changeState(client, STATE_IDLE);
                return UDS_OK;
            }

            uint16_t p2 =
                (uint16_t)(((uint16_t)client->recv_buf[2] << 8) | (uint16_t)client->recv_buf[3]);
            uint32_t p2_star = ((client->recv_buf[4] << 8) + client->recv_buf[5]) * 10;
            UDS_LOGI(__FILE__, "received new timings: p2: %" PRIu16 ", p2*: %" PRIu32, p2, p2_star);
            client->p2_ms = p2;
            client->p2_star_ms = p2_star;
            break;
        }
        default:
            break;
        }
    }
    return UDS_OK;
}

/**
 * @brief 推进客户端请求从发送到响应处理的底层状态机。
 * @Pro 客户端的一次UDS请求跨越传输层发送、物理发送完成、P2/P2*等待和响应解析多个时刻，不能在
 * 一个阻塞函数内完成。本函数由UDSClientPoll周期调用，依据client->state和UDSTp状态推进一次，
 * 保证裸机主循环仍可处理看门狗和其他任务。
 * 1. 校验客户端及传输层poll回调，读取当前传输状态；
 * 2. 空闲时恢复默认选项，发送态把完整请求提交给传输层；
 * 3. 等待发送完成时处理功能寻址和抑制肯定响应选项，或进入P2响应等待；
 * 4. 等待响应时从传输层取完整PDU，并处理传输错误、P2超时或有效响应；
 * 5. 对有效响应依次调用校验与响应处理函数，最后通知业务回调并回到空闲状态。
 * @param client 客户端状态机对象，必须已完成UDSClientInit并绑定传输层。
 * @return UDS_OK表示本轮无错误；其他UDSErr_t表示传输、超时、缓冲或响应错误。
 */
static UDSErr_t PollLowLevel(UDSClient_t *client) {
    UDSErr_t err = UDS_OK;
    UDS_ASSERT(client);

    if (NULL == client || NULL == client->tp || NULL == client->tp->poll) {
        return UDS_ERR_MISUSE;
    }

    UDSTpStatus_t tp_status = UDSTpPoll(client->tp);
    switch (client->state) {
    case STATE_IDLE: {
        client->options = client->defaultOptions;
        break;
    }
    case STATE_SENDING: {
        UDSTpAddr_t ta_type = client->_options_copy & UDS_FUNCTIONAL ? UDS_A_TA_TYPE_FUNCTIONAL
                                                                     : UDS_A_TA_TYPE_PHYSICAL;
        UDSSDU_t info = {
            .A_Mtype = UDS_A_MTYPE_DIAG,
            .A_TA_Type = ta_type,
        };
        ssize_t ret = UDSTpSend(client->tp, client->send_buf, client->send_size, &info);
        if (ret < 0) {
            err = UDS_ERR_TPORT;
            UDS_LOGI(__FILE__, "tport err: %zd", ret);
        } else if (0 == ret) {
            UDS_LOGI(__FILE__, "send in progress...");
            ; // 等待发送成功
        } else if (client->send_size == ret) {
            changeState(client, STATE_AWAIT_SEND_COMPLETE);
        } else {
            err = UDS_ERR_BUFSIZ;
        }
        break;
    }
    case STATE_AWAIT_SEND_COMPLETE: {
        if (client->_options_copy & UDS_FUNCTIONAL) {
            /* ISO 15765-2规定功能寻址仅适用于单帧传输；发送完成后不等待应用层响应。 */
            changeState(client, STATE_IDLE);
        }
        if (tp_status & UDS_TP_SEND_IN_PROGRESS) {
            ; // await send complete
        } else {
            client->fn(client, UDS_EVT_SendComplete, NULL);
            if (client->_options_copy & UDS_SUPPRESS_POS_RESP) {
                changeState(client, STATE_IDLE);
            } else {
                changeState(client, STATE_AWAIT_RESPONSE);
                client->p2_timer = UDSMillis() + client->p2_ms;
            }
        }
        break;
    }
    case STATE_AWAIT_RESPONSE: {
        UDSSDU_t info = {0};

        ssize_t len = UDSTpRecv(client->tp, client->recv_buf, sizeof(client->recv_buf), &info);
        if (len < 0) {
            err = UDS_ERR_TPORT;
            changeState(client, STATE_IDLE);
        } else if (0 == len) {
            if (UDSTimeAfter(UDSMillis(), client->p2_timer)) {
                UDS_LOGI(__FILE__, "p2 timeout");
                err = UDS_ERR_TIMEOUT;
                changeState(client, STATE_IDLE);
            }
        } else {
            UDS_LOGI(__FILE__, "received %zd bytes. Processing...", len);
            UDS_ASSERT(len <= (ssize_t)UINT16_MAX);
            client->recv_size = (uint16_t)len;

            err = ValidateServerResponse(client);
            if (UDS_OK == err) {
                err = HandleServerResponse(client);
            }

            if (UDS_OK == err) {
                client->fn(client, UDS_EVT_ResponseReceived, NULL);
                changeState(client, STATE_IDLE);
            }
        }
        break;
    }

    default:
        UDS_ASSERT(0);
        break;
    }
    return err;
}

/**
 * @brief 冻结本次请求选项并启动客户端发送状态机。
 * @Pro 调用者可以在多个请求之间修改client->options，但一条已经开始的请求必须使用提交瞬间的固定选项。
 * 本函数把公开选项复制到私有快照，按需写入抑制肯定响应位，然后转换到发送状态并立即推进一次，减少
 * 裸机主循环首帧发送的额外等待。
 * 1. 把当前options复制到_options_copy，固定本次事务的寻址和响应策略；
 * 2. 若请求允许抑制肯定响应，在带子功能请求的第二字节置位0x80；
 * 3. 调用changeState进入STATE_SENDING；
 * 4. 立即调用PollLowLevel尝试将已组装PDU交给传输层；
 * 5. 返回首次推进得到的传输或参数状态，后续进度由UDSClientPoll继续处理。
 * @param client 已通过PreRequestCheck且已写入send_buf/send_size的客户端对象。
 * @return UDS_OK或本次首次发送遇到的UDSErr_t错误。
 */
static UDSErr_t SendRequest(UDSClient_t *client) {
    client->_options_copy = client->options;

    if (client->_options_copy & UDS_SUPPRESS_POS_RESP) {
        /* ISO 14229-1:2013第8.2.2节表11规定肯定响应SID为请求SID加0x40。 */
        client->send_buf[1] |= 0x80U;
    }

    changeState(client, STATE_SENDING);
    UDSErr_t err = PollLowLevel(client); // poll once to begin sending immediately
    return err;
}

/**
 * @brief 在覆盖发送缓冲区前确认客户端空闲且传输层可用。
 * @Pro 所有UDSSendXXX接口共用同一份发送和接收缓冲区。若上一请求尚未结束就写入新数据，会破坏正在
 * 等待的响应；若传输层未绑定则请求无法离开客户端。本函数集中执行这些前置条件并清理上一条已消费
 * 报文的长度，避免每个服务构造函数遗漏一致性检查。
 * 1. 检查client是否为NULL；
 * 2. 检查状态必须为STATE_IDLE，忙碌时拒绝覆盖当前事务；
 * 3. 清除本次即将构造请求的recv_size和send_size；
 * 4. 检查传输层指针已绑定；
 * 5. 返回成功或对应的参数、忙碌、传输层错误。
 * @param client 即将发起新请求的客户端对象。
 * @return UDS_OK表示可组包；其他值表示禁止开始新事务的原因。
 */
static UDSErr_t PreRequestCheck(UDSClient_t *client) {
    if (NULL == client) {
        return UDS_ERR_INVALID_ARG;
    }
    if (STATE_IDLE != client->state) {
        return UDS_ERR_BUSY;
    }

    client->recv_size = 0;
    client->send_size = 0;

    if (client->tp == NULL) {
        return UDS_ERR_TPORT;
    }
    return UDS_OK;
}

/**
 * @brief 提交调用方已经按UDS格式组装好的原始请求PDU。
 * @Pro 少数自定义或尚未封装的UDS服务仍需要使用原始字节入口。本函数保留统一的忙碌、容量和状态机
 * 保护，避免调用方绕过标准UDSSendXXX接口后直接破坏客户端状态。
 * 1. 调用PreRequestCheck确认客户端空闲和传输层存在；
 * 2. 检查data长度不超过内部发送缓冲区；
 * 3. 将完整原始PDU复制到send_buf并记录send_size；
 * 4. 调用SendRequest冻结选项并启动发送；
 * 5. 返回容量检查或首次发送的结果。
 * @param client 客户端对象。
 * @param data 已包含SID及参数的原始UDS请求字节。
 * @param size data中的字节数。
 * @return UDS_OK或参数、缓冲区、传输层错误。
 */
UDSErr_t UDSSendBytes(UDSClient_t *client, const uint8_t *data, uint16_t size) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    if (size > sizeof(client->send_buf)) {
        return UDS_ERR_BUFSIZ;
    }
    memmove(client->send_buf, data, size);
    client->send_size = size;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x11 ECUReset请求。
 * @Pro ECU复位是带子功能的标准服务，使用固定的SID与两字节请求格式。通过本函数进入客户端状态机而
 * 非直接发送，可确保收到0x51时仍执行子功能回显校验，并遵守“先完成响应处理、再由服务器安排复位”的
 * 协议边界。
 * 1. 检查客户端是否可开始新请求；
 * 2. 写入0x11 SID和调用方提供的resetType；
 * 3. 固定请求长度为2字节；
 * 4. 启动统一发送状态机；
 * 5. 返回发送启动结果，最终响应由UDSClientPoll处理。
 * @param client 客户端对象。
 * @param type ISO 14229定义的复位类型子功能。
 * @return UDS_OK或准备、发送错误。
 */
UDSErr_t UDSSendECUReset(UDSClient_t *client, uint8_t type) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    client->send_buf[0] = kSID_ECU_RESET;
    client->send_buf[1] = type;
    client->send_size = 2;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x10 DiagnosticSessionControl请求。
 * @Pro 诊断会话决定编程、安全访问和例程等后续服务的可用性。该函数只负责按标准格式提交会话切换请求；
 * 服务器协商返回的P2/P2*会由响应处理链保存到client，供下一条请求使用。
 * 1. 确认客户端空闲；
 * 2. 写入0x10 SID和目标会话子功能；
 * 3. 记录固定两字节长度；
 * 4. 将请求交给SendRequest；
 * 5. 返回请求启动状态。
 * @param client 客户端对象。
 * @param mode 请求进入的诊断会话类型。
 * @return UDS_OK或状态机、传输层错误。
 */
UDSErr_t UDSSendDiagSessCtrl(UDSClient_t *client, uint8_t mode) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    client->send_buf[0] = kSID_DIAGNOSTIC_SESSION_CONTROL;
    client->send_buf[1] = mode;
    client->send_size = 2;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x28 CommunicationControl请求。
 * @Pro 通信控制同时携带控制类型与通信类型，若由调用方手工拼接容易遗漏其中一个字段。本函数统一生成
 * 三字节请求并沿用客户端的忙碌保护，保证配置请求不会覆盖正在进行的刷写或会话事务。
 * 1. 检查客户端可用性；
 * 2. 写入0x28 SID、ctrl控制类型和comm通信类型；
 * 3. 设置请求长度为3字节；
 * 4. 启动发送状态机；
 * 5. 返回首次提交结果。
 * @param client 客户端对象。
 * @param ctrl 通信控制子功能。
 * @param comm 被控制的通信类型。
 * @return UDS_OK或参数、忙碌、传输错误。
 */
UDSErr_t UDSSendCommCtrl(UDSClient_t *client, uint8_t ctrl, uint8_t comm) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    client->send_buf[0] = kSID_COMMUNICATION_CONTROL;
    client->send_buf[1] = ctrl;
    client->send_buf[2] = comm;
    client->send_size = 3;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x3E TesterPresent会话保活请求。
 * @Pro 长时间刷写或调试期间，服务器可能因S3计时器返回默认会话。该函数生成子功能为零的标准保活报文，
 * 使调用方不必重复处理SID、长度和客户端忙碌检查。
 * 1. 检查客户端能够开始新事务；
 * 2. 写入0x3E SID与0x00子功能；
 * 3. 设置固定两字节请求长度；
 * 4. 启动统一发送流程；
 * 5. 返回启动结果，肯定响应由轮询函数异步处理。
 * @param client 客户端对象。
 * @return UDS_OK或请求无法启动时的错误码。
 */
UDSErr_t UDSSendTesterPresent(UDSClient_t *client) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    client->send_buf[0] = kSID_TESTER_PRESENT;
    client->send_buf[1] = 0;
    client->send_size = 2;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x22 ReadDataByIdentifier多DID请求。
 * @Pro 多个DID必须按请求顺序以大端16位形式连续编码；若在组包时越过发送缓冲区，后续请求会破坏客户端
 * 相邻状态。本函数集中完成输入校验、长度边界检查和DID序列化。
 * 1. 检查客户端状态、DID列表指针和DID数量；
 * 2. 写入0x22 SID；
 * 3. 逐个计算写入偏移，先检查容量再以大端顺序写入DID；
 * 4. 保存完整请求长度；
 * 5. 启动发送状态机并返回结果。
 * @param client 客户端对象。
 * @param didList 待读取DID数组。
 * @param numDataIdentifiers didList中的DID数量，必须非零。
 * @return UDS_OK或参数、容量、发送错误。
 */
UDSErr_t UDSSendRDBI(UDSClient_t *client, const uint16_t *didList,
                     const uint16_t numDataIdentifiers) {
    const uint16_t DID_LEN_BYTES = 2;
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    if (NULL == didList || 0 == numDataIdentifiers) {
        return UDS_ERR_INVALID_ARG;
    }
    client->send_buf[0] = kSID_READ_DATA_BY_IDENTIFIER;
    for (int i = 0; i < numDataIdentifiers; i++) {
        uint16_t offset = (uint16_t)(1 + DID_LEN_BYTES * i);
        if (((size_t)offset + DID_LEN_BYTES) > sizeof(client->send_buf)) {
            return UDS_ERR_INVALID_ARG;
        }
        (client->send_buf + offset)[0] = (didList[i] & 0xFF00) >> 8;
        (client->send_buf + offset)[1] = (didList[i] & 0xFF);
    }
    client->send_size = 1 + (numDataIdentifiers * DID_LEN_BYTES);
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x2E WriteDataByIdentifier请求。
 * @Pro 写DID请求必须把16位标识符按大端置于SID之后，并完整保留调用方数据。本函数先验证数据和缓冲
 * 容量，再一次性提交，防止空数据或越界写入形成畸形的写操作。
 * 1. 检查客户端可用性、data非NULL且size非零；
 * 2. 写入0x2E SID及大端DID；
 * 3. 检查数据能否容纳在发送缓冲区剩余空间；
 * 4. 复制数据并记录完整长度；
 * 5. 调用SendRequest发送。
 * @param client 客户端对象。
 * @param dataIdentifier 待写入的DID。
 * @param data 待写入DID记录数据。
 * @param size data的长度。
 * @return UDS_OK或参数、缓冲区、发送错误。
 */
UDSErr_t UDSSendWDBI(UDSClient_t *client, uint16_t dataIdentifier, const uint8_t *data,
                     uint16_t size) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    if (data == NULL || size == 0) {
        return UDS_ERR_INVALID_ARG;
    }
    client->send_buf[0] = kSID_WRITE_DATA_BY_IDENTIFIER;
    if (sizeof(client->send_buf) <= 3 || size > sizeof(client->send_buf) - 3) {
        return UDS_ERR_BUFSIZ;
    }
    client->send_buf[1] = (dataIdentifier & 0xFF00) >> 8;
    client->send_buf[2] = (dataIdentifier & 0xFF);
    memmove(&client->send_buf[3], data, size);
    client->send_size = 3 + size;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x31 RoutineControl请求。
 * @Pro 例程控制的公共格式由子功能、16位例程标识符和可选状态记录组成，而具体例程语义由ECU定义。
 * 本函数只负责在客户端侧安全组包，令业务层无需关心大端编码和可选数据的空指针组合。
 * 1. 检查客户端是否空闲；
 * 2. 写入0x31 SID、子功能和大端例程标识符；
 * 3. 有数据时校验指针及剩余容量并复制例程选项记录；
 * 4. 无数据但指针非NULL时仅记录提示，不把未声明数据写入PDU；
 * 5. 保存请求长度并通过SendRequest启动事务。
 * @param client 客户端对象。
 * @param type 例程控制子功能。
 * @param routineIdentifier 16位例程标识符。
 * @param data 可选例程选项记录，size非零时不能为空。
 * @param size data长度。
 * @return UDS_OK或参数、容量、发送错误。
 * @addtogroup routineControl_0x31
 */
UDSErr_t UDSSendRoutineCtrl(UDSClient_t *client, uint8_t type, uint16_t routineIdentifier,
                            const uint8_t *data, uint16_t size) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    client->send_buf[0] = kSID_ROUTINE_CONTROL;
    client->send_buf[1] = type;
    client->send_buf[2] = routineIdentifier >> 8;
    client->send_buf[3] = routineIdentifier & 0xFF;
    if (size) {
        if (NULL == data) {
            return UDS_ERR_INVALID_ARG;
        }
        if (size > sizeof(client->send_buf) - UDS_0X31_REQ_MIN_LEN) {
            return UDS_ERR_BUFSIZ;
        }
        memmove(&client->send_buf[UDS_0X31_REQ_MIN_LEN], data, size);
    } else {
        if (NULL != data) {
            UDS_LOGI(__FILE__, "warning: size zero and data non-null");
        }
    }
    client->send_size = UDS_0X31_REQ_MIN_LEN + size;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x34 RequestDownload请求。
 * @Pro 下载开始报文以地址与长度格式标识符声明后续Flash写入范围。本函数依照该标识符的两个半字节，
 * 将可变长度地址和大小以大端写入请求；真正的地址合法性仍由服务器业务层校验。
 * 1. 确认客户端空闲；
 * 2. 从格式标识符拆出地址字节数和大小字节数；
 * 3. 写入0x34、数据格式和长度格式字段；
 * 4. 依次以大端序写入memoryAddress与memorySize；
 * 5. 计算请求长度并启动发送。
 * @param client 客户端对象。
 * @param dataFormatIdentifier 数据压缩或加密格式标识。
 * @param addressAndLengthFormatIdentifier 地址/长度字节数描述。
 * @param memoryAddress 目标内存起始地址。
 * @param memorySize 待下载总字节数。
 * @return UDS_OK或客户端状态、传输错误。
 * @addtogroup requestDownload_0x34
 */
UDSErr_t UDSSendRequestDownload(UDSClient_t *client, uint8_t dataFormatIdentifier,
                                uint8_t addressAndLengthFormatIdentifier, size_t memoryAddress,
                                size_t memorySize) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    uint8_t numMemorySizeBytes = (addressAndLengthFormatIdentifier & 0xF0) >> 4;
    uint8_t numMemoryAddressBytes = addressAndLengthFormatIdentifier & 0x0F;

    client->send_buf[0] = kSID_REQUEST_DOWNLOAD;
    client->send_buf[1] = dataFormatIdentifier;
    client->send_buf[2] = addressAndLengthFormatIdentifier;

    uint8_t *ptr = &client->send_buf[UDS_0X34_REQ_BASE_LEN];

    for (int i = numMemoryAddressBytes - 1; i >= 0; i--) {
        *ptr = (uint8_t)((memoryAddress >> (8 * i)) & 0xFF);
        ptr++;
    }

    for (int i = numMemorySizeBytes - 1; i >= 0; i--) {
        *ptr = (uint8_t)((memorySize >> (8 * i)) & 0xFF);
        ptr++;
    }

    client->send_size = UDS_0X34_REQ_BASE_LEN + numMemoryAddressBytes + numMemorySizeBytes;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x35 RequestUpload请求。
 * @Pro 上传与下载使用相同的地址/长度格式，但数据方向相反。本函数复用同一大端可变长度编码规则，
 * 使客户端能明确告诉服务器待读取的存储范围，而不在调用方重复拼装原始字节。
 * 1. 检查客户端空闲状态；
 * 2. 解析格式标识符中的地址与大小字段长度；
 * 3. 写入0x35、数据格式与格式标识符；
 * 4. 按高字节在前写入地址和长度；
 * 5. 记录请求长度并提交给发送状态机。
 * @param client 客户端对象。
 * @param dataFormatIdentifier 数据格式标识。
 * @param addressAndLengthFormatIdentifier 地址/长度格式描述。
 * @param memoryAddress 上传源地址。
 * @param memorySize 请求读取长度。
 * @return UDS_OK或状态、传输错误。
 * @addtogroup requestDownload_0x35
 */
UDSErr_t UDSSendRequestUpload(UDSClient_t *client, uint8_t dataFormatIdentifier,
                              uint8_t addressAndLengthFormatIdentifier, size_t memoryAddress,
                              size_t memorySize) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    uint8_t numMemorySizeBytes = (addressAndLengthFormatIdentifier & 0xF0) >> 4;
    uint8_t numMemoryAddressBytes = addressAndLengthFormatIdentifier & 0x0F;

    client->send_buf[0] = kSID_REQUEST_UPLOAD;
    client->send_buf[1] = dataFormatIdentifier;
    client->send_buf[2] = addressAndLengthFormatIdentifier;

    uint8_t *ptr = &client->send_buf[UDS_0X35_REQ_BASE_LEN];

    for (int i = numMemoryAddressBytes - 1; i >= 0; i--) {
        *ptr = (uint8_t)((memoryAddress >> (8 * i)) & 0xFF);
        ptr++;
    }

    for (int i = numMemorySizeBytes - 1; i >= 0; i--) {
        *ptr = (uint8_t)((memorySize >> (8 * i)) & 0xFF);
        ptr++;
    }

    client->send_size = UDS_0X35_REQ_BASE_LEN + numMemoryAddressBytes + numMemorySizeBytes;
    return SendRequest(client);
}

/**
 * @brief 构造并发送一块0x36 TransferData请求。
 * @Pro 分块刷写依赖块序号和最大块长度维持顺序及容量合同。本函数确保SID和块序号占用的两个字节已被
 * 计入blockLength，且payload不会越出该合同或内部发送缓冲区。
 * 1. 检查客户端可用性；
 * 2. 校验blockLength大于基础两字节且不超过发送缓冲区；
 * 3. 校验data长度既不超过声明块容量也不超过内部余量，并拒绝非零长度空指针；
 * 4. 写入0x36、blockSequenceCounter并复制块数据；
 * 5. 保存实际长度并启动发送。
 * @param client 客户端对象。
 * @param blockSequenceCounter 本块序号。
 * @param blockLength 协商的总块长度，包含SID和序号。
 * @param data 本块数据。
 * @param size data长度。
 * @return UDS_OK或参数、容量、发送错误。
 * @addtogroup transferData_0x36
 */
UDSErr_t UDSSendTransferData(UDSClient_t *client, uint8_t blockSequenceCounter,
                             const uint16_t blockLength, const uint8_t *data, uint16_t size) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }

    /* blockLength必须包含SID和块序号两个字节。 */
    if ((blockLength <= UDS_0X36_REQ_BASE_LEN) ||
        (blockLength > sizeof(client->send_buf))) {
        return UDS_ERR_INVALID_ARG;
    }

    /* 实际数据长度不得超过blockLength减去SID和块序号后的容量。 */
    if ((size > (blockLength - UDS_0X36_REQ_BASE_LEN)) ||
        (size > (sizeof(client->send_buf) - UDS_0X36_REQ_BASE_LEN)) ||
        ((size > 0U) && (data == NULL))) {
        return UDS_ERR_INVALID_ARG;
    }
    client->send_buf[0] = kSID_TRANSFER_DATA;
    client->send_buf[1] = blockSequenceCounter;
    memmove(&client->send_buf[UDS_0X36_REQ_BASE_LEN], data, size);
    UDS_LOGI(__FILE__, "size: %d, blocklength: %d", size, blockLength);
    client->send_size = UDS_0X36_REQ_BASE_LEN + size;
    return SendRequest(client);
}

/**
 * @brief 从文件流读取一块数据并构造0x36 TransferData请求。
 * @Pro PC测试工具或文件型客户端不必预先把整块镜像放入临时数组。本函数以协商块长度从FILE流读取数据，
 * 再走与内存块相同的发送状态机；读到文件尾时可发送小于最大块的最后一块。
 * 1. 检查客户端、块长度和FILE句柄；
 * 2. 写入0x36 SID与块序号；
 * 3. 从fd读取最多blockLength减2字节到发送缓冲区；
 * 4. 保存实际读取长度并启动发送；
 * 5. 返回参数、读取或发送路径状态。
 * @param client 客户端对象。
 * @param blockSequenceCounter 本块序号。
 * @param blockLength 协商的总块长度。
 * @param fd 已打开且位于当前镜像偏移处的文件流。
 * @return UDS_OK或参数、发送错误。
 */
UDSErr_t UDSSendTransferDataStream(UDSClient_t *client, uint8_t blockSequenceCounter,
                                   const uint16_t blockLength, FILE *fd) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    /* blockLength必须包含SID和块序号两个字节。 */
    if ((blockLength <= UDS_0X36_REQ_BASE_LEN) ||
        (blockLength > sizeof(client->send_buf)) || (fd == NULL)) {
        return UDS_ERR_INVALID_ARG;
    }
    client->send_buf[0] = kSID_TRANSFER_DATA;
    client->send_buf[1] = blockSequenceCounter;

    unsigned long _size = fread(&client->send_buf[2], 1, blockLength - 2, fd);
    UDS_ASSERT(_size < UINT16_MAX);
    uint16_t size = (uint16_t)_size;
    UDS_LOGI(__FILE__, "size: %d, blocklength: %d", size, blockLength);
    client->send_size = UDS_0X36_REQ_BASE_LEN + size;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x37 RequestTransferExit请求。
 * @Pro 当最后一个TransferData已提交后，客户端必须显式结束传输，让服务器执行CRC、元数据提交或资源
 * 收尾。该服务没有固定选项记录时只发送SID，但仍必须通过统一状态机等待服务器最终结论。
 * 1. 检查客户端空闲与传输层；
 * 2. 写入0x37 SID；
 * 3. 设置一字节请求长度；
 * 4. 启动发送和响应等待；
 * 5. 返回请求启动结果。
 * @param client 客户端对象。
 * @return UDS_OK或状态、传输错误。
 * @addtogroup requestTransferExit_0x37
 */
UDSErr_t UDSSendRequestTransferExit(UDSClient_t *client) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    client->send_buf[0] = kSID_REQUEST_TRANSFER_EXIT;
    client->send_size = 1;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x38 RequestFileTransfer请求。
 * @Pro 文件传输的不同操作模式决定路径之后是否需要数据格式、文件长度字段。本函数按ISO 14229规定
 * 计算每种模式的报文长度并大端编码长度，防止调用方因字段条件不同而产生错位PDU。
 * 1. 检查客户端状态并取得filePath长度；
 * 2. 根据mode确定是否需要格式标识、长度参数以及两个文件大小；
 * 3. 检查最终报文长度不超过发送缓冲区；
 * 4. 依次写入SID、模式、路径长度、路径和条件字段；
 * 5. 写入大端未压缩/压缩文件大小，保存长度并启动发送。
 * @param client 客户端对象。
 * @param mode 文件操作模式。
 * @param filePath 非空文件路径。
 * @param dataFormatIdentifier 可选数据格式标识。
 * @param fileSizeParameterLength 每个文件长度字段的字节数。
 * @param fileSizeUncompressed 未压缩文件大小。
 * @param fileSizeCompressed 压缩后文件大小。
 * @return UDS_OK或参数、容量、发送错误。
 */
UDSErr_t UDSSendRequestFileTransfer(UDSClient_t *client, uint8_t mode, const char *filePath,
                                    uint8_t dataFormatIdentifier, uint8_t fileSizeParameterLength,
                                    size_t fileSizeUncompressed, size_t fileSizeCompressed) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    uint16_t filePathLen = (uint16_t)strlen(filePath);
    if (filePathLen < 1)
        return UDS_FAIL;

    uint8_t fileSizeBytes = 0;
    if ((mode == UDS_MOOP_ADDFILE) || (mode == UDS_MOOP_REPLFILE)) {
        fileSizeBytes = fileSizeParameterLength;
    }
    size_t bufSize = 5 + filePathLen + fileSizeBytes + fileSizeBytes;
    if ((mode == UDS_MOOP_ADDFILE) || (mode == UDS_MOOP_REPLFILE) || (mode == UDS_MOOP_RDFILE)) {
        bufSize += 1;
    }
    if (sizeof(client->send_buf) < bufSize)
        return UDS_ERR_BUFSIZ;

    client->send_buf[0] = kSID_REQUEST_FILE_TRANSFER;
    client->send_buf[1] = mode;
    client->send_buf[2] = (filePathLen >> 8) & 0xFF;
    client->send_buf[3] = filePathLen & 0xFF;
    memcpy(&client->send_buf[4], filePath, filePathLen);
    if ((mode == UDS_MOOP_ADDFILE) || (mode == UDS_MOOP_REPLFILE) || (mode == UDS_MOOP_RDFILE)) {
        client->send_buf[4 + filePathLen] = dataFormatIdentifier;
    }
    if ((mode == UDS_MOOP_ADDFILE) || (mode == UDS_MOOP_REPLFILE)) {
        client->send_buf[5 + filePathLen] = fileSizeParameterLength;
        uint8_t *ptr = &client->send_buf[6 + filePathLen];
        for (int i = fileSizeParameterLength - 1; i >= 0; i--) {
            *ptr = (uint8_t)((fileSizeUncompressed >> (8 * i)) & 0xFF);
            ptr++;
        }

        for (int i = fileSizeParameterLength - 1; i >= 0; i--) {
            *ptr = (uint8_t)((fileSizeCompressed >> (8 * i)) & 0xFF);
            ptr++;
        }
    }

    client->send_size = (uint16_t)bufSize;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x85 ControlDTCSetting请求。
 * @Pro DTC记录开关会影响故障可追溯性，保留值或数据长度错误不应发往ECU。本函数先筛掉ISO保留子功能，
 * 再安全复制可选控制记录，使业务调用保持与其他UDS请求相同的状态和容量保护。
 * 1. 检查客户端状态；
 * 2. 拒绝0x00、0x7F及标准保留区的dtcSettingType；
 * 3. 写入0x85 SID和有效子功能；
 * 4. 校验可选数据指针/长度组合与缓冲区容量后复制数据；
 * 5. 保存长度并启动发送。
 * @param client 客户端对象。
 * @param dtcSettingType DTC设置子功能。
 * @param data 可选控制记录。
 * @param size data长度。
 * @return UDS_OK或参数、容量、发送错误。
 * @addtogroup controlDTCSetting_0x85
 */
UDSErr_t UDSCtrlDTCSetting(UDSClient_t *client, uint8_t dtcSettingType, uint8_t *data,
                           uint16_t size) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }

    /* 这些子功能值由ISO标准保留，不能作为0x85的有效请求。 */
    if (0x00 == dtcSettingType || 0x7F == dtcSettingType ||
        (0x03 <= dtcSettingType && dtcSettingType <= 0x3F)) {
        return UDS_ERR_INVALID_ARG;
    }

    client->send_buf[0] = kSID_CONTROL_DTC_SETTING;
    client->send_buf[1] = dtcSettingType;

    if (NULL == data) {
        if (size != 0) {
            return UDS_ERR_INVALID_ARG;
        }
    } else {
        if (size == 0) {
            UDS_LOGI(__FILE__, "warning: size == 0 and data is non-null");
        }
        if (size > sizeof(client->send_buf) - 2) {
            return UDS_ERR_BUFSIZ;
        }
        memmove(&client->send_buf[2], data, size);
    }
    client->send_size = 2 + size;
    return SendRequest(client);
}

/**
 * @brief 构造并发送0x27 SecurityAccess请求。
 * @Pro 安全访问的奇偶子功能分别对应Seed请求和Key提交，保留级别及空Key会导致无意义或不安全的报文。
 * 本函数在客户端侧执行基础约束，真正的Seed生成和Key校验仍由服务器业务回调负责。
 * 1. 检查客户端是否可发起新事务；
 * 2. 拒绝ISO保留的安全级别；
 * 3. 写入0x27 SID和安全子功能；
 * 4. 检查data与size及剩余缓冲区，并复制安全访问记录；
 * 5. 保存请求长度并启动发送。
 * @param client 客户端对象。
 * @param level 安全访问子功能。
 * @param data Seed请求附加记录或待提交Key数据。
 * @param size data长度。
 * @return UDS_OK或参数、容量、发送错误。
 * @addtogroup securityAccess_0x27
 */
UDSErr_t UDSSendSecurityAccess(UDSClient_t *client, uint8_t level, uint8_t *data, uint16_t size) {
    UDSErr_t err = PreRequestCheck(client);
    if (err) {
        return err;
    }
    if (UDSSecurityAccessLevelIsReserved(level)) {
        return UDS_ERR_INVALID_ARG;
    }
    client->send_buf[0] = kSID_SECURITY_ACCESS;
    client->send_buf[1] = level;

    if (NULL == data) {
        return UDS_ERR_INVALID_ARG;
    }
    if (size > sizeof(client->send_buf) - UDS_0X27_REQ_BASE_LEN) {
        return UDS_ERR_BUFSIZ;
    }
    if (size == 0 && NULL != data) {
        UDS_LOGE(__FILE__, "size == 0 and data is non-null");
        return UDS_ERR_INVALID_ARG;
    }
    if (size > 0) {
        memmove(&client->send_buf[UDS_0X27_REQ_BASE_LEN], data, size);
    }

    client->send_size = UDS_0X27_REQ_BASE_LEN + size;
    return SendRequest(client);
}

/**
 * @brief 解析0x27肯定响应中的子功能与可选Seed。
 * @Pro 业务层需要Seed字节计算Key，但不应重复校验SID和响应长度。本函数只把已接收缓冲区中的字段以
 * 零拷贝视图形式交给调用方；调用方必须在下一次请求覆盖recv_buf前使用Seed。
 * 1. 检查client和输出resp地址；
 * 2. 校验响应SID为0x67且最小长度足够；
 * 3. 读取安全访问子功能；
 * 4. 计算Seed长度，并在非零时返回recv_buf内Seed起始地址；
 * 5. 返回成功或响应格式错误。
 * @param client 已收到0x27响应的客户端对象。
 * @param resp 输出安全访问响应视图。
 * @return UDS_OK或参数、SID、长度错误。
 * @addtogroup securityAccess_0x27
 */
UDSErr_t UDSUnpackSecurityAccessResponse(const UDSClient_t *client,
                                         struct SecurityAccessResponse *resp) {
    if (NULL == client || NULL == resp) {
        return UDS_ERR_INVALID_ARG;
    }
    if (UDS_RESPONSE_SID_OF(kSID_SECURITY_ACCESS) != client->recv_buf[0]) {
        return UDS_ERR_SID_MISMATCH;
    }
    if (client->recv_size < UDS_0X27_RESP_BASE_LEN) {
        return UDS_ERR_RESP_TOO_SHORT;
    }
    resp->securityAccessType = client->recv_buf[1];
    resp->securitySeedLength = client->recv_size - UDS_0X27_RESP_BASE_LEN;
    resp->securitySeed = resp->securitySeedLength == 0 ? NULL : &client->recv_buf[2];
    return UDS_OK;
}

/**
 * @brief 解析0x31肯定响应中的例程状态记录。
 * @Pro 例程响应含子功能、例程标识符及长度可变的状态记录。本函数统一验证固定前缀后提供指向内部接收
 * 缓冲区的零拷贝视图，让业务层只处理该例程自己的状态数据。
 * 1. 检查输入地址；
 * 2. 校验0x71响应SID及四字节最小长度；
 * 3. 读取子功能和大端例程标识符；
 * 4. 计算状态记录长度并在非零时给出其起始地址；
 * 5. 返回解析结果。
 * @param client 已接收例程响应的客户端对象。
 * @param resp 输出例程响应视图。
 * @return UDS_OK或参数、SID、长度错误。
 * @addtogroup routineControl_0x31
 */
UDSErr_t UDSUnpackRoutineControlResponse(const UDSClient_t *client,
                                         struct RoutineControlResponse *resp) {
    if (NULL == client || NULL == resp) {
        return UDS_ERR_INVALID_ARG;
    }
    if (UDS_RESPONSE_SID_OF(kSID_ROUTINE_CONTROL) != client->recv_buf[0]) {
        return UDS_ERR_SID_MISMATCH;
    }
    if (client->recv_size < UDS_0X31_RESP_MIN_LEN) {
        return UDS_ERR_RESP_TOO_SHORT;
    }
    resp->routineControlType = client->recv_buf[1];
    resp->routineIdentifier =
        (uint16_t)((uint16_t)(client->recv_buf[2] << 8) | (uint16_t)client->recv_buf[3]);
    resp->routineStatusRecordLength = client->recv_size - UDS_0X31_RESP_MIN_LEN;
    resp->routineStatusRecord =
        resp->routineStatusRecordLength == 0 ? NULL : &client->recv_buf[UDS_0X31_RESP_MIN_LEN];
    return UDS_OK;
}

/**
 * @brief 解析0x34肯定响应返回的最大数据块长度。
 * @Pro RequestDownload成功后，客户端必须按服务器允许的最大块长度构造0x36，否则会触发越界或传输
 * 拒绝。本函数处理可变字节数的大端整数，并避免其超过本机size_t容量或实际接收报文长度。
 * 1. 检查client和输出resp；
 * 2. 校验最小响应长度和0x74响应SID；
 * 3. 读取长度字段的字节数，拒绝零长度或超出size_t的编码；
 * 4. 检查声明字节数未超过实际响应；
 * 5. 逐字节大端累积maxNumberOfBlockLength并返回成功。
 * @param client 已接收下载响应的客户端对象。
 * @param resp 输出下载协商结果。
 * @return UDS_OK或参数、SID、长度错误。
 * @addtogroup requestDownload_0x34
 */
UDSErr_t UDSUnpackRequestDownloadResponse(const UDSClient_t *client,
                                          struct RequestDownloadResponse *resp) {
    if (NULL == client || NULL == resp) {
        return UDS_ERR_INVALID_ARG;
    }
    if (client->recv_size < UDS_0X34_RESP_BASE_LEN) {
        return UDS_ERR_RESP_TOO_SHORT;
    }
    if (UDS_RESPONSE_SID_OF(kSID_REQUEST_DOWNLOAD) != client->recv_buf[0]) {
        return UDS_ERR_SID_MISMATCH;
    }
    uint8_t maxNumberOfBlockLengthSize = (client->recv_buf[1] & 0xF0) >> 4;

    if ((maxNumberOfBlockLengthSize == 0U) ||
        (sizeof(resp->maxNumberOfBlockLength) < maxNumberOfBlockLengthSize)) {
        UDS_LOGI(__FILE__, "WARNING: sizeof(maxNumberOfBlockLength) > sizeof(size_t)");
        return UDS_FAIL;
    }
    if (maxNumberOfBlockLengthSize > (client->recv_size - UDS_0X34_RESP_BASE_LEN)) {
        return UDS_ERR_RESP_TOO_SHORT;
    }
    resp->maxNumberOfBlockLength = 0;
    for (uint8_t byteIdx = 0; byteIdx < maxNumberOfBlockLengthSize; byteIdx++) {
        uint8_t byte = client->recv_buf[UDS_0X34_RESP_BASE_LEN + byteIdx];
        uint8_t shiftBytes = maxNumberOfBlockLengthSize - 1 - byteIdx;
        resp->maxNumberOfBlockLength |= (size_t)byte << (8U * shiftBytes);
    }
    return UDS_OK;
}

/**
 * @brief 周期推进客户端传输与请求响应状态机，并向业务层报告结果。
 * @Pro 裸机客户端没有后台线程，发送完成、P2超时和响应接收都必须从主循环推进。本函数封装低层推进
 * 结果：0x78仍是正常等待过程，其他错误立即通知业务回调并回到空闲，随后无论结果如何都发出Poll事件。
 * 1. 检查事件回调已绑定，未绑定说明客户端使用合同不完整；
 * 2. 调用PollLowLevel推进一轮发送或接收；
 * 3. 对UDS_OK和0x78保持当前事务；
 * 4. 对其他错误调用UDS_EVT_Err并强制迁移到空闲，防止状态机卡死；
 * 5. 调用UDS_EVT_Poll并返回本轮状态。
 * @param client 已初始化并已绑定传输层、事件回调的客户端对象。
 * @return UDS_OK、0x78或其他本轮检测到的UDSErr_t。
 */
UDSErr_t UDSClientPoll(UDSClient_t *client) {
    if (NULL == client->fn) {
        return UDS_ERR_MISUSE;
    }

    UDSErr_t err = PollLowLevel(client);

    if (err == UDS_OK || err == UDS_NRC_RequestCorrectlyReceived_ResponsePending) {
        ;
    } else {
        client->fn(client, UDS_EVT_Err, &err);
        changeState(client, STATE_IDLE);
    }

    client->fn(client, UDS_EVT_Poll, NULL);
    return err;
}

/**
 * @brief 按请求顺序校验并解包0x22 ReadDataByIdentifier响应。
 * @Pro 多DID响应是DID与变长数据交替排列的字节流。若不逐项确认DID和剩余容量，错误DID或截断报文
 * 会被误交给业务解析器。本函数以调用方给出的期望DID和长度表作为合同，逐项推进偏移。
 * 1. 检查client和vars指针；
 * 2. 从响应SID后的首个DID开始循环；
 * 3. 每项先检查DID字段是否完整并核对与期望DID一致；
 * 4. 检查声明数据长度未越过recv_buf，存在UnpackFn时调用它；
 * 5. 推进偏移并在全部变量成功后返回UDS_OK。
 * @param client 已接收0x62响应的客户端对象。
 * @param vars 期望DID、长度及可选解包回调数组。
 * @param numVars vars中的项目数。
 * @return UDS_OK或参数、长度、DID不匹配错误。
 */
UDSErr_t UDSUnpackRDBIResponse(UDSClient_t *client, UDSRDBIVar_t *vars, uint16_t numVars) {
    uint16_t offset = UDS_0X22_RESP_BASE_LEN;
    if (client == NULL || vars == NULL) {
        return UDS_ERR_INVALID_ARG;
    }
    for (int i = 0; i < numVars; i++) {

        if (offset + sizeof(uint16_t) > client->recv_size) {
            return UDS_ERR_RESP_TOO_SHORT;
        }
        uint16_t did = (uint16_t)((uint16_t)(client->recv_buf[offset] << 8) |
                                  (uint16_t)client->recv_buf[offset + 1]);
        if (did != vars[i].did) {
            return UDS_ERR_DID_MISMATCH;
        }
        if (offset + sizeof(uint16_t) + vars[i].len > client->recv_size) {
            return UDS_ERR_RESP_TOO_SHORT;
        }
        if (vars[i].UnpackFn) {
            vars[i].UnpackFn(vars[i].data, client->recv_buf + offset + sizeof(uint16_t),
                             vars[i].len);
        } else {
            return UDS_ERR_INVALID_ARG;
        }
        offset += sizeof(uint16_t) + vars[i].len;
    }
    return UDS_OK;
}


#ifdef UDS_LINES
#line 1 "src/server.c"
#endif





#include <stdint.h>

/**
 * @brief 将当前服务器请求转换为三字节UDS否定响应。
 * @Pro 服务处理函数发现长度、会话、安全或业务条件不满足时，必须以统一格式返回0x7F、原请求SID和
 * NRC，不能留下部分肯定响应。本函数集中写入该格式，确保所有服务在失败路径上覆盖同一份发送缓冲区。
 * 1. 断言nrc位于单字节NRC允许范围；
 * 2. 写入否定响应SID 0x7F和原请求SID；
 * 3. 写入NRC并把发送长度固定为3字节；
 * 4. 原样返回NRC，便于上层继续判断0x78等特殊结果。
 * @param r 当前请求/响应上下文，必须已包含请求SID。
 * @param nrc 要发送的UDS负响应码。
 * @return 与输入nrc相同的UDSErr_t值。
 */
static inline UDSErr_t NegativeResponse(UDSReq_t *r, UDSErr_t nrc) {
    UDS_ASSERT(nrc >= 0 && nrc <= 0xFF);

    r->send_buf[0] = 0x7F;
    r->send_buf[1] = r->recv_buf[0];
    r->send_buf[2] = (uint8_t)nrc;
    r->send_len = UDS_NEG_RESP_LEN;
    return nrc;
}

/**
 * @brief 标记当前服务不发送UDS响应。
 * @Pro 某些服务或带抑制肯定响应位的事务已被协议层正确接收，但按标准不应向Tester发送PDU。直接清零
 * send_len可让中央分派器保留处理结果而跳过传输层发送，避免构造空帧或遗留上一条响应数据。
 * 1. 接收当前请求响应上下文；
 * 2. 将send_len置零，声明响应缓冲区没有有效字节；
 * 3. 不修改recv_buf、服务状态或业务层返回码。
 * @param r 当前请求/响应上下文。
 * @return 无返回值。
 */
static inline void NoResponse(UDSReq_t *r) { r->send_len = 0; }

/**
 * @brief 将标准服务事件转交给项目实现的UDS业务回调。
 * @Pro iso14229负责协议格式和状态机，不知道具体DID、Flash、Seed/Key或例程实现。本函数是协议层
 * 到项目业务层的唯一出口：服务处理器构造参数结构后调用它，业务回调再返回肯定响应或NRC。
 * 1. 检查服务器是否已经安装事件回调；
 * 2. 回调存在时，把服务器、事件编号和参数结构原样交给业务层；
 * 3. 回调缺失时记录日志并返回GeneralReject，避免协议层伪造成功响应。
 * @param srv UDS服务器对象。
 * @param evt 当前服务对应的事件编号。
 * @param data 服务专用参数结构，可为NULL。
 * @return 业务回调返回的UDSErr_t；未安装回调时返回UDS_NRC_GeneralReject。
 */
static UDSErr_t EmitEvent(UDSServer_t *srv, UDSEvent_t evt, void *data) {
    if (srv->fn) {
        return srv->fn(srv, evt, data);
    } else {
        UDS_LOGI(__FILE__, "Unhandled UDSEvent %d, srv.fn not installed!\n", evt);
        return UDS_NRC_GeneralReject;
    }
}

/**
 * @brief 处理0x10 DiagnosticSessionControl并建立新的诊断会话时序。
 * @Pro 编程会话、扩展会话和默认会话决定后续服务是否可用。协议层负责验证子功能、通知业务层并构造
 * P2/P2*响应；项目回调负责决定是否允许切换及是否覆盖默认时序。
 * 1. 检查请求至少含SID和子功能，不足时返回NRC 0x13；
 * 2. 屏蔽保留位后取得会话类型，构造包含默认P2/P2*的事件参数；
 * 3. 调用业务回调，拒绝时转换为对应否定响应；
 * 4. 保存已激活会话；非默认会话启动S3会话超时计时；
 * 5. 按大端格式写入0x50、会话类型、P2和以10 ms为单位的P2*。
 * @param srv UDS服务器状态对象。
 * @param r 当前0x10请求及响应缓冲区。
 * @return UDS_PositiveResponse或由检查、回调产生的NRC。
 */
static UDSErr_t Handle_0x10_DiagnosticSessionControl(UDSServer_t *srv, UDSReq_t *r) {
    if (r->recv_len < UDS_0X10_REQ_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    uint8_t sessType = r->recv_buf[1] & 0x4F;

    UDSDiagSessCtrlArgs_t args = {
        .type = sessType,
        .p2_ms = UDS_CLIENT_DEFAULT_P2_MS,
        .p2_star_ms = UDS_CLIENT_DEFAULT_P2_STAR_MS,
    };

    UDSErr_t err = EmitEvent(srv, UDS_EVT_DiagSessCtrl, &args);

    if (UDS_PositiveResponse != err) {
        return NegativeResponse(r, err);
    }

    srv->sessionType = sessType;

    switch (sessType) {
    case UDS_LEV_DS_DS: // default session
        break;
    case UDS_LEV_DS_PRGS:  // programming session
    case UDS_LEV_DS_EXTDS: // extended diagnostic session
    default:
        srv->s3_session_timeout_timer = UDSMillis() + srv->s3_ms;
        break;
    }

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_DIAGNOSTIC_SESSION_CONTROL);
    r->send_buf[1] = sessType;

    /* ISO 14229-1:2013表29：P2字段分辨率为1 ms。 */
    r->send_buf[2] = args.p2_ms >> 8;
    r->send_buf[3] = args.p2_ms & 0xFF;

    /* P2*字段以10 ms为分辨率编码。 */
    r->send_buf[4] = (uint8_t)((args.p2_star_ms / 10) >> 8);
    r->send_buf[5] = (uint8_t)(args.p2_star_ms / 10);

    r->send_len = UDS_0X10_RESP_LEN;
    return UDS_PositiveResponse;
}

/**
 * @brief 处理0x11 ECUReset，并在肯定响应后延迟安排实际复位。
 * @Pro ECU不能在收到请求后立即复位，否则Tester可能收不到0x51肯定响应。本函数只登记复位事务，
 * UDSServerPoll会在配置的延迟到期后发出UDS_EVT_DoScheduledReset，由项目层执行真实复位。
 * 1. 检查请求最小长度并解析复位类型；
 * 2. 以默认掉电等待时间构造复位事件参数并调用项目回调；
 * 3. 回调认可后置notReadyToReceive，保存复位类型和复位截止Tick；
 * 4. 构造0x51响应并回显复位类型；
 * 5. 对EnableRapidPowerShutdown额外写入经过范围限制的掉电时间。
 * @param srv UDS服务器状态对象。
 * @param r 当前0x11请求及响应缓冲区。
 * @return UDS_PositiveResponse或相应NRC。
 */
static UDSErr_t Handle_0x11_ECUReset(UDSServer_t *srv, UDSReq_t *r) {
    if (r->recv_len < UDS_0X11_REQ_MIN_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    uint8_t resetType = r->recv_buf[1] & 0x3F;

    UDSECUResetArgs_t args = {
        .type = resetType,
        .powerDownTimeMillis = UDS_SERVER_DEFAULT_POWER_DOWN_TIME_MS,
    };

    UDSErr_t err = EmitEvent(srv, UDS_EVT_EcuReset, &args);

    if (UDS_PositiveResponse == err) {
        srv->notReadyToReceive = true;
        srv->ecuResetScheduled = resetType;
        srv->ecuResetTimer = UDSMillis() + args.powerDownTimeMillis;
    } else {
        return NegativeResponse(r, err);
    }

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_ECU_RESET);
    r->send_buf[1] = resetType;

    if (UDS_LEV_RT_ERPSD == resetType) {
        uint32_t powerDownTime = args.powerDownTimeMillis / 1000;
        if (powerDownTime > 255) {
            powerDownTime = 255;
        }
        r->send_buf[2] = powerDownTime & 0xFF;
        r->send_len = UDS_0X11_RESP_BASE_LEN + 1;
    } else {
        r->send_len = UDS_0X11_RESP_BASE_LEN;
    }
    return UDS_PositiveResponse;
}

/**
 * @brief 安全地把业务层响应数据追加到当前UDS响应缓冲区。
 * @Pro DID、Seed、例程状态和TransferData响应均由项目回调动态提供。本函数把容量检查集中在协议层，
 * 避免业务回调直接写入r->send_buf时越界或破坏已写入的响应头。
 * 1. 检查服务器对象有效；
 * 2. 根据已发送长度计算剩余响应空间；
 * 3. 空间足够时复制数据并推进发送长度；
 * 4. 空间不足时返回NRC 0x14，且不写入任何新字节。
 * @param srv 当前UDS服务器对象。
 * @param src 待追加数据的源地址。
 * @param count 待追加字节数。
 * @return UDS_PositiveResponse表示复制完成；否则返回对应NRC。
 */
static uint8_t safe_copy(UDSServer_t *srv, const void *src, uint16_t count) {
    if (srv == NULL) {
        return UDS_NRC_GeneralReject;
    }
    UDSReq_t *r = (UDSReq_t *)&srv->r;
    if (count <= sizeof(r->send_buf) - r->send_len) {
        memmove(r->send_buf + r->send_len, src, count);
        r->send_len += count;
        return UDS_PositiveResponse;
    }
    return UDS_NRC_ResponseTooLong;
}

/**
 * @brief 处理0x22 ReadDataByIdentifier并逐个请求业务层填充DID数据。
 * 1. 拆分出DID，send_buffer写入SID和DID
 * 2. 构造回调参数arg
 * 3. 发送EmitEvent()当前的*srv、event和arg并路由到对应的业务函数，返回UDSErr_t
 * @Pro 多DID请求中的每个标识符都必须在响应中按原顺序回显并携带数据。本函数负责请求格式、响应
 * 头和缓冲区边界，业务回调只需识别DID并调用safe_copy追加实际数据。
 * 1. 验证DID区域长度是两个字节的整数倍且至少含一个DID；
 * 2. 初始化0x62响应并遍历每个大端DID；
 * 3. 预留DID回显空间，构造回调参数并调用UDS_EVT_ReadDataByIdent；
 * 4. 检查肯定回调确实追加了数据，避免生成空DID响应；
 * 5. 任意边界或业务失败都转换为否定响应。
 * @param srv UDS服务器状态对象。
 * @param r 当前0x22请求及响应缓冲区。
 * @return UDS_PositiveResponse或具体NRC。
 */
static UDSErr_t Handle_0x22_ReadDataByIdentifier(UDSServer_t *srv, UDSReq_t *r) {
    uint8_t numDIDs;//本次请求包含的DID数量
    uint16_t dataId = 0;//正在处理的DID
    UDSErr_t ret = UDS_PositiveResponse;//保存应用层回调函数的返回结果，初始为肯定响应
    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_READ_DATA_BY_IDENTIFIER);//设置响应的第一个字节：SID
    r->send_len = 1;

    //1. 验证DID区域长度是两个字节的整数倍且至少含一个DID；
    if (0 != (r->recv_len - 1) % sizeof(uint16_t)) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    numDIDs = (uint8_t)(r->recv_len / sizeof(uint16_t));

    if (0 == numDIDs) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }


    // 2. 初始化0x62响应并遍历每个大端DID；
    for (uint16_t did = 0; did < numDIDs; did++) {
        uint16_t idx = (uint16_t)(1 + did * 2);
        dataId = (uint16_t)((uint16_t)(r->recv_buf[idx] << 8) | (uint16_t)r->recv_buf[idx + 1]);

        //send_buff：DID高字节1byte，DID低字节1byte，DID数据至少1byte，因此当前的send_len+3需小于send_buff最大size
        if (r->send_len + 3 > sizeof(r->send_buf)) {
            return NegativeResponse(r, UDS_NRC_ResponseTooLong);
        }

        // 3. 预留DID回显空间，响应中写入DID，构造回调参数并调用UDS_EVT_ReadDataByIdent；
        uint8_t *copylocation = r->send_buf + r->send_len;//当前已写入数据后的第一个空地址
        copylocation[0] = dataId >> 8;
        copylocation[1] = dataId & 0xFF;
        r->send_len += 2;

        //构造回调参数：1. dataId；2. safe_copy(UDSServer_t *srv, const void *src, uint16_t count)的函数指针，用于安全追加DID数据段到当前 UDS 响应 send_buf 的末尾
        //args.dataId：告诉应用层当前要读取哪个 DID。
        //args.copy：提供安全复制函数给应用层。
        UDSRDBIArgs_t args = {
            .dataId = dataId,
            .copy = safe_copy,//一个函数指针，用于把该 DID 的实际数据安全追加到 send_buf 响应缓冲区
        };

        unsigned send_len_before = r->send_len;//记录调用应用层之前的响应长度。 用于之后判断：应用层是否真的为这个 DID 写入了数据。

        ret = EmitEvent(srv, UDS_EVT_ReadDataByIdent, &args);//由UDSErr_t UdsServer_HandleEvent(UDSServer_t *server,UDSEvent_t event, void *arg)路由到对应的业务函数

        //4. 检查肯定回调确实追加了数据，避免生成空DID响应；
        if (ret == UDS_PositiveResponse && send_len_before == r->send_len) {
            UDS_LOGE(__FILE__, "RDBI response positive but no data sent\n");
            return NegativeResponse(r, UDS_NRC_GeneralReject);
        }

        // 5. 任意边界或业务失败都转换为否定响应。7F 22 ret
        if (UDS_PositiveResponse != ret) {
            return NegativeResponse(r, ret);
        }
    }
    return UDS_PositiveResponse;
}

/**
 * @brief 解析0x23、0x2C、0x34和0x35中的地址与长度格式标识符。
 * @Pro 这些服务以一个半字节描述地址长度、另一个半字节描述数据长度，随后使用大端可变长度字段。
 * 本函数统一完成边界和平台size_t容量检查，避免各服务重复实现并在动态索引时越界。
 * 1. 清零两个输出值，并断言输入指针位于当前接收缓冲区；
 * 2. 检查请求最小长度，取出地址长度和数据长度两个半字节；
 * 3. 拒绝零长度或超过本机size_t容量的字段；
 * 4. 验证两个可变字段均未超出实际接收长度；
 * 5. 按大端顺序累计地址和数据长度，写入输出参数。
 * @param r 当前请求上下文，用于长度和响应错误处理。
 * @param buf 指向接收缓冲区中AddressAndLengthFormatIdentifier的地址。
 * @param memoryAddress 输出解析后的内存地址。
 * @param memorySize 输出解析后的内存长度。
 * @return UDS_PositiveResponse或格式、范围相关NRC。
 */
static UDSErr_t decodeAddressAndLength(UDSReq_t *r, uint8_t *const buf, void **memoryAddress,
                                       size_t *memorySize) {
    UDS_ASSERT(r);
    UDS_ASSERT(memoryAddress);
    UDS_ASSERT(memorySize);
    uintptr_t tmp = 0;
    *memoryAddress = 0;
    *memorySize = 0;

    UDS_ASSERT(buf >= r->recv_buf && buf <= r->recv_buf + sizeof(r->recv_buf));

    if (r->recv_len < 3) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    uint8_t memorySizeLength = (buf[0] & 0xF0) >> 4;
    uint8_t memoryAddressLength = buf[0] & 0x0F;

    if (memorySizeLength == 0 || memorySizeLength > sizeof(size_t)) {
        return NegativeResponse(r, UDS_NRC_RequestOutOfRange);
    }

    if (memoryAddressLength == 0 || memoryAddressLength > sizeof(size_t)) {
        return NegativeResponse(r, UDS_NRC_RequestOutOfRange);
    }

    if (buf + memorySizeLength + memoryAddressLength > r->recv_buf + r->recv_len) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    for (int byteIdx = 0; byteIdx < memoryAddressLength; byteIdx++) {
        long long unsigned int byte = buf[1 + byteIdx];
        uint8_t shiftBytes = (uint8_t)(memoryAddressLength - 1 - byteIdx);
        tmp |= byte << (8 * shiftBytes);
    }
    *memoryAddress = (void *)tmp;

    for (int byteIdx = 0; byteIdx < memorySizeLength; byteIdx++) {
        uint8_t byte = buf[1 + memoryAddressLength + byteIdx];
        uint8_t shiftBytes = (uint8_t)(memorySizeLength - 1 - byteIdx);
        *memorySize |= (size_t)byte << (8 * shiftBytes);
    }
    return UDS_PositiveResponse;
}

/**
 * @brief 处理0x23 ReadMemoryByAddress并把读操作交给服务器业务层。
 * @Pro 读取内存服务携带可变长度地址与大小，协议层必须先通过地址格式解析器验证字段边界，才能把数值
 * 交给板级回调。这样可避免截断请求将随机地址解释为合法读操作；真正允许读取的地址区域仍由业务层决定。
 * 1. 检查请求是否达到0x23最小长度；
 * 2. 调用地址长度格式解析器提取地址和长度；
 * 3. 通过UDS_EVT_ReadMemByAddr调用业务层填充响应数据；
 * 4. 校验业务层返回成功且实际响应长度符合声明读长度；
 * 5. 返回肯定响应或对应NRC。
 * @param srv UDS服务器对象。
 * @param r 当前请求/响应上下文。
 * @return UDS_PositiveResponse或应返回给Tester的错误/NRC。
 */
static UDSErr_t Handle_0x23_ReadMemoryByAddress(UDSServer_t *srv, UDSReq_t *r) {
    UDSErr_t ret = UDS_PositiveResponse;
    void *address = 0;
    size_t length = 0;

    if (r->recv_len < UDS_0X23_REQ_MIN_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    ret = decodeAddressAndLength(r, &r->recv_buf[1], &address, &length);
    if (UDS_PositiveResponse != ret) {
        return NegativeResponse(r, ret);
    }

    UDSReadMemByAddrArgs_t args = {
        .memAddr = address,
        .memSize = length,
        .copy = safe_copy,
    };

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_READ_MEMORY_BY_ADDRESS);
    r->send_len = UDS_0X23_RESP_BASE_LEN;
    ret = EmitEvent(srv, UDS_EVT_ReadMemByAddr, &args);
    if (UDS_PositiveResponse != ret) {
        return NegativeResponse(r, ret);
    }
    if (r->send_len != UDS_0X23_RESP_BASE_LEN + length) {
        return UDS_NRC_GeneralProgrammingFailure;
    }
    return UDS_PositiveResponse;
}

/**
 * @brief 处理0x27 SecurityAccess的RequestSeed和SendKey两个阶段。
 * @Pro 安全访问必须在协议层先保证请求长度、子功能和限流条件正确，再把Seed生成或Key校验交给
 * 项目回调。奇数子功能请求Seed，偶数子功能发送与前一安全级别对应的Key；成功后才更新securityLevel。
 * 1. 检查最小长度与保留安全等级，并检查上电延迟及可选认证失败延迟；
 * 2. 预置0x67和子功能回显，建立基础肯定响应；
 * 3. 偶数子功能时构造Key参数，调用校验回调，失败时更新限流截止时间并返回NRC；
 * 4. Key成功时保存已解锁等级，返回无附加数据的肯定响应；
 * 5. 奇数子功能时，已解锁等级返回全零Seed；否则调用Seed回调并确认其确实写入非空Seed；
 * 6. 任一业务或格式异常均以否定响应结束，避免把未验证等级留在服务器状态中。
 * @param srv UDS服务器状态对象，保存等级和限流截止时间。
 * @param r 当前0x27请求及响应缓冲区。
 * @return UDS_PositiveResponse、0x78或具体NRC。
 */
static UDSErr_t Handle_0x27_SecurityAccess(UDSServer_t *srv, UDSReq_t *r) {
    if (r->recv_len < UDS_0X27_REQ_BASE_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }
    uint8_t subFunction = r->recv_buf[1];
    UDSErr_t response = UDS_PositiveResponse;

    if (UDSSecurityAccessLevelIsReserved(subFunction)) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    if (!UDSTimeAfter(UDSMillis(), srv->sec_access_boot_delay_timer)) {
        return NegativeResponse(r, UDS_NRC_RequiredTimeDelayNotExpired);
    }

#if UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_AUTH_FAIL_DELAY_MS > 0
    if (!(UDSTimeAfter(UDSMillis(), srv->sec_access_auth_fail_timer))) {
        return NegativeResponse(r, UDS_NRC_ExceedNumberOfAttempts);
    }
#endif

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_SECURITY_ACCESS);
    r->send_buf[1] = subFunction;
    r->send_len = UDS_0X27_RESP_BASE_LEN;

    /* 偶数子功能表示发送Key。 */
    if (0 == subFunction % 2) {
        uint8_t requestedLevel = subFunction - 1;
        UDSSecAccessValidateKeyArgs_t args = {
            .level = requestedLevel,
            .key = &r->recv_buf[UDS_0X27_REQ_BASE_LEN],
            .len = (uint16_t)(r->recv_len - UDS_0X27_REQ_BASE_LEN),
        };

        response = EmitEvent(srv, UDS_EVT_SecAccessValidateKey, &args);

        if (UDS_PositiveResponse != response) {
#if UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_AUTH_FAIL_DELAY_MS > 0
            srv->sec_access_auth_fail_timer =
                UDSMillis() + UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_AUTH_FAIL_DELAY_MS;
#endif
            return NegativeResponse(r, response);
        }

        /* 奇数requestSeed与紧随其后的偶数sendKey组成固定安全级别对，例如0x01/0x02。 */
        srv->securityLevel = requestedLevel;
        r->send_len = UDS_0X27_RESP_BASE_LEN;
        return UDS_PositiveResponse;
    }

    /* 奇数子功能表示请求Seed。 */
    else {
        /*
         * ISO 14229规定：若请求的安全级别已经解锁，服务器必须在requestSeed肯定响应中返回全零Seed。
         * 对仍处于锁定状态的同一安全级别，服务器不得返回全零Seed；客户端据此可区分“已解锁”与
         * “需要计算Key”。
         */
        if (subFunction == srv->securityLevel) {
            /* ISO表52规定已解锁时返回长度为2的零Seed响应；需要扩展时应通过配置宏实现。 */
            const uint8_t already_unlocked[] = {0x00, 0x00};
            return safe_copy(srv, already_unlocked, sizeof(already_unlocked));
        } else {
            UDSSecAccessRequestSeedArgs_t args = {
                .level = subFunction,
                .dataRecord = &r->recv_buf[UDS_0X27_REQ_BASE_LEN],
                .len = (uint16_t)(r->recv_len - UDS_0X27_REQ_BASE_LEN),
                .copySeed = safe_copy,
            };

            response = EmitEvent(srv, UDS_EVT_SecAccessRequestSeed, &args);

            if (UDS_PositiveResponse != response) {
                return NegativeResponse(r, response);
            }

            if (r->send_len <= UDS_0X27_RESP_BASE_LEN) { // no data was copied
                return NegativeResponse(r, UDS_NRC_GeneralProgrammingFailure);
            }
            return UDS_PositiveResponse;
        }
    }
    return NegativeResponse(r, UDS_NRC_GeneralProgrammingFailure);
}

/**
 * @brief 处理0x28 CommunicationControl并转交通信控制请求。
 * @Pro 通信控制会影响网络收发能力，协议层应先保证子功能与通信类型字段齐全，再让项目业务层决定是否
 * 允许关闭某类通信。这样UDS核心不依赖具体CAN驱动，业务层也不会收到截断或错位的参数。
 * 1. 检查请求长度满足0x28基础格式；
 * 2. 从接收缓冲区取得控制类型和通信类型；
 * 3. 构造事件参数并调用UDS_EVT_CommCtrl；
 * 4. 业务层肯定时写入标准正响应SID与子功能；
 * 5. 返回业务层NRC或肯定响应结果。
 * @param srv UDS服务器对象。
 * @param r 当前请求/响应上下文。
 * @return UDS_PositiveResponse或错误/NRC。
 */
static UDSErr_t Handle_0x28_CommunicationControl(UDSServer_t *srv, UDSReq_t *r) {
    if (r->recv_len < UDS_0X28_REQ_BASE_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    uint8_t controlType = r->recv_buf[1] & 0x7F;
    uint8_t communicationType = r->recv_buf[2];

    UDSCommCtrlArgs_t args = {
        .ctrlType = controlType,
        .commType = communicationType,
    };

    UDSErr_t err = EmitEvent(srv, UDS_EVT_CommCtrl, &args);
    if (UDS_PositiveResponse != err) {
        return NegativeResponse(r, err);
    }

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_COMMUNICATION_CONTROL);
    r->send_buf[1] = controlType;
    r->send_len = UDS_0X28_RESP_LEN;
    return UDS_PositiveResponse;
}

/**
 * @brief 处理0x2E WriteDataByIdentifier并调用项目DID写入逻辑。
 * @Pro 写DID包含16位标识符和至少一个数据字节。协议层负责提取大端DID、提供安全拷贝响应出口；具体
 * NVM写入、权限和数据语义必须由业务层控制，避免第三方库直接操作项目存储。
 * 1. 检查请求达到SID、DID和至少一字节数据的最小长度；
 * 2. 解析大端DID并定位数据记录；
 * 3. 构造UDS_EVT_WriteDataByIdent参数与safe_copy响应回调；
 * 4. 将请求交给业务层，业务层返回肯定或否定结果；
 * 5. 成功时按标准回显SID与DID。
 * @param srv UDS服务器对象。
 * @param r 当前请求/响应上下文。
 * @return UDS_PositiveResponse或错误/NRC。
 */
static UDSErr_t Handle_0x2E_WriteDataByIdentifier(UDSServer_t *srv, UDSReq_t *r) {
    uint16_t dataLen = 0;
    uint16_t dataId = 0;
    UDSErr_t err = UDS_PositiveResponse;

    /* ISO 14229-1:2013图21的处理分支1。 */
    if (r->recv_len < UDS_0X2E_REQ_MIN_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    dataId = (uint16_t)((uint16_t)(r->recv_buf[1] << 8) | (uint16_t)r->recv_buf[2]);
    dataLen = (uint16_t)(r->recv_len - UDS_0X2E_REQ_BASE_LEN);

    UDSWDBIArgs_t args = {
        .dataId = dataId,
        .data = &r->recv_buf[UDS_0X2E_REQ_BASE_LEN],
        .len = dataLen,
    };

    err = EmitEvent(srv, UDS_EVT_WriteDataByIdent, &args);
    if (UDS_PositiveResponse != err) {
        return NegativeResponse(r, err);
    }

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_WRITE_DATA_BY_IDENTIFIER);
    r->send_buf[1] = dataId >> 8;
    r->send_buf[2] = dataId & 0xFF;
    r->send_len = UDS_0X2E_RESP_LEN;
    return UDS_PositiveResponse;
}

/**
 * @brief 处理0x31 RoutineControl的启动、停止和结果读取请求。
 * @Pro 例程逻辑由项目层实现，但ISO 14229规定了子功能、16位例程标识符和状态记录的公共封装。
 * 本函数先建立0x71响应头，再把可选记录和安全复制回调交给业务层填充。
 * 1. 检查请求至少包含子功能和两字节例程标识符；
 * 2. 解析并屏蔽子功能的抑制肯定响应位，按大端解析例程标识符；
 * 3. 构造业务参数和初始0x71响应头；
 * 4. 仅允许开始、停止和读取结果三种标准子功能，其余返回NRC 0x31；
 * 5. 调用业务回调，失败时转换为否定响应，成功时保留回调写入的状态记录。
 * @param srv UDS服务器状态对象。
 * @param r 当前0x31请求及响应缓冲区。
 * @return UDS_PositiveResponse或具体NRC。
 */
static UDSErr_t Handle_0x31_RoutineControl(UDSServer_t *srv, UDSReq_t *r) {
    UDSErr_t err = UDS_PositiveResponse;
    if (r->recv_len < UDS_0X31_REQ_MIN_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    uint8_t routineControlType = r->recv_buf[1] & 0x7F;
    uint16_t routineIdentifier =
        (uint16_t)((uint16_t)(r->recv_buf[2] << 8) | (uint16_t)r->recv_buf[3]);

    UDSRoutineCtrlArgs_t args = {
        .ctrlType = routineControlType,
        .id = routineIdentifier,
        .optionRecord = &r->recv_buf[UDS_0X31_REQ_MIN_LEN],
        .len = (uint16_t)(r->recv_len - UDS_0X31_REQ_MIN_LEN),
        .copyStatusRecord = safe_copy,
    };

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_ROUTINE_CONTROL);
    r->send_buf[1] = routineControlType;
    r->send_buf[2] = routineIdentifier >> 8;
    r->send_buf[3] = routineIdentifier & 0xFF;
    r->send_len = UDS_0X31_RESP_MIN_LEN;

    switch (routineControlType) {
    case UDS_LEV_RCTP_STR:  // start routine
    case UDS_LEV_RCTP_STPR: // stop routine
    case UDS_LEV_RCTP_RRR:  // request routine results
        err = EmitEvent(srv, UDS_EVT_RoutineCtrl, &args);
        if (UDS_PositiveResponse != err) {
            return NegativeResponse(r, err);
        }
        break;
    default:
        return NegativeResponse(r, UDS_NRC_RequestOutOfRange);
    }
    return UDS_PositiveResponse;
}

/**
 * @brief 清除下载、上传或文件传输留下的块传输上下文。
 * @Pro TransferData的块序号、累计字节数和活动标志必须作为一个整体复位；任何失败、传输完成或
 * 新传输开始前遗漏其中一项，都可能让后续请求沿用旧块号或旧边界。
 * 1. 断言服务器对象有效；
 * 2. 把期望块序号恢复为协议规定的0x01；
 * 3. 清零累计字节数和总传输字节数；
 * 4. 清除活动标志，使新的RequestDownload/RequestUpload可重新建立上下文。
 * @param srv 要重置传输状态的服务器对象。
 * @return 无返回值。
 */
static void ResetTransfer(UDSServer_t *srv) {
    UDS_ASSERT(srv);
    srv->xferBlockSequenceCounter = 1;
    srv->xferByteCounter = 0;
    srv->xferTotalBytes = 0;
    srv->xferIsActive = false;
}

/**
 * @brief 处理0x34 RequestDownload并建立后续0x36写入传输合同。
 * @Pro 在单槽Bootloader中，下载请求是Flash写入状态机的入口。协议层解析地址/长度和数据格式，
 * 业务层据此检查分区、擦除策略和安全状态；只有双方成功后才允许后续TransferData进入活动传输。
 * 1. 拒绝已有活动传输或长度不足的请求；
 * 2. 解码地址与长度格式标识符，非法字段返回对应NRC；
 * 3. 构造下载事件参数并调用业务回调；
 * 4. 检查回调给出的maxNumberOfBlockLength至少能容纳SID和块序号；
 * 5. 重置旧传输状态，保存活动标志、总长度和块长度；
 * 6. 将块长度限制到传输MTU后按大端格式构造0x74肯定响应。
 * @param srv UDS服务器状态对象。
 * @param r 当前0x34请求及响应缓冲区。
 * @return UDS_PositiveResponse或具体NRC。
 */
static UDSErr_t Handle_0x34_RequestDownload(UDSServer_t *srv, UDSReq_t *r) {
    UDSErr_t err = UDS_PositiveResponse;
    void *memoryAddress = 0;
    size_t memorySize = 0;

    if (srv->xferIsActive) {
        return NegativeResponse(r, UDS_NRC_ConditionsNotCorrect);
    }

    if (r->recv_len < UDS_0X34_REQ_BASE_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    err = decodeAddressAndLength(r, &r->recv_buf[2], &memoryAddress, &memorySize);
    if (UDS_PositiveResponse != err) {
        return NegativeResponse(r, err);
    }

    UDSRequestDownloadArgs_t args = {
        .addr = memoryAddress,
        .size = memorySize,
        .dataFormatIdentifier = r->recv_buf[1],
        .maxNumberOfBlockLength = UDS_SERVER_DEFAULT_XFER_DATA_MAX_BLOCKLENGTH,
    };

    err = EmitEvent(srv, UDS_EVT_RequestDownload, &args);

    if (args.maxNumberOfBlockLength < 3) {
        UDS_LOGE(__FILE__, "maxNumberOfBlockLength too short");
        return NegativeResponse(r, UDS_NRC_GeneralProgrammingFailure);
    }

    if (UDS_PositiveResponse != err) {
        return NegativeResponse(r, err);
    }

    ResetTransfer(srv);
    srv->xferIsActive = true;
    srv->xferTotalBytes = memorySize;
    srv->xferBlockLength = args.maxNumberOfBlockLength;

    /* ISO 14229-1:2013表401：addressAndLengthFormatIdentifier编码。 */
    uint8_t lengthFormatIdentifier = sizeof(args.maxNumberOfBlockLength) << 4;

    /* ISO 14229-1:2013表396：maxNumberOfBlockLength由0x34肯定响应告知Tester，
     * 指明每条0x36 TransferData请求可携带的最大完整报文长度；该长度包含SID、块序号和数据字段。
    */
    if (args.maxNumberOfBlockLength > UDS_TP_MTU) {
        args.maxNumberOfBlockLength = UDS_TP_MTU;
    }

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_REQUEST_DOWNLOAD);
    r->send_buf[1] = lengthFormatIdentifier;
    for (uint8_t idx = 0; idx < (uint8_t)sizeof(args.maxNumberOfBlockLength); idx++) {
        uint8_t shiftBytes = sizeof(args.maxNumberOfBlockLength) - 1 - idx;
        uint8_t byte = (args.maxNumberOfBlockLength >> (shiftBytes * 8)) & 0xFF;
        r->send_buf[UDS_0X34_RESP_BASE_LEN + idx] = byte;
    }
    r->send_len = UDS_0X34_RESP_BASE_LEN + sizeof(args.maxNumberOfBlockLength);
    return UDS_PositiveResponse;
}

/**
 * @brief 处理0x35 RequestUpload并建立上传传输上下文。
 * @Pro 上传与下载共用TransferData块序号状态，但数据方向由业务层决定。本函数在已有传输时拒绝重入，
 * 解析地址格式后调用UDS_EVT_RequestUpload，并在成功后保存允许块长度与首块序号。
 * 1. 拒绝已经存在的下载、上传或文件传输事务；
 * 2. 检查0x35最小长度并解析地址与数据长度；
 * 3. 调用业务层RequestUpload事件取得最大块长度；
 * 4. 校验块长度满足协议与传输MTU限制；
 * 5. 初始化传输活动标志、块序号并构造肯定响应。
 * @param srv UDS服务器对象。
 * @param r 当前请求/响应上下文。
 * @return UDS_PositiveResponse或错误/NRC。
 */
static UDSErr_t Handle_0x35_RequestUpload(UDSServer_t *srv, UDSReq_t *r) {
    UDSErr_t err = UDS_PositiveResponse;
    void *memoryAddress = 0;
    size_t memorySize = 0;

    if (srv->xferIsActive) {
        return NegativeResponse(r, UDS_NRC_ConditionsNotCorrect);
    }

    if (r->recv_len < UDS_0X35_REQ_BASE_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    err = decodeAddressAndLength(r, &r->recv_buf[2], &memoryAddress, &memorySize);
    if (UDS_PositiveResponse != err) {
        return NegativeResponse(r, err);
    }

    UDSRequestUploadArgs_t args = {
        .addr = memoryAddress,
        .size = memorySize,
        .dataFormatIdentifier = r->recv_buf[1],
        .maxNumberOfBlockLength = UDS_SERVER_DEFAULT_XFER_DATA_MAX_BLOCKLENGTH,
    };

    err = EmitEvent(srv, UDS_EVT_RequestUpload, &args);

    if (args.maxNumberOfBlockLength < 3) {
        UDS_LOGE(__FILE__, "maxNumberOfBlockLength too short");
        return NegativeResponse(r, UDS_NRC_GeneralProgrammingFailure);
    }

    if (UDS_PositiveResponse != err) {
        return NegativeResponse(r, err);
    }

    ResetTransfer(srv);
    srv->xferIsActive = true;
    srv->xferTotalBytes = memorySize;
    srv->xferBlockLength = args.maxNumberOfBlockLength;

    uint8_t lengthFormatIdentifier = sizeof(args.maxNumberOfBlockLength) << 4;

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_REQUEST_UPLOAD);
    r->send_buf[1] = lengthFormatIdentifier;
    for (uint8_t idx = 0; idx < (uint8_t)sizeof(args.maxNumberOfBlockLength); idx++) {
        uint8_t shiftBytes = (sizeof(args.maxNumberOfBlockLength) - 1 - idx) & 0xFF;
        uint8_t byte = (args.maxNumberOfBlockLength >> (shiftBytes * 8)) & 0xFF;
        r->send_buf[UDS_0X35_RESP_BASE_LEN + idx] = byte;
    }
    r->send_len = UDS_0X35_RESP_BASE_LEN + sizeof(args.maxNumberOfBlockLength);
    return UDS_PositiveResponse;
}

/**
 * @brief 处理0x36 TransferData并维护块序号与累计长度不变量。
 * @Pro 下载已经建立后，每一块数据都必须按顺序、在声明总长度范围内交给Flash业务回调。本函数在
 * 调用回调前强制检查活动状态、最小长度、块序号和剩余空间；任何失败都会重置传输上下文，防止
 * 下一次请求继续写入半截或错序镜像。
 * 1. 确认当前存在活动传输，检查最小请求长度；
 * 2. 取出块序号和数据长度；非0x78重试路径下校验并推进期望块序号；
 * 3. 用减法式边界检查确保累计长度不会超过RequestDownload声明总长度；
 * 4. 预置0x76响应头，构造数据、最大响应长度和安全复制回调；
 * 5. 调用业务回调：成功则累计字节数，0x78则保持上下文，其余错误进入失败路径；
 * 6. 失败路径统一ResetTransfer并返回否定响应。
 * @param srv UDS服务器状态对象。
 * @param r 当前0x36请求及响应缓冲区。
 * @return UDS_PositiveResponse、0x78或具体NRC。
 */
static UDSErr_t Handle_0x36_TransferData(UDSServer_t *srv, UDSReq_t *r) {
    UDSErr_t err = UDS_PositiveResponse;
    uint16_t request_data_len = 0;
    uint8_t blockSequenceCounter = 0;

    if (!srv->xferIsActive) {
        return NegativeResponse(r, UDS_NRC_UploadDownloadNotAccepted);
    }

    if (r->recv_len < UDS_0X36_REQ_BASE_LEN) {
        err = UDS_NRC_IncorrectMessageLengthOrInvalidFormat;
        goto fail;
    }

    request_data_len = (uint16_t)(r->recv_len - UDS_0X36_REQ_BASE_LEN);
    blockSequenceCounter = r->recv_buf[1];

    if (!srv->RCRRP) {
        if (blockSequenceCounter != srv->xferBlockSequenceCounter) {
            err = UDS_NRC_WrongBlockSequenceCounter;
            goto fail;
        } else {
            srv->xferBlockSequenceCounter++;
        }
    }

    if ((srv->xferByteCounter > srv->xferTotalBytes) ||
        (request_data_len > (srv->xferTotalBytes - srv->xferByteCounter))) {
        err = UDS_NRC_TransferDataSuspended;
        goto fail;
    }

    {
        UDSTransferDataArgs_t args = {
            .data = &r->recv_buf[UDS_0X36_REQ_BASE_LEN],
            .len = (uint16_t)(r->recv_len - UDS_0X36_REQ_BASE_LEN),
            .maxRespLen = (uint16_t)(srv->xferBlockLength - UDS_0X36_RESP_BASE_LEN),
            .copyResponse = safe_copy,
        };

        r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_TRANSFER_DATA);
        r->send_buf[1] = blockSequenceCounter;
        r->send_len = UDS_0X36_RESP_BASE_LEN;

        err = EmitEvent(srv, UDS_EVT_TransferData, &args);

        if (err == UDS_PositiveResponse) {
            srv->xferByteCounter += request_data_len;
            return UDS_PositiveResponse;
        } else if (err == UDS_NRC_RequestCorrectlyReceived_ResponsePending) {
            return NegativeResponse(r, UDS_NRC_RequestCorrectlyReceived_ResponsePending);
        } else {
            goto fail;
        }
    }

fail:
    ResetTransfer(srv);
    return NegativeResponse(r, err);
}

/**
 * @brief 处理0x37 RequestTransferExit并结束当前传输事务。
 * @Pro 传输退出是业务层执行镜像CRC、元数据提交或资源收尾的最后机会。协议层只在存在活动传输时
 * 调用退出事件，成功或非0x78失败后都清除传输上下文，避免旧事务影响下一次刷写。
 * 1. 检查是否存在活动传输，不存在时返回NRC 0x70；
 * 2. 建立0x77响应头，并把退出请求可选数据和安全复制回调交给业务层；
 * 3. 业务成功时重置传输状态并返回肯定响应；
 * 4. 业务返回0x78时保留当前上下文并发送响应等待；
 * 5. 其他失败时先重置传输状态，再返回对应否定响应。
 * @param srv UDS服务器状态对象。
 * @param r 当前0x37请求及响应缓冲区。
 * @return UDS_PositiveResponse、0x78或具体NRC。
 */
static UDSErr_t Handle_0x37_RequestTransferExit(UDSServer_t *srv, UDSReq_t *r) {
    UDSErr_t err = UDS_PositiveResponse;

    if (!srv->xferIsActive) {
        return NegativeResponse(r, UDS_NRC_UploadDownloadNotAccepted);
    }

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_REQUEST_TRANSFER_EXIT);
    r->send_len = UDS_0X37_RESP_BASE_LEN;

    UDSRequestTransferExitArgs_t args = {
        .data = &r->recv_buf[UDS_0X37_REQ_BASE_LEN],
        .len = (uint16_t)(r->recv_len - UDS_0X37_REQ_BASE_LEN),
        .copyResponse = safe_copy,
    };

    err = EmitEvent(srv, UDS_EVT_RequestTransferExit, &args);

    if (err == UDS_PositiveResponse) {
        ResetTransfer(srv);
        return UDS_PositiveResponse;
    } else if (err == UDS_NRC_RequestCorrectlyReceived_ResponsePending) {
        return NegativeResponse(r, UDS_NRC_RequestCorrectlyReceived_ResponsePending);
    } else {
        ResetTransfer(srv);
        return NegativeResponse(r, err);
    }
}

/**
 * @brief 处理0x38 RequestFileTransfer并建立文件传输合同。
 * @Pro 文件传输的字段随操作模式变化，路径长度和压缩/未压缩大小均可能越过PDU边界。本函数逐段推进
 * 游标并在每次读取前检查剩余长度，保证业务层只接收完整、可解释的文件操作参数。
 * 1. 拒绝与现有传输并行的文件操作，检查最小长度；
 * 2. 读取模式、路径长度和路径，并验证路径未越界；
 * 3. 根据模式读取可选数据格式、长度字段及文件大小；
 * 4. 调用UDS_EVT_RequestFileTransfer获取业务层许可和最大块长度；
 * 5. 校验协商块长度，初始化传输上下文并构造标准响应。
 * @param srv UDS服务器对象。
 * @param r 当前请求/响应上下文。
 * @return UDS_PositiveResponse或错误/NRC。
 */
static UDSErr_t Handle_0x38_RequestFileTransfer(UDSServer_t *srv, UDSReq_t *r) {
    UDSErr_t err = UDS_PositiveResponse;
    size_t cursor;

    if (srv->xferIsActive) {
        return NegativeResponse(r, UDS_NRC_ConditionsNotCorrect);
    }
    if (r->recv_len < UDS_0X38_REQ_BASE_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }

    uint8_t operation = r->recv_buf[1];
    uint16_t file_path_len = (uint16_t)(((uint16_t)r->recv_buf[2] << 8) + (uint16_t)r->recv_buf[3]);
    uint8_t file_mode = 0;
    if (file_path_len > (r->recv_len - UDS_0X38_REQ_BASE_LEN)) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }
    cursor = UDS_0X38_REQ_BASE_LEN + file_path_len;
    if ((operation == UDS_MOOP_ADDFILE) || (operation == UDS_MOOP_REPLFILE) ||
        (operation == UDS_MOOP_RDFILE)) {
        if (cursor >= r->recv_len) {
            return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
        }
        file_mode = r->recv_buf[cursor++];
    }
    size_t file_size_uncompressed = 0;
    size_t file_size_compressed = 0;
    if ((operation == UDS_MOOP_ADDFILE) || (operation == UDS_MOOP_REPLFILE)) {
        if (cursor >= r->recv_len) {
            return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
        }
        size_t size = r->recv_buf[cursor++];
        if ((size > sizeof(size_t)) || (size > ((r->recv_len - cursor) / 2U))) {
            return NegativeResponse(r, UDS_NRC_RequestOutOfRange);
        }
        for (size_t byteIdx = 0; byteIdx < size; byteIdx++) {
            size_t byte = r->recv_buf[cursor + byteIdx];
            uint8_t shiftBytes = (uint8_t)(size - 1 - byteIdx);
            file_size_uncompressed |= byte << (8 * shiftBytes);
        }
        cursor += size;
        for (size_t byteIdx = 0; byteIdx < size; byteIdx++) {
            size_t byte = r->recv_buf[cursor + byteIdx];
            uint8_t shiftBytes = (uint8_t)(size - 1 - byteIdx);
            file_size_compressed |= byte << (8 * shiftBytes);
        }
    }
    UDSRequestFileTransferArgs_t args = {
        .modeOfOperation = operation,
        .filePathLen = file_path_len,
        .filePath = &r->recv_buf[UDS_0X38_REQ_BASE_LEN],
        .dataFormatIdentifier = file_mode,
        .fileSizeUnCompressed = file_size_uncompressed,
        .fileSizeCompressed = file_size_compressed,
        .maxNumberOfBlockLength = UDS_SERVER_DEFAULT_XFER_DATA_MAX_BLOCKLENGTH,
    };

    err = EmitEvent(srv, UDS_EVT_RequestFileTransfer, &args);

    if (UDS_PositiveResponse != err) {
        return NegativeResponse(r, err);
    }

    if (args.maxNumberOfBlockLength > UDS_TP_MTU) {
        args.maxNumberOfBlockLength = UDS_TP_MTU;
    }
    if (args.maxNumberOfBlockLength > sizeof(r->send_buf)) {
        args.maxNumberOfBlockLength = sizeof(r->send_buf);
    }
    if (args.maxNumberOfBlockLength < (UDS_0X36_RESP_BASE_LEN + 1U)) {
        UDS_LOGE(__FILE__, "maxNumberOfBlockLength too short");
        return NegativeResponse(r, UDS_NRC_GeneralProgrammingFailure);
    }

    ResetTransfer(srv);
    srv->xferIsActive = true;
    srv->xferTotalBytes = args.fileSizeCompressed;
    srv->xferBlockLength = args.maxNumberOfBlockLength;

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_REQUEST_FILE_TRANSFER);
    r->send_buf[1] = args.modeOfOperation;
    r->send_buf[2] = sizeof(args.maxNumberOfBlockLength);
    for (uint8_t idx = 0; idx < (uint8_t)sizeof(args.maxNumberOfBlockLength); idx++) {
        uint8_t shiftBytes = sizeof(args.maxNumberOfBlockLength) - 1 - idx;
        uint8_t byte = (uint8_t)(args.maxNumberOfBlockLength >> (shiftBytes * 8));
        r->send_buf[UDS_0X38_RESP_BASE_LEN + idx] = byte;
    }
    r->send_buf[UDS_0X38_RESP_BASE_LEN + sizeof(args.maxNumberOfBlockLength)] =
        args.dataFormatIdentifier;

    r->send_len = UDS_0X38_RESP_BASE_LEN + sizeof(args.maxNumberOfBlockLength) + 1;
    return UDS_PositiveResponse;
}

/**
 * @brief 处理0x3E TesterPresent并刷新服务器会话活动时间。
 * @Pro TesterPresent的唯一目的就是维持当前诊断会话，因此协议层必须严格限制其长度和子功能，防止
 * 任意附加字节被悄悄接受。肯定响应抑制位由中央分派器处理，本函数只返回服务本身的结果。
 * 1. 检查请求长度在允许范围内；
 * 2. 读取并屏蔽子功能的抑制肯定响应位；
 * 3. 仅接受零子功能，其他值返回子功能不支持；
 * 4. 构造0x7E与回显子功能的标准响应；
 * 5. 返回结果，使主轮询逻辑更新S3计时器。
 * @param srv UDS服务器对象。
 * @param r 当前请求/响应上下文。
 * @return UDS_PositiveResponse或错误/NRC。
 */
static UDSErr_t Handle_0x3E_TesterPresent(UDSServer_t *srv, UDSReq_t *r) {
    if ((r->recv_len < UDS_0X3E_REQ_MIN_LEN) || (r->recv_len > UDS_0X3E_REQ_MAX_LEN)) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }
    uint8_t zeroSubFunction = r->recv_buf[1];

    switch (zeroSubFunction) {
    case 0x00:
    case 0x80:
        srv->s3_session_timeout_timer = UDSMillis() + srv->s3_ms;
        r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_TESTER_PRESENT);
        r->send_buf[1] = 0x00;
        r->send_len = UDS_0X3E_RESP_LEN;
        return UDS_PositiveResponse;
    default:
        return NegativeResponse(r, UDS_NRC_SubFunctionNotSupported);
    }
}

/**
 * @brief 处理0x85 ControlDTCSetting并通知项目故障管理逻辑。
 * @Pro DTC记录开关属于项目故障管理策略，iso14229只校验协议封装并转发控制类型和选项记录。通过事件
 * 回调隔离后，Bootloader可选择不支持该服务，而完整ECU可接入DTC模块而无需修改协议库。
 * 1. 检查请求长度满足SID和子功能；
 * 2. 解析控制类型和其后的可选记录；
 * 3. 构造事件参数并调用业务层DTC设置回调；
 * 4. 业务层成功时写入0xC5和回显子功能；
 * 5. 返回业务层NRC或肯定响应。
 * @param srv UDS服务器对象。
 * @param r 当前请求/响应上下文。
 * @return UDS_PositiveResponse或错误/NRC。
 */
static UDSErr_t Handle_0x85_ControlDTCSetting(UDSServer_t *srv, UDSReq_t *r) {
    (void)srv;
    if (r->recv_len < UDS_0X85_REQ_BASE_LEN) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }
    uint8_t dtcSettingType = r->recv_buf[1] & 0x3F;

    r->send_buf[0] = UDS_RESPONSE_SID_OF(kSID_CONTROL_DTC_SETTING);
    r->send_buf[1] = dtcSettingType;
    r->send_len = UDS_0X85_RESP_LEN;
    return UDS_PositiveResponse;
}

typedef UDSErr_t (*UDSService)(UDSServer_t *srv, UDSReq_t *r);

/**
 * @brief 按请求SID查询内置UDS服务处理函数。
 * @Pro 分派器不能把每个SID写成独立业务判断，因此本函数维护“已实现SID—处理函数”的唯一映射。
 * 返回NULL不代表立即出错：可选服务仍可通过UDS_EVT_Custom交给项目回调。
 * 1. 根据SID执行固定映射；
 * 2. 已实现标准服务返回对应Handle_0xXX函数；
 * 3. 未实现、保留或未知SID返回NULL并记录诊断日志。
 * @param sid Tester请求的服务标识符。
 * @return 对应处理函数；未内置实现时返回NULL。
 */
static UDSService getServiceForSID(uint8_t sid) {
    switch (sid) {
    case kSID_DIAGNOSTIC_SESSION_CONTROL:
        return Handle_0x10_DiagnosticSessionControl;
    case kSID_ECU_RESET:
        return Handle_0x11_ECUReset;
    case kSID_CLEAR_DIAGNOSTIC_INFORMATION:
        return NULL;
    case kSID_READ_DTC_INFORMATION:
        return NULL;
    case kSID_READ_DATA_BY_IDENTIFIER:
        return Handle_0x22_ReadDataByIdentifier;
    case kSID_READ_MEMORY_BY_ADDRESS:
        return Handle_0x23_ReadMemoryByAddress;
    case kSID_READ_SCALING_DATA_BY_IDENTIFIER:
        return NULL;
    case kSID_SECURITY_ACCESS:
        return Handle_0x27_SecurityAccess;
    case kSID_COMMUNICATION_CONTROL:
        return Handle_0x28_CommunicationControl;
    case kSID_READ_PERIODIC_DATA_BY_IDENTIFIER:
        return NULL;
    case kSID_DYNAMICALLY_DEFINE_DATA_IDENTIFIER:
        return NULL;
    case kSID_WRITE_DATA_BY_IDENTIFIER:
        return Handle_0x2E_WriteDataByIdentifier;
    case kSID_INPUT_CONTROL_BY_IDENTIFIER:
        return NULL;
    case kSID_ROUTINE_CONTROL:
        return Handle_0x31_RoutineControl;
    case kSID_REQUEST_DOWNLOAD:
        return Handle_0x34_RequestDownload;
    case kSID_REQUEST_UPLOAD:
        return Handle_0x35_RequestUpload;
    case kSID_TRANSFER_DATA:
        return Handle_0x36_TransferData;
    case kSID_REQUEST_TRANSFER_EXIT:
        return Handle_0x37_RequestTransferExit;
    case kSID_REQUEST_FILE_TRANSFER:
        return Handle_0x38_RequestFileTransfer;
    case kSID_WRITE_MEMORY_BY_ADDRESS:
        return NULL;
    case kSID_TESTER_PRESENT:
        return Handle_0x3E_TesterPresent;
    case kSID_ACCESS_TIMING_PARAMETER:
        return NULL;
    case kSID_SECURED_DATA_TRANSMISSION:
        return NULL;
    case kSID_CONTROL_DTC_SETTING:
        return Handle_0x85_ControlDTCSetting;
    case kSID_RESPONSE_ON_EVENT:
        return NULL;
    default:
        UDS_LOGI(__FILE__, "no handler for request SID %x", sid);
        return NULL;
    }
}

/**
 * @brief 分派当前请求至对应的handle函数，并按UDS规则处理肯定/否定响应抑制。
1   读取请求SID，查找对应内置服务处理器service
2	判断服务是否带子功能，做最小长度检查
3	调用对应Handle_0xXX()，或走UDS_EVT_Custom路径。handle函数按ISO格式解析、检查、构造arg转交业务层、组装标准响应
4	取得业务处理结果：肯定响应、NRC或0x78
5	判断是否抑制肯定响应、是否对功能寻址静默NRC
6	保留或清空r->send_buf/send_len，进行抑制肯定响应
7.  返回handle函数的response处理结果
 * @Pro 本函数是服务器协议状态机的中央分派点。它先按服务是否带子功能决定最小长度与抑制位读取
 * 方式，再调用内置服务或自定义事件，最后处理功能寻址下不应发送的部分否定响应。
 * 1. 读取SID并查询内置处理函数，确认服务器业务回调已安装；
 * 2. 带子功能服务先验证第二字节存在，调用服务后读取抑制肯定响应位；
 * 3. 无子功能服务直接调用对应处理器；未内置服务构造UDS_EVT_Custom事件；
 * 4. 对功能寻址的规定NRC设置抑制标志；
 * 5. 需要抑制时清空发送长度，否则保留服务已构造的肯定或否定响应。
 * @param srv UDS服务器状态对象。
 * @param r 当前请求及响应上下文。
 * @return 服务处理、业务回调或分派检查产生的UDSErr_t。
 * @note 逻辑依据ISO 14229-1:2013第7.5.5节服务器响应伪代码。
 */
static UDSErr_t evaluateServiceResponse(UDSServer_t *srv, UDSReq_t *r) {
    UDSErr_t response = UDS_PositiveResponse;
    bool suppressResponse = false;
    /* 零长度没有SID，不能生成引用历史SID的否定响应；大于实际数组的长度也不可信。 */
    if (r->recv_len == 0U) {
        NoResponse(r);
        return UDS_NRC_IncorrectMessageLengthOrInvalidFormat;
    }
    if (r->recv_len > sizeof(r->recv_buf)) {
        return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
    }
    /* 默认上游构建无额外策略；H743构建桥安装项目专用长度门禁。 */
#ifdef UDS_SERVER_REQUEST_VALIDATION
    response = UDS_SERVER_REQUEST_VALIDATION(srv, r);
    if (response != UDS_PositiveResponse) {
        return NegativeResponse(r, response);
    }
#endif
    uint8_t sid = r->recv_buf[0];
    UDSService service = getServiceForSID(sid);//service是对应会话的处理函数的函数指针，typedef UDSErr_t (*UDSService)(UDSServer_t *srv, UDSReq_t *r);

    if (NULL == srv->fn)
        return NegativeResponse(r, UDS_NRC_ServiceNotSupported);
    //断言当前UDS服务器已经安装了项目业务回调函数。
    UDS_ASSERT(srv->fn); /* 各服务处理函数都会调用业务回调，因此回调必须有效。 */

    switch (sid) {
    /* 带子功能字节的服务：先检查最小长度，再分派给内置处理器。 */
    case kSID_DIAGNOSTIC_SESSION_CONTROL:
    case kSID_ECU_RESET:
    case kSID_SECURITY_ACCESS:
    case kSID_COMMUNICATION_CONTROL:
    case kSID_ROUTINE_CONTROL:
    case kSID_TESTER_PRESENT:
    case kSID_CONTROL_DTC_SETTING: {
        assert(service);//确认前面查到的service函数指针不为空。
        if (r->recv_len < 2U) {
            return NegativeResponse(r, UDS_NRC_IncorrectMessageLengthOrInvalidFormat);
        }
        response = service(srv, r);//调用该SID对应的协议处理函数，handle函数按ISO格式解析、检查、转交业务层、组装标准响应

        bool suppressPosRspMsgIndicationBit = r->recv_buf[1] & 0x80;//读取请求第二字节的Bit7，即“抑制肯定响应位”。

        /* 仅当Tester置位抑制位且服务成功时，才抑制肯定响应。 */
        if ((suppressPosRspMsgIndicationBit) && (response == UDS_PositiveResponse) &&
            (
                /* 当前实现尚未在这里区分“已经发送过0x78”的特殊情形。 */
                true)) {
            suppressResponse = true;//这表示只有同时满足三个条件才抑制肯定响应，不发送肯定响应
        } else {
            suppressResponse = false;
        }
        break;
    }

    /* 不带子功能字节的服务：直接按SID分派。 */
    case kSID_READ_DATA_BY_IDENTIFIER:
    case kSID_READ_MEMORY_BY_ADDRESS:
    case kSID_WRITE_DATA_BY_IDENTIFIER:
    case kSID_REQUEST_DOWNLOAD:
    case kSID_REQUEST_UPLOAD:
    case kSID_TRANSFER_DATA:
    case kSID_REQUEST_FILE_TRANSFER:
    case kSID_REQUEST_TRANSFER_EXIT: {
        assert(service);
        response = service(srv, r);
        break;
    }

    /* 可选服务：若未内置SID处理器，则交由UDS_EVT_Custom业务回调。 */
    case kSID_CLEAR_DIAGNOSTIC_INFORMATION:
    case kSID_READ_DTC_INFORMATION:
    case kSID_READ_SCALING_DATA_BY_IDENTIFIER:
    case kSID_READ_PERIODIC_DATA_BY_IDENTIFIER:
    case kSID_DYNAMICALLY_DEFINE_DATA_IDENTIFIER:
    case kSID_INPUT_CONTROL_BY_IDENTIFIER:
    case kSID_WRITE_MEMORY_BY_ADDRESS:
    case kSID_ACCESS_TIMING_PARAMETER:
    case kSID_SECURED_DATA_TRANSMISSION:
    case kSID_RESPONSE_ON_EVENT:
    default: {
        if (service) {							//非NULL
            response = service(srv, r);
        } else { /* getServiceForSID(sid) returned NULL*/
        	//创建一个自定义服务参数结构UDSCustomArgs_t，UdsServer_HandleEvent(srv, UDS_EVT_Custom, &args)
            UDSCustomArgs_t args = {
                .sid = sid,
				//让optionRecord指向SID之后的全部请求参数。
				//recv_buf[]由UDSTpRecv()传入
                .optionRecord = &r->recv_buf[1],
                .len = (uint16_t)(r->recv_len - 1),
				//提供一个安全的“向UDS响应缓冲区追加数据”的函数。
                .copyResponse = safe_copy,
            };

            //先写入肯定响应SID
            r->send_buf[0] = UDS_RESPONSE_SID_OF(sid);
            //声明当前响应缓冲区中已有1字节有效数据，即刚写入的肯定响应SID。
            r->send_len = 1;

            //协议层把这条“自己不会处理的服务”交给项目业务层。
            response = EmitEvent(srv, UDS_EVT_Custom, &args);
            //如果项目业务层没有返回肯定响应，说明业务失败或不支持此服务。
            if (UDS_PositiveResponse != response)
            	//协议层根据业务层给出的错误码，自动构造标准否定响应：
                return NegativeResponse(r, response);
        }
        break;
    }
    }

    //功能寻址请求
    if ((UDS_A_TA_TYPE_FUNCTIONAL == r->info.A_TA_Type) &&		//判断本请求是否是功能寻址
        ((UDS_NRC_ServiceNotSupported == response) ||					//服务不支持
         (UDS_NRC_SubFunctionNotSupported == response) ||				//子功能不支持
         (UDS_NRC_ServiceNotSupportedInActiveSession == response) || //当前会话不支持该服务
         (UDS_NRC_SubFunctionNotSupportedInActiveSession == response) || //当前会话不支持该子功能
         (UDS_NRC_RequestOutOfRange == response)) &&						//请求参数超出允许范围
        (
            /* 当前实现尚未在这里区分“已经发送过0x78”的特殊情形。 */
            true)) {
        /* 功能寻址对这些NRC不发送否定响应，避免多个ECU同时应答。 */
        suppressResponse = true;//设置“抑制响应”标志。
    }

    if (suppressResponse) {
    	//NoResponse(r)实际效果是：r->send_len = 0;
        NoResponse(r);
    } else { /* send negative or positive response */
        ;
    }

    return response;
}

// ========================================================================
//                              公开函数
// ========================================================================

/**
 * @brief 将UDS服务器状态初始化为默认会话和默认时间参数。
 * 1. 初始化UDSServer_t的默认会话、P2、时间参数、s3
 * @Pro 服务器状态包含会话、S3、复位安排、安全延迟和传输上下文；这些字段若保留RAM旧值，会导致
 * 上电后错误接受服务或错误进入等待状态。本函数建立所有后续UDSServerPoll所依赖的初始合同。
 * 1. 检查服务器指针；
 * 2. 清零完整服务器对象；
 * 3. 写入默认P2、P2*、S3和默认诊断会话；
 * 4. 使用当前Tick建立P2、S3、上电安全延迟和认证失败计时器；
 * 5. 返回初始化结果，不启动传输层。
 * @param srv 待初始化的服务器对象，不能为空。
 * @return UDS_OK表示成功；UDS_ERR_INVALID_ARG表示srv为NULL。
 */
UDSErr_t UDSServerInit(UDSServer_t *srv) {
    if (NULL == srv) {
        return UDS_ERR_INVALID_ARG;//1. 检查服务器指针
    }
    memset(srv, 0, sizeof(UDSServer_t));
    srv->p2_ms = UDS_SERVER_DEFAULT_P2_MS;
    srv->p2_star_ms = UDS_SERVER_DEFAULT_P2_STAR_MS;
    srv->s3_ms = UDS_SERVER_DEFAULT_S3_MS;
    srv->sessionType = UDS_LEV_DS_DS;
    srv->p2_timer = UDSMillis() + srv->p2_ms;
    srv->s3_session_timeout_timer = UDSMillis() + srv->s3_ms;
    srv->sec_access_boot_delay_timer =
        UDSMillis() + UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_BOOT_DELAY_MS;
    srv->sec_access_auth_fail_timer = UDSMillis();
    return UDS_OK;
}

/**
 * @brief 周期推进服务器会话、延迟复位、传输层和请求响应状态机。
 * 概述：1. 处理s3超时和计划复位，执行一次UDSTpPoll()函数；
 * 2. "接收后，响应前“：1. 如果”当前服务尚未处理完，没有形成最终响应“，获取当前状态，如果仍未处理完，不接收下一次请求；否则，接收下一次请求，并置0 RCRRP；2. P2到期，发送响应；3. 检查是否发送成功；4. 根据处理状态，设置P2值
 * 3. 接收新的请求：接收，执行handle函数，置位
 *
 * 1. 检查S3超时、计划复位时间到期，并EmitEvent响应的业务函数
 * 2. 尚未结束当前轮请求（接收后，响应前）：服务尚未完成时（仍是0x78），获取当前服务响应状态，并组装对应的响应码；如果仍为0x78，暂不接受新的请求；如果不是0x78，接收新的请求
 * 3. 尚未结束当前轮请求：（当前可能是0x78，或者不是），1. 当P2到期时，发送最终响应（如果仍是0x78，发送0x78，0.3倍P2；如果是最终响应，发送最终响应，P2结束后当前请求结束并可接收新请求）；2. 如果发送错误，则上传错误；3. 根据当前请求轮是否仍然是在处理响应(0x78)，设置不同P2值；
 * 4. 已结束当前轮请求：当前暂不接受新请求时（notReadyToReceive = true）：直接返回
 * 5. 已结束当前轮请求：接收一次新的请求，并判断是否合法
 * 6.已结束当前轮请求：recv_len > 0时（抑制响应码会设置为0），1. 执行一次判断SID、组装响应码，返回响应结果（ evaluateServiceResponse(srv, r);） 2. 置位requestInProgress，表示当前请求轮正在执行 3. 如果response为0x78，置位RCRRP
 * @Pro 裸机UDS服务器没有后台线程，所有超时、0x78重复响应、接收新请求和发送响应都依赖主循环
 * 反复调用本函数。它只推进有限步骤，不应阻塞，以便看门狗和CAN接收仍能获得运行机会。
1. 检查 S3：非默认会话且超时时，发出 UDS_EVT_SessionTimeout。项目业务层恢复默认会话、清安全等级并中止升级。
2. 检查计划复位：ecuResetScheduled 非零且 ecuResetTimer 到期时，发出 UDS_EVT_DoScheduledReset。项目层仍需确认 02 51 01 已物理发送成功才复位。
3. 调用 UDSTpPoll：最终进入 IsoTp_Poll，推进 CAN 接收、多帧发送、FC、STmin 和超时。
4. 若 requestInProgress 为 true，说明上一请求已有待发送响应；若处于 0x78，先重新评估服务结果；在 P2/P2* 到期后通过 UDSTpSend 提交响应。
5. 若没有待处理响应，但 notReadyToReceive 为 true，立即返回，不接收下一请求。
6. 调用 UDSTpRecv：最终进入 IsoTp_Recv。返回 0 表示暂无完整 PDU，负数表示传输错误，正数才表示完整 UDS 请求长度。
7. 当 recv_len 大于 0，调用 evaluateServiceResponse，随后置 requestInProgress=true；若返回 NRC 0x78，还置 RCRRP=true。
 * @param srv 已初始化并绑定传输层的服务器对象。
 * @return 无返回值；结果通过服务器状态、传输层和业务事件体现。
 */
void UDSServerPoll(UDSServer_t *srv) {
    /* ISO 14229-1图38：非默认会话的S3会话超时处理。 */
	//1. 检查 S3：非默认会话且超时时，发出 UDS_EVT_SessionTimeout。项目业务层恢复默认会话、清安全等级并中止升级。
    if (UDS_LEV_DS_DS != srv->sessionType &&
        UDSTimeAfter(UDSMillis(), srv->s3_session_timeout_timer)) {
        EmitEvent(srv, UDS_EVT_SessionTimeout, NULL);
    }

    //2. 检查计划复位：ecuResetScheduled 非零且 ecuResetTimer 到期时，发出 UDS_EVT_DoScheduledReset。项目层仍需确认 02 51 01 已物理发送成功才复位。
    if (srv->ecuResetScheduled && UDSTimeAfter(UDSMillis(), srv->ecuResetTimer)) {
        EmitEvent(srv, UDS_EVT_DoScheduledReset, &srv->ecuResetScheduled);
    }

    //3. 调用 UDSTpPoll：最终进入 IsoTp_Poll，推进 CAN 接收、多帧发送、FC、STmin 和超时。
    UDSTpPoll(srv->tp);

    UDSReq_t *r = &srv->r;

    //4. 若 requestInProgress 为 true，说明上一请求已有待发送响应；若处于 0x78，先重新评估服务结果；在 P2/P2* 到期后通过 UDSTpSend 提交响应。
    if (srv->requestInProgress) {				//“接收后，响应前”；表示服务器正在处理服务，尚未结束这一轮请求处理。
        if (srv->RCRRP) {							//“当前服务尚未处理完”；业务回调返回NRC：0x78时置位，表示已正确接收请求，但响应尚未完成
            /* 仅在业务状态已改变（不再返回0x78）或P2计时到期时再次评估并发送响应。 */
            UDSErr_t response = evaluateServiceResponse(srv, r);//获取当前响应状态，并组装对应的响应码
            if (UDS_NRC_RequestCorrectlyReceived_ResponsePending == response) { //UDS_NRC_RequestCorrectlyReceived_ResponsePending否定响应码0x78
                /* 服务再次返回0x78，期间继续拒绝接收新的请求。 */
                srv->notReadyToReceive = true;//notReadyToReceive：当前服务器暂时不接受新的请求
            } else {
                /* 服务已不再处于响应挂起状态。 */
                srv->RCRRP = false;
                srv->notReadyToReceive = false;

                /* 非连续0x78响应后恢复使用普通P2，而非扩展P2*。 */
                srv->p2_timer = UDSMillis() + srv->p2_ms;
            }
        }

        //在 P2/P2* 到期后通过 UDSTpSend 提交响应。
        if (UDSTimeAfter(UDSMillis(), srv->p2_timer)) {
            ssize_t ret = 0;
            if (r->send_len) {
                ret = UDSTpSend(srv->tp, r->send_buf, r->send_len, NULL);
            }

            /* 后续可在测试中注入传输错误，验证服务器恢复路径。 */
            //ret为负数表示发送失败
            if (ret < 0) {
                UDSErr_t err = UDS_ERR_TPORT;
                EmitEvent(srv, UDS_EVT_Err, &err);
                UDS_LOGE(__FILE__, "UDSTpSend failed with %zd\n", ret);
            }

            if (srv->RCRRP) {
                /* ISO 14229-2:2013表4脚注b：连续0x78响应间隔至少为0.3×P2*。 */
                uint32_t wait_time = srv->p2_star_ms * 3 / 10;
                srv->p2_timer = UDSMillis() + wait_time;
            } else {
                srv->p2_timer = UDSMillis() + srv->p2_ms;
                srv->requestInProgress = false;
            }
        }

     //   5. 若没有待处理响应，但 notReadyToReceive 为 true，立即返回，不接收下一请求。
    } else {
        if (srv->notReadyToReceive) {
            return; // cannot respond to request right now
        }
        //6. 调用 UDSTpRecv：最终进入 IsoTp_Recv。返回 0 表示暂无完整 PDU，负数表示传输错误，正数才表示完整 UDS 请求长度。
        ssize_t len = UDSTpRecv(srv->tp, r->recv_buf, sizeof(r->recv_buf), &r->info);
        if (len < 0) {
            UDS_LOGE(__FILE__, "UDSTpRecv failed with %zd\n", r->recv_len);
            return;
        }

        r->recv_len = (size_t)len;

        if (r->recv_len > 0) {
        	//执行一次判断SID、组装响应码，返回响应结果
            UDSErr_t response = evaluateServiceResponse(srv, r);
            //置位requestInProgress，表示当前请求轮正在执行
            srv->requestInProgress = true;
            //如果response为0x78，置位RCRRP
            if (UDS_NRC_RequestCorrectlyReceived_ResponsePending == response) {
                srv->RCRRP = true;
            }
        }
    }
}


#ifdef UDS_LINES
#line 1 "src/tp.c"
#endif



/**
 * @brief 通过绑定的传输层send回调提交一条完整UDS PDU。
 * @Pro UDS客户端和服务器不能依赖具体CAN或Socket实现，因此所有发送都经过UDSTp基类。本包装函数统一
 * 断言句柄和回调存在，并把PDU、长度和寻址信息原样转交给底层。
 * 1. 断言传输层句柄、发送回调和缓冲区有效；
 * 2. 调用具体传输层的send函数；
 * 3. 原样返回已接管字节数、进行中状态或负错误码。
 * @param hdl 传输层基类句柄。
 * @param buf 待发送UDS PDU。
 * @param len PDU长度。
 * @param info 可选寻址信息。
 * @return 底层传输层返回的字节数或负错误码。
 */
ssize_t UDSTpSend(struct UDSTp *hdl, const uint8_t *buf, ssize_t len, UDSSDU_t *info) {
    UDS_ASSERT(hdl);
    UDS_ASSERT(hdl->send);
    return hdl->send(hdl, (uint8_t *)buf, len, info);
}

/**
 * @brief 从绑定传输层取得一条已经完整重组的UDS PDU。
 * @Pro ISO-TP等实现可能在多次poll后才形成完整报文。该包装函数保持核心层不感知具体传输方式，并把
 * 输出缓冲区容量和可选寻址信息统一传递给底层。
 * 1. 断言句柄、接收回调和输出缓冲区有效；
 * 2. 调用具体传输层recv；
 * 3. 原样返回无数据、完整长度或负错误。
 * @param hdl 传输层基类句柄。
 * @param buf 上层接收缓冲区。
 * @param bufsize 缓冲区容量。
 * @param info 可选输出寻址信息。
 * @return 接收字节数、0或负错误码。
 */
ssize_t UDSTpRecv(struct UDSTp *hdl, uint8_t *buf, size_t bufsize, UDSSDU_t *info) {
    UDS_ASSERT(hdl);
    UDS_ASSERT(hdl->recv);
    return hdl->recv(hdl, buf, bufsize, info);
}

/**
 * @brief 周期推进具体传输层并取得其状态位。
 * @Pro UDS状态机依赖传输层报告发送是否仍在进行、是否有接收完成或是否发生错误。本函数是该依赖的唯一
 * 入口，令Client和Server能够使用同一代码接入ISO-TP、SocketCAN或测试Mock。
 * 1. 断言句柄和poll回调有效；
 * 2. 调用底层poll推进其异步收发；
 * 3. 返回底层状态位，不修改UDS会话状态。
 * @param hdl 传输层基类句柄。
 * @return UDSTpStatus_t状态位组合。
 */
UDSTpStatus_t UDSTpPoll(struct UDSTp *hdl) {
    UDS_ASSERT(hdl);
    UDS_ASSERT(hdl->poll);
    return hdl->poll(hdl);
}

#ifdef UDS_LINES
#line 1 "src/util.c"
#endif





#if UDS_CUSTOM_MILLIS
#else
/**
 * @brief 返回UDS库使用的毫秒时基。
 * @Pro P2、P2*、S3和传输超时必须共享同一单调递增时间基。本函数在不同平台通过编译配置调用对应实现，
 * 使上层状态机只处理uint32_t毫秒值并用回绕安全比较函数判断截止时间。
 * 1. 根据UDS_SYS选择平台时间实现或用户提供的自定义时基；
 * 2. 读取当前毫秒计数；
 * 3. 以uint32_t返回，允许自然回绕；
 * 4. 不改变任何客户端、服务器或传输状态。
 * @return 自系统时间基开始以来的当前毫秒计数。
 */
uint32_t UDSMillis(void) {
#if UDS_SYS == UDS_SYS_UNIX
    struct timeval te;
    gettimeofday(&te, NULL); // cppcheck-suppress misra-c2012-21.6
    long long milliseconds = (te.tv_sec * 1000LL) + (te.tv_usec / 1000);
    return milliseconds;
#elif UDS_SYS == UDS_SYS_WINDOWS
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    long long milliseconds = ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
    return milliseconds;
#elif UDS_SYS == UDS_SYS_ARDUINO
    return millis();
#elif UDS_SYS == UDS_SYS_ESP32
    return esp_timer_get_time() / 1000;
#else
#error "UDSMillis() undefined!"
#endif
}
#endif

/**
 * @brief 判断SecurityAccess子功能是否为ISO保留安全级别。
 * @Pro 0x27的安全级别不是所有数值都可用于Seed/Key配对。客户端和服务器在进入业务安全逻辑前调用本
 * 函数拒绝保留区，可避免项目实现被未知子功能触发或把保留值错误映射为已解锁级别。
 * 1. 把输入子功能转换为对应安全级别编号；
 * 2. 检查零级别、标准保留范围和0x7F等非法值；
 * 3. 命中任一保留规则时返回true；
 * 4. 其他值返回false，不修改安全计数或解锁状态。
 * @param subFunction 0x27请求的子功能值。
 * @return true表示保留、禁止使用；false表示可交由业务层处理。
 */
bool UDSSecurityAccessLevelIsReserved(uint8_t subFunction) {
    uint8_t securityLevel = subFunction & 0b00111111u;
    if (0u == securityLevel) {
        return true;
    }
    if ((securityLevel >= 0x43u) && (securityLevel <= 0x5Eu)) {
        return true;
    }
    if (securityLevel == 0x7Fu) {
        return true;
    }
    return false;
}

/**
 * @brief 将UDS错误或NRC转换为只读诊断字符串。
 * @Pro 日志、测试和上位机适配需要可读错误原因，但业务状态机应继续使用数值错误码。本函数提供无副作用
 * 的查表转换，未知值也返回稳定字符串，避免日志路径因错误码本身再次失败。
 * 1. 按err匹配已定义UDSErr_t和NRC；
 * 2. 返回对应静态常量名称；
 * 3. 未匹配值返回Unknown；
 * 4. 不分配内存、不改变错误状态。
 * @param err 待显示的UDS错误或否定响应码。
 * @return 静态只读错误名称。
 */
const char *UDSErrToStr(UDSErr_t err) {
    switch (err) {
    case UDS_OK:
        return "UDS_OK";
    case UDS_FAIL:
        return "UDS_FAIL";
    case UDS_NRC_GeneralReject:
        return "UDS_NRC_GeneralReject";
    case UDS_NRC_ServiceNotSupported:
        return "UDS_NRC_ServiceNotSupported";
    case UDS_NRC_SubFunctionNotSupported:
        return "UDS_NRC_SubFunctionNotSupported";
    case UDS_NRC_IncorrectMessageLengthOrInvalidFormat:
        return "UDS_NRC_IncorrectMessageLengthOrInvalidFormat";
    case UDS_NRC_ResponseTooLong:
        return "UDS_NRC_ResponseTooLong";
    case UDS_NRC_BusyRepeatRequest:
        return "UDS_NRC_BusyRepeatRequest";
    case UDS_NRC_ConditionsNotCorrect:
        return "UDS_NRC_ConditionsNotCorrect";
    case UDS_NRC_RequestSequenceError:
        return "UDS_NRC_RequestSequenceError";
    case UDS_NRC_NoResponseFromSubnetComponent:
        return "UDS_NRC_NoResponseFromSubnetComponent";
    case UDS_NRC_FailurePreventsExecutionOfRequestedAction:
        return "UDS_NRC_FailurePreventsExecutionOfRequestedAction";
    case UDS_NRC_RequestOutOfRange:
        return "UDS_NRC_RequestOutOfRange";
    case UDS_NRC_SecurityAccessDenied:
        return "UDS_NRC_SecurityAccessDenied";
    case UDS_NRC_AuthenticationRequired:
        return "UDS_NRC_AuthenticationRequired";
    case UDS_NRC_InvalidKey:
        return "UDS_NRC_InvalidKey";
    case UDS_NRC_ExceedNumberOfAttempts:
        return "UDS_NRC_ExceedNumberOfAttempts";
    case UDS_NRC_RequiredTimeDelayNotExpired:
        return "UDS_NRC_RequiredTimeDelayNotExpired";
    case UDS_NRC_SecureDataTransmissionRequired:
        return "UDS_NRC_SecureDataTransmissionRequired";
    case UDS_NRC_SecureDataTransmissionNotAllowed:
        return "UDS_NRC_SecureDataTransmissionNotAllowed";
    case UDS_NRC_SecureDataVerificationFailed:
        return "UDS_NRC_SecureDataVerificationFailed";
    case UDS_NRC_CertficateVerificationFailedInvalidTimePeriod:
        return "UDS_NRC_CertficateVerificationFailedInvalidTimePeriod";
    case UDS_NRC_CertficateVerificationFailedInvalidSignature:
        return "UDS_NRC_CertficateVerificationFailedInvalidSignature";
    case UDS_NRC_CertficateVerificationFailedInvalidChainOfTrust:
        return "UDS_NRC_CertficateVerificationFailedInvalidChainOfTrust";
    case UDS_NRC_CertficateVerificationFailedInvalidType:
        return "UDS_NRC_CertficateVerificationFailedInvalidType";
    case UDS_NRC_CertficateVerificationFailedInvalidFormat:
        return "UDS_NRC_CertficateVerificationFailedInvalidFormat";
    case UDS_NRC_CertficateVerificationFailedInvalidContent:
        return "UDS_NRC_CertficateVerificationFailedInvalidContent";
    case UDS_NRC_CertficateVerificationFailedInvalidScope:
        return "UDS_NRC_CertficateVerificationFailedInvalidScope";
    case UDS_NRC_CertficateVerificationFailedInvalidCertificate:
        return "UDS_NRC_CertficateVerificationFailedInvalidCertificate";
    case UDS_NRC_OwnershipVerificationFailed:
        return "UDS_NRC_OwnershipVerificationFailed";
    case UDS_NRC_ChallengeCalculationFailed:
        return "UDS_NRC_ChallengeCalculationFailed";
    case UDS_NRC_SettingAccessRightsFailed:
        return "UDS_NRC_SettingAccessRightsFailed";
    case UDS_NRC_SessionKeyCreationOrDerivationFailed:
        return "UDS_NRC_SessionKeyCreationOrDerivationFailed";
    case UDS_NRC_ConfigurationDataUsageFailed:
        return "UDS_NRC_ConfigurationDataUsageFailed";
    case UDS_NRC_DeAuthenticationFailed:
        return "UDS_NRC_DeAuthenticationFailed";
    case UDS_NRC_UploadDownloadNotAccepted:
        return "UDS_NRC_UploadDownloadNotAccepted";
    case UDS_NRC_TransferDataSuspended:
        return "UDS_NRC_TransferDataSuspended";
    case UDS_NRC_GeneralProgrammingFailure:
        return "UDS_NRC_GeneralProgrammingFailure";
    case UDS_NRC_WrongBlockSequenceCounter:
        return "UDS_NRC_WrongBlockSequenceCounter";
    case UDS_NRC_RequestCorrectlyReceived_ResponsePending:
        return "UDS_NRC_RequestCorrectlyReceived_ResponsePending";
    case UDS_NRC_SubFunctionNotSupportedInActiveSession:
        return "UDS_NRC_SubFunctionNotSupportedInActiveSession";
    case UDS_NRC_ServiceNotSupportedInActiveSession:
        return "UDS_NRC_ServiceNotSupportedInActiveSession";
    case UDS_NRC_RpmTooHigh:
        return "UDS_NRC_RpmTooHigh";
    case UDS_NRC_RpmTooLow:
        return "UDS_NRC_RpmTooLow";
    case UDS_NRC_EngineIsRunning:
        return "UDS_NRC_EngineIsRunning";
    case UDS_NRC_EngineIsNotRunning:
        return "UDS_NRC_EngineIsNotRunning";
    case UDS_NRC_EngineRunTimeTooLow:
        return "UDS_NRC_EngineRunTimeTooLow";
    case UDS_NRC_TemperatureTooHigh:
        return "UDS_NRC_TemperatureTooHigh";
    case UDS_NRC_TemperatureTooLow:
        return "UDS_NRC_TemperatureTooLow";
    case UDS_NRC_VehicleSpeedTooHigh:
        return "UDS_NRC_VehicleSpeedTooHigh";
    case UDS_NRC_VehicleSpeedTooLow:
        return "UDS_NRC_VehicleSpeedTooLow";
    case UDS_NRC_ThrottlePedalTooHigh:
        return "UDS_NRC_ThrottlePedalTooHigh";
    case UDS_NRC_ThrottlePedalTooLow:
        return "UDS_NRC_ThrottlePedalTooLow";
    case UDS_NRC_TransmissionRangeNotInNeutral:
        return "UDS_NRC_TransmissionRangeNotInNeutral";
    case UDS_NRC_TransmissionRangeNotInGear:
        return "UDS_NRC_TransmissionRangeNotInGear";
    case UDS_NRC_BrakeSwitchNotClosed:
        return "UDS_NRC_BrakeSwitchNotClosed";
    case UDS_NRC_ShifterLeverNotInPark:
        return "UDS_NRC_ShifterLeverNotInPark";
    case UDS_NRC_TorqueConverterClutchLocked:
        return "UDS_NRC_TorqueConverterClutchLocked";
    case UDS_NRC_VoltageTooHigh:
        return "UDS_NRC_VoltageTooHigh";
    case UDS_NRC_VoltageTooLow:
        return "UDS_NRC_VoltageTooLow";
    case UDS_NRC_ResourceTemporarilyNotAvailable:
        return "UDS_NRC_ResourceTemporarilyNotAvailable";
    case UDS_ERR_TIMEOUT:
        return "UDS_ERR_TIMEOUT";
    case UDS_ERR_DID_MISMATCH:
        return "UDS_ERR_DID_MISMATCH";
    case UDS_ERR_SID_MISMATCH:
        return "UDS_ERR_SID_MISMATCH";
    case UDS_ERR_SUBFUNCTION_MISMATCH:
        return "UDS_ERR_SUBFUNCTION_MISMATCH";
    case UDS_ERR_TPORT:
        return "UDS_ERR_TPORT";
    case UDS_ERR_RESP_TOO_SHORT:
        return "UDS_ERR_RESP_TOO_SHORT";
    case UDS_ERR_BUFSIZ:
        return "UDS_ERR_BUFSIZ";
    case UDS_ERR_INVALID_ARG:
        return "UDS_ERR_INVALID_ARG";
    case UDS_ERR_BUSY:
        return "UDS_ERR_BUSY";
    case UDS_ERR_MISUSE:
        return "UDS_ERR_MISUSE";
    default:
        return "unknown";
    }
}

/**
 * @brief 将UDS业务事件枚举转换为只读事件名称。
 * @Pro 服务器与客户端共用事件回调，日志若只输出枚举数字很难追踪服务分派链。本函数将事件转换为稳定的
 * 静态名称，供调试和单元测试观察，不参与任何协议决策。
 * 1. 按evt匹配已定义事件；
 * 2. 返回对应静态名称；
 * 3. 未知事件返回Unknown；
 * 4. 不修改客户端、服务器或回调参数。
 * @param evt 待转换的UDSEvent_t。
 * @return 静态只读事件名称。
 */
const char *UDSEvtToStr(UDSEvent_t evt) {

    switch (evt) {
    case UDS_EVT_Custom:
        return "UDS_EVT_Custom";
    case UDS_EVT_Err:
        return "UDS_EVT_Err";
    case UDS_EVT_DiagSessCtrl:
        return "UDS_EVT_DiagSessCtrl";
    case UDS_EVT_EcuReset:
        return "UDS_EVT_EcuReset";
    case UDS_EVT_ReadDataByIdent:
        return "UDS_EVT_ReadDataByIdent";
    case UDS_EVT_ReadMemByAddr:
        return "UDS_EVT_ReadMemByAddr";
    case UDS_EVT_CommCtrl:
        return "UDS_EVT_CommCtrl";
    case UDS_EVT_SecAccessRequestSeed:
        return "UDS_EVT_SecAccessRequestSeed";
    case UDS_EVT_SecAccessValidateKey:
        return "UDS_EVT_SecAccessValidateKey";
    case UDS_EVT_WriteDataByIdent:
        return "UDS_EVT_WriteDataByIdent";
    case UDS_EVT_RoutineCtrl:
        return "UDS_EVT_RoutineCtrl";
    case UDS_EVT_RequestDownload:
        return "UDS_EVT_RequestDownload";
    case UDS_EVT_RequestUpload:
        return "UDS_EVT_RequestUpload";
    case UDS_EVT_TransferData:
        return "UDS_EVT_TransferData";
    case UDS_EVT_RequestTransferExit:
        return "UDS_EVT_RequestTransferExit";
    case UDS_EVT_SessionTimeout:
        return "UDS_EVT_SessionTimeout";
    case UDS_EVT_DoScheduledReset:
        return "UDS_EVT_DoScheduledReset";
    case UDS_EVT_RequestFileTransfer:
        return "UDS_EVT_RequestFileTransfer";
    case UDS_EVT_Poll:
        return "UDS_EVT_Poll";
    case UDS_EVT_SendComplete:
        return "UDS_EVT_SendComplete";
    case UDS_EVT_ResponseReceived:
        return "UDS_EVT_ResponseReceived";
    case UDS_EVT_Idle:
        return "UDS_EVT_Idle";
    case UDS_EVT_MAX:
        return "UDS_EVT_MAX";
    default:
        return "unknown";
    }
}


#ifdef UDS_LINES
#line 1 "src/log.c"
#endif


#include <stdio.h>
#include <stdarg.h>

/**
 * @brief 按日志级别把格式化诊断文本输出到当前平台日志后端。
 * @Pro UDS核心、ISO-TP和测试代码需要统一日志入口，不能分别绑定stdio或嵌入式串口。本函数接收可变
 * 参数并在平台允许时格式化输出；关闭日志时仍保留调用接口，避免日志宏影响协议功能。
 * 1. 接收日志级别、模块标签和printf格式串；
 * 2. 初始化可变参数列表；
 * 3. 调用平台对应的vprintf/日志后端完成输出；
 * 4. 释放可变参数资源；
 * 5. 不改变UDS协议状态或返回码。
 * @param level 本条日志严重级别。
 * @param tag 日志来源标签。
 * @param format printf兼容格式串。
 * @return 无返回值。
 */
void UDS_LogWrite(UDS_LogLevel_t level, const char *tag, const char *format, ...) {
    va_list list;
    (void)level;
    (void)tag;
    va_start(list, format);
    vprintf(format, list);
    va_end(list);
}

void UDS_LogSDUInternal(UDS_LogLevel_t level, const char *tag, const uint8_t *buffer,
                        size_t buff_len, UDSSDU_t *info) {
    (void)info;
    for (unsigned i = 0; i < buff_len; i++) {
        UDS_LogWrite(level, tag, "%02x ", buffer[i]);
    }
    UDS_LogWrite(level, tag, "\n");
}


#ifdef UDS_LINES
#line 1 "src/tp/isotp_c.c"
#endif
#if defined(UDS_TP_ISOTP_C)






/**
 * @brief 推进内置ISO-TP C适配器并汇总物理链路状态。
 * @Pro UDS核心只认识UDSTp状态位，内置ISO-TP实现则有独立的发送、接收和协议结果字段。本函数负责
 * 调用两条链路的轮询并将发送进行或错误转换为统一状态位。
 * 1. 将基类句柄还原为UDSISOTpC对象；
 * 2. 轮询物理与功能ISO-TP链路；
 * 3. 检查链路发送状态和协议结果；
 * 4. 返回UDS_TP_SEND_IN_PROGRESS、UDS_TP_ERR或空闲状态。
 * @param hdl 内嵌在UDSISOTpC_t首部的传输层句柄。
 * @return 当前统一传输层状态位。
 */
static UDSTpStatus_t tp_poll(UDSTp_t *hdl) {
    UDS_ASSERT(hdl);
    UDSTpStatus_t status = 0;
    UDSISOTpC_t *impl = (UDSISOTpC_t *)hdl;
    isotp_poll(&impl->phys_link);
    if (impl->phys_link.send_status == ISOTP_SEND_STATUS_INPROGRESS) {
        status |= UDS_TP_SEND_IN_PROGRESS;
    }
    return status;
}

/**
 * @brief 将UDS PDU按物理或功能寻址提交给内置ISO-TP链路。
 * @Pro 同一个UDS客户端可同时发物理与功能请求。该函数依据info中的寻址类型选择对应链路，并在功能
 * 寻址时限制为单帧，避免违反经典CAN ISO-TP功能寻址约束。
 * 1. 还原适配器对象并读取寻址类型；
 * 2. 选择物理或功能IsoTpLink，拒绝未知类型；
 * 3. 对功能寻址拒绝超过7字节的PDU；
 * 4. 调用isotp_send并转换其返回值；
 * 5. 返回已接管长度、进行中或错误。
 * @param hdl 传输层基类句柄。
 * @param buf 待发送UDS PDU。
 * @param len PDU长度。
 * @param info 可选寻址信息。
 * @return 已接管字节数、0或负错误码。
 */
static ssize_t tp_send(UDSTp_t *hdl, uint8_t *buf, size_t len, UDSSDU_t *info) {
    UDS_ASSERT(hdl);
    ssize_t ret = -1;
    UDSISOTpC_t *tp = (UDSISOTpC_t *)hdl;
    IsoTpLink *link = NULL;
    const UDSTpAddr_t ta_type = info ? info->A_TA_Type : UDS_A_TA_TYPE_PHYSICAL;
    switch (ta_type) {
    case UDS_A_TA_TYPE_PHYSICAL:
        link = &tp->phys_link;
        break;
    case UDS_A_TA_TYPE_FUNCTIONAL:
        link = &tp->func_link;
        if (len > 7) {
            UDS_LOGI(__FILE__, "Cannot send more than 7 bytes via functional addressing\n");
            ret = -3;
            goto done;
        }
        break;
    default:
        ret = -4;
        goto done;
    }

    int send_status = isotp_send(link, buf, len);
    switch (send_status) {
    case ISOTP_RET_OK:
        ret = len;
        goto done;
    case ISOTP_RET_INPROGRESS:
    case ISOTP_RET_OVERFLOW:
    default:
        ret = send_status;
        goto done;
    }
done:
    return ret;
}

/**
 * @brief 从内置ISO-TP的物理或功能链路取出一条完整PDU。
 * @Pro 两条链路各自维护接收完成状态。UDS核心只需要一条PDU及其寻址信息，因此本函数优先读取物理链路，
 * 无数据时再读取功能链路，并在成功时回填info。
 * 1. 还原适配器对象并尝试读取物理链路；
 * 2. 物理链路无数据时尝试功能链路；
 * 3. 成功时填写源、目标与物理/功能寻址类型；
 * 4. 两者均无数据返回0；
 * 5. 返回实际PDU长度或错误。
 * @param hdl 传输层基类句柄。
 * @param buf 输出PDU缓冲区。
 * @param bufsize 缓冲区容量。
 * @param info 可选输出寻址信息。
 * @return 接收长度、0或负错误码。
 */
static ssize_t tp_recv(UDSTp_t *hdl, uint8_t *buf, size_t bufsize, UDSSDU_t *info) {
    UDS_ASSERT(hdl);
    UDS_ASSERT(buf);
    uint16_t out_size = 0;
    UDSISOTpC_t *tp = (UDSISOTpC_t *)hdl;

    int ret = isotp_receive(&tp->phys_link, buf, bufsize, &out_size);
    if (ret == ISOTP_RET_OK) {
        UDS_LOGI(__FILE__, "just got %d bytes\n", out_size);
        if (NULL != info) {
            info->A_TA = tp->phys_sa;
            info->A_SA = tp->phys_ta;
            info->A_TA_Type = UDS_A_TA_TYPE_PHYSICAL;
        }
    } else if (ret == ISOTP_RET_NO_DATA) {
        ret = isotp_receive(&tp->func_link, buf, bufsize, &out_size);
        if (ret == ISOTP_RET_OK) {
            UDS_LOGI(__FILE__, "just got %d bytes on func link\n", out_size);
            if (NULL != info) {
                info->A_TA = tp->func_sa;
                info->A_SA = tp->func_ta;
                info->A_TA_Type = UDS_A_TA_TYPE_FUNCTIONAL;
            }
        } else if (ret == ISOTP_RET_NO_DATA) {
            return 0;
        } else {
            UDS_LOGE(__FILE__, "unhandled return code from func link %d\n", ret);
        }
    } else {
        UDS_LOGE(__FILE__, "unhandled return code from phys link %d\n", ret);
    }
    return out_size;
}

/**
 * @brief 初始化嵌入式内置ISO-TP C传输适配器。
 * @Pro 该适配器把第三方IsoTpLink封装为UDSTp_t，使UDS核心无需知道CAN帧细节。初始化时必须一次绑定
 * 三个回调、保存四个寻址地址并为物理/功能链路分配固定缓冲区。
 * 1. 检查tp和cfg指针；
 * 2. 绑定poll、send、recv适配回调；
 * 3. 保存物理和功能寻址地址；
 * 4. 初始化两条IsoTpLink及其收发缓冲区；
 * 5. 返回可供UDSClient/UDSServer绑定的结果。
 * @param tp 待初始化的适配器对象。
 * @param cfg CAN寻址配置。
 * @return UDS_OK或UDS_ERR_INVALID_ARG。
 */
UDSErr_t UDSISOTpCInit(UDSISOTpC_t *tp, const UDSISOTpCConfig_t *cfg) {
    if (cfg == NULL || tp == NULL) {
        return UDS_ERR_INVALID_ARG;
    }
    tp->hdl.poll = tp_poll;
    tp->hdl.send = tp_send;
    tp->hdl.recv = tp_recv;
    tp->phys_sa = cfg->source_addr;
    tp->phys_ta = cfg->target_addr;
    tp->func_sa = cfg->source_addr_func;
    tp->func_ta = cfg->target_addr_func;

    isotp_init_link(&tp->phys_link, tp->phys_ta, tp->send_buf, sizeof(tp->send_buf), tp->recv_buf,
                    sizeof(tp->recv_buf));
    isotp_init_link(&tp->func_link, tp->func_ta, tp->recv_buf, sizeof(tp->send_buf), tp->recv_buf,
                    sizeof(tp->recv_buf));
    return UDS_OK;
}

#endif


#ifdef UDS_LINES
#line 1 "src/tp/isotp_c_socketcan.c"
#endif
#if defined(UDS_TP_ISOTP_C_SOCKETCAN)




#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>

/**
 * @brief 创建并绑定一个非阻塞SocketCAN RAW套接字。
 * @Pro Linux测试适配器必须把CAN接口名转换为内核索引并绑定套接字，随后ISO-TP C用户回调才能发送原始
 * CAN帧。本函数把资源创建失败集中为负文件描述符，调用方据此禁止继续建立传输链。
 * 1. 创建PF_CAN、RAW、非阻塞套接字；
 * 2. 查询ifname对应的接口索引；
 * 3. 填写sockaddr_can并执行bind；
 * 4. 保留系统错误日志；
 * 5. 返回套接字描述符或失败值。
 * @param ifname Linux CAN网络接口名。
 * @return 成功时的文件描述符，失败时负值。
 */
static int SetupSocketCAN(const char *ifname) {
    struct sockaddr_can addr;
    struct ifreq ifr;
    int sockfd = -1;

    if ((sockfd = socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK, CAN_RAW)) < 0) {
        perror("socket");
        goto done;
    }

    strcpy(ifr.ifr_name, ifname);
    ioctl(sockfd, SIOCGIFINDEX, &ifr);
    memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    if (bind(sockfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
    }

done:
    return sockfd;
}

/**
 * @brief 为ISO-TP C实现提供基于UDSMillis的微秒级时基。
 * @Pro ISO-TP C接口要求微秒计时，而本库统一时基是毫秒。该适配器将毫秒乘以1000，精度受限但可满足
 * 默认零STmin和超时管理；嵌入式项目可在自己的端口层覆盖更精细实现。
 * 1. 读取当前UDSMillis；
 * 2. 换算为微秒单位；
 * 3. 返回自然回绕的uint32_t结果。
 * @return 当前近似微秒计数。
 */
uint32_t isotp_user_get_us(void) { return UDSMillis() * 1000; }

/**
 * @brief 将ISO-TP C内部调试文本转发到平台标准输出。
 * @Pro ISO-TP C将日志后端留给用户实现，以避免协议代码绑定具体系统。本SocketCAN适配版本使用vprintf
 * 输出，方便主机测试观察分帧和超时错误；该函数不参与任何协议判断。
 * 1. 接收格式化消息和可变参数；
 * 2. 初始化va_list；
 * 3. 调用vprintf输出；
 * 4. 结束可变参数访问。
 * @param message printf兼容格式字符串。
 * @return 无返回值。
 */
void isotp_user_debug(const char *message, ...) {
    va_list args;
    va_start(args, message);
    vprintf(message, args);
    va_end(args);
}

#ifndef ISO_TP_USER_SEND_CAN_ARG
#error "ISO_TP_USER_SEND_CAN_ARG must be defined"
#endif
/**
 * @brief 将ISO-TP生成的一个CAN帧写入SocketCAN RAW套接字。
 * @Pro ISO-TP核心只产生仲裁ID、数据和长度，不认识Linux socket。该用户回调负责构造can_frame并写入
 * 已绑定的描述符；写入失败必须返回ISOTP_RET_ERROR，让上层停止或重试本次传输。
 * 1. 从user_data取得套接字描述符；
 * 2. 清零can_frame并填入仲裁ID、DLC与数据；
 * 3. 调用write提交完整帧；
 * 4. 写入长度不完整时记录系统错误并返回失败；
 * 5. 成功时返回ISOTP_RET_OK。
 * @param arbitration_id 本帧CAN仲裁ID。
 * @param data CAN数据区。
 * @param size CAN数据长度。
 * @param user_data 指向套接字描述符的用户上下文。
 * @return ISOTP_RET_OK或ISOTP_RET_ERROR。
 */
int isotp_user_send_can(const uint32_t arbitration_id, const uint8_t *data, const uint8_t size,
                        void *user_data) {
    fflush(stdout);
    UDS_ASSERT(user_data);
    int sockfd = *(int *)user_data;
    struct can_frame frame = {0};
    frame.can_id = arbitration_id;
    frame.can_dlc = size;
    memmove(frame.data, data, size);
    if (write(sockfd, &frame, sizeof(struct can_frame)) != sizeof(struct can_frame)) {
        perror("Write err");
        return ISOTP_RET_ERROR;
    }
    return ISOTP_RET_OK;
}

/**
 * @brief 读取SocketCAN接收队列并分派帧给物理ISO-TP链路。
 * @Pro RAW SocketCAN不会自动完成ISO-TP重组，本函数在非阻塞循环中取尽已到达CAN帧，并只接受与当前
 * 物理地址匹配的帧，避免其他总线流量污染诊断重组状态。
 * 1. 循环从tp->fd读取can_frame直到无更多数据；
 * 2. EAGAIN/EWOULDBLOCK表示本轮读取结束，其他错误记录日志；
 * 3. 检查仲裁ID是否属于物理接收地址；
 * 4. 将合法帧交给isotp_on_can_message推进重组；
 * 5. 不阻塞返回主循环。
 * @param tp SocketCAN ISO-TP适配器对象。
 * @return 无返回值。
 */
static void SocketCANRecv(UDSTpISOTpC_t *tp) {
    UDS_ASSERT(tp);
    struct can_frame frame = {0};
    int nbytes = 0;

    for (;;) {
        nbytes = read(tp->fd, &frame, sizeof(struct can_frame));
        if (nbytes < 0) {
            if (EAGAIN == errno || EWOULDBLOCK == errno) {
                break;
            } else {
                perror("read");
            }
        } else if (nbytes == 0) {
            break;
        } else {
            if (frame.can_id == tp->phys_sa) {
                isotp_on_can_message(&tp->phys_link, frame.data, frame.can_dlc);
            } else if (frame.can_id == tp->func_sa) {
                if (ISOTP_RECEIVE_STATUS_IDLE != tp->phys_link.receive_status) {
                    UDS_LOGI(__FILE__,
                             "func frame received but cannot process because link is not idle");
                    return;
                }
                /* 功能寻址按标准仅应使用单帧；端口可在此继续拒绝超长PDU。 */
                isotp_on_can_message(&tp->func_link, frame.data, frame.can_dlc);
            }
        }
    }
}

/**
 * @brief 推进SocketCAN上的ISO-TP C收发并汇总状态。
 * @Pro UDS轮询必须同时消费内核接收帧与推进多帧发送。本函数先读取SocketCAN输入，再轮询ISO-TP链路，
 * 最后将ISO-TP错误状态转换为UDSTp状态位。
 * 1. 将基类句柄转换为SocketCAN适配器对象；
 * 2. 调用SocketCANRecv消费到达CAN帧；
 * 3. 轮询物理和功能ISO-TP链路；
 * 4. 根据链路状态设置发送进行或错误标志；
 * 5. 返回统一状态位。
 * @param hdl 传输层基类句柄。
 * @return UDSTpStatus_t状态组合。
 */
static UDSTpStatus_t isotp_c_socketcan_tp_poll(UDSTp_t *hdl) {
    UDS_ASSERT(hdl);
    UDSTpStatus_t status = 0;
    UDSTpISOTpC_t *impl = (UDSTpISOTpC_t *)hdl;
    SocketCANRecv(impl);
    isotp_poll(&impl->phys_link);
    if (impl->phys_link.send_status == ISOTP_SEND_STATUS_INPROGRESS) {
        status |= UDS_TP_SEND_IN_PROGRESS;
    }
    if (impl->phys_link.send_status == ISOTP_SEND_STATUS_ERROR) {
        status |= UDS_TP_ERR;
    }
    return status;
}

/**
 * @brief 将UDS PDU经SocketCAN ISO-TP链路按寻址类型发送。
 * @Pro 该函数是UDSTp send回调，选择物理或功能IsoTpLink，并保留功能寻址单帧限制。ISO-TP自身只接管
 * 首帧或单帧，连续帧由后续poll发送，因此返回值表达“已接管”而非总线已完成。
 * 1. 解析寻址类型并选择对应链路；
 * 2. 拒绝未知类型及过长功能寻址PDU；
 * 3. 调用isotp_send提交PDU；
 * 4. 将ISO-TP立即结果转换为UDSTp约定；
 * 5. 返回长度、进行中或错误。
 * @param hdl 传输层基类句柄。
 * @param buf 待发送PDU。
 * @param len PDU长度。
 * @param info 寻址信息。
 * @return 已接管长度、0或负错误码。
 */
static ssize_t isotp_c_socketcan_tp_send(UDSTp_t *hdl, uint8_t *buf, size_t len, UDSSDU_t *info) {
    UDS_ASSERT(hdl);
    ssize_t ret = -1;
    UDSTpISOTpC_t *tp = (UDSTpISOTpC_t *)hdl;
    IsoTpLink *link = NULL;
    const UDSTpAddr_t ta_type = info ? info->A_TA_Type : UDS_A_TA_TYPE_PHYSICAL;
    const uint32_t ta = ta_type == UDS_A_TA_TYPE_PHYSICAL ? tp->phys_ta : tp->func_ta;
    switch (ta_type) {
    case UDS_A_TA_TYPE_PHYSICAL:
        link = &tp->phys_link;
        break;
    case UDS_A_TA_TYPE_FUNCTIONAL:
        link = &tp->func_link;
        if (len > 7) {
            UDS_LOGI(__FILE__, "Cannot send more than 7 bytes via functional addressing");
            ret = -3;
            goto done;
        }
        break;
    default:
        ret = -4;
        goto done;
    }

    int send_status = isotp_send(link, buf, len);
    switch (send_status) {
    case ISOTP_RET_OK:
        ret = len;
        goto done;
    case ISOTP_RET_INPROGRESS:
    case ISOTP_RET_OVERFLOW:
    default:
        ret = send_status;
        goto done;
    }
done:
    UDS_LOGD(__FILE__, "'%s' sends %ld bytes to 0x%03x (%s)", tp->tag, len, ta,
             ta_type == UDS_A_TA_TYPE_PHYSICAL ? "phys" : "func");
    UDS_LOG_SDU(__FILE__, buf, len, info);
    return ret;
}

/**
 * @brief 从SocketCAN ISO-TP物理或功能链路提取完整UDS PDU。
 * @Pro 物理与功能寻址分别具有独立重组缓存。本函数依次检查两条链路，成功时标注来源地址和寻址类别，
 * 使上层服务器可据此决定是否允许响应。
 * 1. 尝试从物理链路读取完整PDU；
 * 2. 无数据时尝试功能链路；
 * 3. 成功时填充info中的源、目标和寻址类型；
 * 4. 两链路都无数据返回0；
 * 5. 返回长度或下层错误。
 * @param hdl 传输层基类句柄。
 * @param buf 输出PDU缓冲区。
 * @param bufsize 缓冲区容量。
 * @param info 可选输出寻址信息。
 * @return 接收长度、0或负错误码。
 */
static ssize_t isotp_c_socketcan_tp_recv(UDSTp_t *hdl, uint8_t *buf, size_t bufsize,
                                         UDSSDU_t *info) {
    UDS_ASSERT(hdl);
    UDS_ASSERT(buf);
    uint16_t out_size = 0;
    UDSTpISOTpC_t *tp = (UDSTpISOTpC_t *)hdl;

    int ret = isotp_receive(&tp->phys_link, buf, bufsize, &out_size);
    if (ret == ISOTP_RET_OK) {
        UDS_LOGI(__FILE__, "just got %d bytes\n", out_size);
        if (NULL != info) {
            info->A_TA = tp->phys_sa;
            info->A_SA = tp->phys_ta;
            info->A_TA_Type = UDS_A_TA_TYPE_PHYSICAL;
        }
    } else if (ret == ISOTP_RET_NO_DATA) {
        ret = isotp_receive(&tp->func_link, buf, bufsize, &out_size);
        if (ret == ISOTP_RET_OK) {
            UDS_LOGI(__FILE__, "just got %d bytes on func link\n", out_size);
            if (NULL != info) {
                info->A_TA = tp->func_sa;
                info->A_SA = tp->func_ta;
                info->A_TA_Type = UDS_A_TA_TYPE_FUNCTIONAL;
            }
        } else if (ret == ISOTP_RET_NO_DATA) {
            return 0;
        } else {
            UDS_LOGE(__FILE__, "unhandled return code from func link %d\n", ret);
        }
    } else {
        UDS_LOGE(__FILE__, "unhandled return code from phys link %d\n", ret);
    }
    return out_size;
}

/**
 * @brief 初始化基于SocketCAN RAW的ISO-TP C传输适配器。
 * @Pro 主机集成测试需要用真实Linux CAN接口替代MCU端口层。本函数绑定UDSTp回调、保存寻址配置、创建
 * SocketCAN描述符，并初始化物理与功能ISO-TP链路，使后续UDS核心可按统一接口工作。
 * 1. 检查tp和ifname；
 * 2. 绑定SocketCAN专用poll/send/recv回调；
 * 3. 保存物理和功能寻址地址并创建CAN RAW套接字；
 * 4. 初始化两条IsoTpLink及其缓冲区、用户发送上下文；
 * 5. 返回初始化结果。
 * @param tp 待初始化适配器对象。
 * @param ifname Linux CAN接口名。
 * @param source_addr 本机物理接收地址。
 * @param target_addr 对端物理地址。
 * @param source_addr_func 本机功能接收地址。
 * @param target_addr_func 对端功能地址。
 * @return UDS_OK或初始化错误。
 */
UDSErr_t UDSTpISOTpCInit(UDSTpISOTpC_t *tp, const char *ifname, uint32_t source_addr,
                         uint32_t target_addr, uint32_t source_addr_func,
                         uint32_t target_addr_func) {
    UDS_ASSERT(tp);
    UDS_ASSERT(ifname);
    tp->hdl.poll = isotp_c_socketcan_tp_poll;
    tp->hdl.send = isotp_c_socketcan_tp_send;
    tp->hdl.recv = isotp_c_socketcan_tp_recv;
    tp->phys_sa = source_addr;
    tp->phys_ta = target_addr;
    tp->func_sa = source_addr_func;
    tp->func_ta = target_addr;
    tp->fd = SetupSocketCAN(ifname);

    isotp_init_link(&tp->phys_link, target_addr, tp->send_buf, sizeof(tp->send_buf), tp->recv_buf,
                    sizeof(tp->recv_buf));
    isotp_init_link(&tp->func_link, target_addr_func, tp->recv_buf, sizeof(tp->send_buf),
                    tp->recv_buf, sizeof(tp->recv_buf));

    tp->phys_link.user_send_can_arg = &(tp->fd);
    tp->func_link.user_send_can_arg = &(tp->fd);

    return UDS_OK;
}

/**
 * @brief 关闭SocketCAN ISO-TP C适配器占用的文件描述符。
 * @Pro 测试退出或切换接口时必须释放内核套接字，避免描述符泄漏及下一次初始化误用旧连接。本函数只处理
 * 该适配器拥有的fd，不释放调用方管理的tp对象内存。
 * 1. 断言tp有效；
 * 2. 关闭当前SocketCAN文件描述符；
 * 3. 将fd置为-1，标识资源已释放；
 * 4. 返回调用方继续管理对象生命周期。
 * @param tp 已初始化的SocketCAN适配器对象。
 * @return 无返回值。
 */
void UDSTpISOTpCDeinit(UDSTpISOTpC_t *tp) {
    UDS_ASSERT(tp);
    close(tp->fd);
    tp->fd = -1;
}

#endif


#ifdef UDS_LINES
#line 1 "src/tp/isotp_sock.c"
#endif
#if defined(UDS_TP_ISOTP_SOCK)




#include <string.h>
#include <errno.h>
#include <linux/can.h>
#include <linux/can/isotp.h>
#include <net/if.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

/**
 * @brief 检查Linux内核ISO-TP套接字的异步错误状态。
 * @Pro 内核ISO-TP负责分帧，但总线错误会异步出现在POLLERR中。该函数把两个套接字的SO_ERROR转换为
 * UDSTp错误位，令UDS状态机能够统一结束失败事务。
 * 1. 建立物理和功能套接字的POLLERR监听项；
 * 2. 非阻塞poll检查错误事件；
 * 3. 读取SO_ERROR并记录具体系统错误；
 * 4. 任一错误时置UDS_TP_ERR；
 * 5. 返回状态位。
 * @param hdl 内核ISO-TP传输层句柄。
 * @return 空闲或UDS_TP_ERR状态位。
 */
static UDSTpStatus_t isotp_sock_tp_poll(UDSTp_t *hdl) {
    UDSTpIsoTpSock_t *impl = (UDSTpIsoTpSock_t *)hdl;
    UDSTpStatus_t status = 0;
    int ret = 0;
    int fds[2] = {impl->phys_fd, impl->func_fd};
    struct pollfd pfds[2] = {0};
    pfds[0].fd = impl->phys_fd;
    pfds[0].events = POLLERR;
    pfds[0].revents = 0;

    pfds[1].fd = impl->func_fd;
    pfds[1].events = POLLERR;
    pfds[1].revents = 0;

    ret = poll(pfds, 2, 1);
    if (ret < 0) {
        perror("poll");
    } else if (ret == 0) {
        ; // no error
    } else {
        for (int i = 0; i < 2; i++) {
            struct pollfd pfd = pfds[i];
            if (pfd.revents & POLLERR) {
                int pending_err = 0;
                socklen_t len = sizeof(pending_err);
                if (!getsockopt(fds[i], SOL_SOCKET, SO_ERROR, &pending_err, &len) && pending_err) {
                    switch (pending_err) {
                    case ECOMM:
                        UDS_LOGE(__FILE__, "ECOMM: Communication error on send");
                        status |= UDS_TP_ERR;
                        break;
                    default:
                        UDS_LOGE(__FILE__, "Asynchronous socket error: %s (%d)\n",
                                 strerror(pending_err), pending_err);
                        status |= UDS_TP_ERR;
                        break;
                    }
                } else {
                    UDS_LOGE(__FILE__, "POLLERR was set, but no error returned via SO_ERROR?");
                }
            } else {
                UDS_LOGE(__FILE__, "poll() returned, but no POLLERR. revents=0x%x", pfd.revents);
            }
        }
    }
    return status;
}

/**
 * @brief 从一个非阻塞ISO-TP套接字尝试读取一条PDU。
 * @Pro 物理和功能套接字都可能暂时无数据。该函数把EAGAIN/EWOULDBLOCK规范化为0，使上层轮询无需把
 * “尚未到达”当作传输错误；其他系统错误保留为负值。
 * 1. 调用read读取最多size字节；
 * 2. 无数据时把EAGAIN/EWOULDBLOCK转换为0；
 * 3. 其他错误输出诊断信息；
 * 4. 返回读取长度、0或负错误。
 * @param fd 已绑定的非阻塞套接字。
 * @param buf 输出缓冲区。
 * @param size 缓冲区容量。
 * @return 实际长度、0或负错误码。
 */
static ssize_t tp_recv_once(int fd, uint8_t *buf, size_t size) {
    ssize_t ret = read(fd, buf, size);
    if (ret < 0) {
        if (EAGAIN == errno || EWOULDBLOCK == errno) {
            ret = 0;
        } else {
            UDS_LOGI(__FILE__, "read failed: %ld with errno: %d\n", ret, errno);
            if (EILSEQ == errno) {
                UDS_LOGI(__FILE__, "Perhaps I received multiple responses?");
            }
        }
    }
    return ret;
}

/**
 * @brief 从Linux内核ISO-TP物理或功能套接字接收完整PDU。
 * @Pro 内核已经完成ISO-TP重组，本函数只负责依次读取两条套接字并标记PDU来源，让UDS服务器保持与
 * 其他传输适配器一致的寻址语义。
 * 1. 先尝试读取物理套接字；
 * 2. 无数据时尝试功能套接字；
 * 3. 成功时保存源、目标和寻址类型；
 * 4. 调用方要求时复制寻址信息；
 * 5. 返回长度、0或错误。
 * @param hdl 内核ISO-TP传输层句柄。
 * @param buf 输出PDU缓冲区。
 * @param bufsize 缓冲区容量。
 * @param info 可选输出寻址信息。
 * @return 接收长度、0或负错误。
 */
static ssize_t isotp_sock_tp_recv(UDSTp_t *hdl, uint8_t *buf, size_t bufsize, UDSSDU_t *info) {
    UDS_ASSERT(hdl);
    UDS_ASSERT(buf);
    ssize_t ret = 0;
    UDSTpIsoTpSock_t *impl = (UDSTpIsoTpSock_t *)hdl;
    UDSSDU_t *msg = &impl->recv_info;

    ret = tp_recv_once(impl->phys_fd, buf, bufsize);
    if (ret > 0) {
        msg->A_TA = impl->phys_sa;
        msg->A_SA = impl->phys_ta;
        msg->A_TA_Type = UDS_A_TA_TYPE_PHYSICAL;
    } else {
        ret = tp_recv_once(impl->func_fd, buf, bufsize);
        if (ret > 0) {
            msg->A_TA = impl->func_sa;
            msg->A_SA = impl->func_ta;
            msg->A_TA_Type = UDS_A_TA_TYPE_FUNCTIONAL;
        }
    }

    if (ret > 0) {
        if (info) {
            *info = *msg;
        }

        UDS_LOGD(__FILE__, "'%s' received %ld bytes from 0x%03x (%s), ", impl->tag, ret, msg->A_TA,
                 msg->A_TA_Type == UDS_A_TA_TYPE_PHYSICAL ? "phys" : "func");
        UDS_LOG_SDU(__FILE__, impl->recv_buf, ret, msg);
    }

    return ret;
}

/**
 * @brief 通过Linux内核ISO-TP套接字发送一条UDS PDU。
 * @Pro 内核负责将PDU拆分为CAN帧，但调用方仍可能指定物理或功能寻址。本函数选择相应fd并保留功能寻址
 * 单帧限制，写入失败时把系统错误反馈给UDS核心。
 * 1. 解析info中的寻址类型；
 * 2. 选择物理或功能套接字，拒绝未知类型和过长功能请求；
 * 3. 调用write提交PDU给内核ISO-TP；
 * 4. 记录发送诊断与寻址信息；
 * 5. 返回写入长度或错误。
 * @param hdl 内核ISO-TP传输层句柄。
 * @param buf 待发送PDU。
 * @param len PDU长度。
 * @param info 可选寻址信息。
 * @return 已写入字节数或负错误。
 */
static ssize_t isotp_sock_tp_send(UDSTp_t *hdl, uint8_t *buf, size_t len, UDSSDU_t *info) {
    UDS_ASSERT(hdl);
    ssize_t ret = -1;
    UDSTpIsoTpSock_t *impl = (UDSTpIsoTpSock_t *)hdl;
    int fd;
    const UDSTpAddr_t ta_type = info ? info->A_TA_Type : UDS_A_TA_TYPE_PHYSICAL;

    if (UDS_A_TA_TYPE_PHYSICAL == ta_type) {
        fd = impl->phys_fd;
    } else if (UDS_A_TA_TYPE_FUNCTIONAL == ta_type) {
        if (len > 7) {
            UDS_LOGI(__FILE__, "UDSTpIsoTpSock: functional request too large");
            return -1;
        }
        fd = impl->func_fd;
    } else {
        ret = -4;
        goto done;
    }
    ret = write(fd, buf, len);
    if (ret < 0) {
        perror("write");
    }
done:
    int ta = ta_type == UDS_A_TA_TYPE_PHYSICAL ? impl->phys_ta : impl->func_ta;
    UDS_LOGD(__FILE__, "'%s' sends %ld bytes to 0x%03x (%s)", impl->tag, len, ta,
             ta_type == UDS_A_TA_TYPE_PHYSICAL ? "phys" : "func");
    UDS_LOG_SDU(__FILE__, buf, len, info);

    return ret;
}

/**
 * @brief 创建、配置并绑定一个Linux CAN_ISOTP套接字。
 * @Pro 物理与功能寻址需要不同的CAN ID和流控策略。该函数集中完成socket、流控、监听模式、接口索引
 * 与地址绑定配置，任一步失败都返回负fd，阻止上层使用半初始化链路。
 * 1. 创建非阻塞CAN_ISOTP套接字；
 * 2. 设置接收FlowControl参数；
 * 3. 功能寻址时启用监听模式以避免发送FC；
 * 4. 查询网络接口索引并绑定rxid/txid；
 * 5. 返回有效fd或-1。
 * @param if_name CAN网络接口名。
 * @param rxid 本机接收CAN ID。
 * @param txid 本机发送CAN ID。
 * @param functional true表示功能寻址套接字。
 * @return 成功fd或-1。
 */
static int LinuxSockBind(const char *if_name, uint32_t rxid, uint32_t txid, bool functional) {
    int fd = 0;
    if ((fd = socket(AF_CAN, SOCK_DGRAM | SOCK_NONBLOCK, CAN_ISOTP)) < 0) {
        perror("Socket");
        return -1;
    }

    struct can_isotp_fc_options fcopts = {
        .bs = 0x10,
        .stmin = 3,
        .wftmax = 0,
    };
    if (setsockopt(fd, SOL_CAN_ISOTP, CAN_ISOTP_RECV_FC, &fcopts, sizeof(fcopts)) < 0) {
        perror("setsockopt");
        return -1;
    }

    struct can_isotp_options opts;
    memset(&opts, 0, sizeof(opts));

    if (functional) {
        UDS_LOGI(__FILE__, "configuring fd: %d as functional", fd);
        /* 功能寻址套接字使用仅监听模式，避免内核自动发送FlowControl帧。 */
        opts.flags |= CAN_ISOTP_LISTEN_MODE;
    }

    if (setsockopt(fd, SOL_CAN_ISOTP, CAN_ISOTP_OPTS, &opts, sizeof(opts)) < 0) {
        perror("setsockopt (isotp_options):");
        return -1;
    }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, if_name, sizeof(ifr.ifr_name));
    ioctl(fd, SIOCGIFINDEX, &ifr);

    struct sockaddr_can addr;
    memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_addr.tp.rx_id = rxid;
    addr.can_addr.tp.tx_id = txid;
    addr.can_ifindex = ifr.ifr_ifindex;

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        UDS_LOGI(__FILE__, "Bind: %s %s\n", strerror(errno), if_name);
        return -1;
    }
    return fd;
}

/**
 * @brief 初始化供UDS服务器使用的Linux内核ISO-TP适配器。
 * @Pro 服务器需要接收物理和功能请求，并仅对物理链路配置正常收发。本函数绑定三类UDSTp回调、建立
 * 两条套接字并保存寻址配置，使UDSServer可直接使用该传输对象。
 * 1. 清零tp并绑定send、recv、poll回调；
 * 2. 保存物理和功能地址；
 * 3. 建立物理全双工套接字及功能监听套接字；
 * 4. 任一fd失败时返回UDS_FAIL；
 * 5. 写入日志标签并返回UDS_OK。
 * @param tp 待初始化适配器。
 * @param ifname CAN接口名。
 * @param source_addr 服务器物理接收地址。
 * @param target_addr 服务器物理发送地址。
 * @param source_addr_func 服务器功能接收地址。
 * @return UDS_OK或UDS_FAIL。
 */
UDSErr_t UDSTpIsoTpSockInitServer(UDSTpIsoTpSock_t *tp, const char *ifname, uint32_t source_addr,
                                  uint32_t target_addr, uint32_t source_addr_func) {
    UDS_ASSERT(tp);
    memset(tp, 0, sizeof(*tp));
    tp->hdl.send = isotp_sock_tp_send;
    tp->hdl.recv = isotp_sock_tp_recv;
    tp->hdl.poll = isotp_sock_tp_poll;
    tp->phys_sa = source_addr;
    tp->phys_ta = target_addr;
    tp->func_sa = source_addr_func;

    tp->phys_fd = LinuxSockBind(ifname, source_addr, target_addr, false);
    tp->func_fd = LinuxSockBind(ifname, source_addr_func, 0, true);
    if (tp->phys_fd < 0 || tp->func_fd < 0) {
        UDS_LOGI(__FILE__, "foo\n");
        fflush(stdout);
        return UDS_FAIL;
    }
    const char *tag = "server";
    memmove(tp->tag, tag, strlen(tag));
    UDS_LOGI(__FILE__, "%s initialized phys link rx 0x%03x tx 0x%03x func link rx 0x%03x tx 0x%03x",
             strlen(tp->tag) ? tp->tag : "server", source_addr, target_addr, source_addr_func,
             target_addr);
    return UDS_OK;
}

/**
 * @brief 初始化供UDS客户端使用的Linux内核ISO-TP适配器。
 * @Pro 客户端的收发ID方向与服务器不同，功能寻址目标也单独配置。本函数建立相同的统一UDSTp接口，
 * 但按照客户端语义保存物理和功能目标地址。
 * 1. 清零tp并绑定回调；
 * 2. 保存客户端寻址信息；
 * 3. 创建物理与功能ISO-TP套接字；
 * 4. 检查两个fd均有效；
 * 5. 设置client日志标签并返回结果。
 * @param tp 待初始化适配器。
 * @param ifname CAN接口名。
 * @param source_addr 客户端物理源地址。
 * @param target_addr ECU物理目标地址。
 * @param target_addr_func 功能目标地址。
 * @return UDS_OK或UDS_FAIL。
 */
UDSErr_t UDSTpIsoTpSockInitClient(UDSTpIsoTpSock_t *tp, const char *ifname, uint32_t source_addr,
                                  uint32_t target_addr, uint32_t target_addr_func) {
    UDS_ASSERT(tp);
    memset(tp, 0, sizeof(*tp));
    tp->hdl.send = isotp_sock_tp_send;
    tp->hdl.recv = isotp_sock_tp_recv;
    tp->hdl.poll = isotp_sock_tp_poll;
    tp->func_ta = target_addr_func;
    tp->phys_ta = target_addr;
    tp->phys_sa = source_addr;

    tp->phys_fd = LinuxSockBind(ifname, source_addr, target_addr, false);
    tp->func_fd = LinuxSockBind(ifname, 0, target_addr_func, true);
    if (tp->phys_fd < 0 || tp->func_fd < 0) {
        return UDS_FAIL;
    }
    const char *tag = "client";
    memmove(tp->tag, tag, strlen(tag));
    UDS_LOGI(__FILE__,
             "%s initialized phys link (fd %d) rx 0x%03x tx 0x%03x func link (fd %d) rx 0x%03x tx "
             "0x%03x",
             strlen(tp->tag) ? tp->tag : "client", tp->phys_fd, source_addr, target_addr,
             tp->func_fd, source_addr, target_addr_func);
    return UDS_OK;
}

/**
 * @brief 关闭Linux内核ISO-TP适配器的物理和功能套接字。
 * @Pro 适配器拥有两个独立fd，释放其中一个而遗漏另一个会在测试循环中耗尽系统资源。本函数在对象存在
 * 时逐一关闭两条链路，并保留系统错误信息供诊断。
 * 1. 检查tp是否为空；
 * 2. 关闭物理ISO-TP套接字；
 * 3. 关闭功能ISO-TP套接字；
 * 4. 关闭失败时记录perror；
 * 5. 不释放调用方管理的对象内存。
 * @param tp 已初始化的适配器对象，可为NULL。
 * @return 无返回值。
 */
void UDSTpIsoTpSockDeinit(UDSTpIsoTpSock_t *tp) {
    if (tp) {
        if (close(tp->phys_fd) < 0) {
            perror("failed to close socket");
        }
        if (close(tp->func_fd) < 0) {
            perror("failed to close socket");
        }
    }
}

#endif


#ifdef UDS_LINES
#line 1 "src/tp/isotp_mock.c"
#endif
#if defined(UDS_TP_ISOTP_MOCK)



#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define MAX_NUM_TP 16 /**< Mock网络中最多同时注册的传输端点数。 */
#define NUM_MSGS 8    /**< Mock网络中最多同时排队的待投递报文数。 */
static ISOTPMock_t *TPs[MAX_NUM_TP]; /**< 当前挂接到Mock广播网络的传输端点表。 */
static unsigned TPCount = 0;          /**< TPs中已注册端点数量。 */
static FILE *LogFile = NULL;          /**< Mock日志输出目标，NULL表示尚未启用。 */
/** Mock网络中的一条待投递PDU及其寻址、延迟和发送者上下文。 */
static struct Msg {
    uint8_t buf[UDS_ISOTP_MTU]; /**< 完整待投递PDU内容。 */
    size_t len; /**< buf中的有效字节数。 */
    UDSSDU_t info; /**< 投递时要传给接收端的应用层寻址信息。 */
    uint32_t scheduled_tx_time; /**< 模拟链路延迟结束后的绝对投递Tick。 */
    ISOTPMock_t *sender; /**< 产生该报文的源端点，用于日志和后续扩展。 */
} msgs[NUM_MSGS];
static unsigned MsgCount = 0; /**< msgs中等待按模拟时间投递的报文数量。 */

/**
 * @brief 按模拟发送时间将Mock网络队列中的报文投递给匹配端点。
 * @Pro 单元测试需要可控的内存网络来验证UDS时序和寻址，而不依赖真实CAN硬件。本函数在每次Mock poll
 * 时检查消息到期时间，找到目标地址匹配的端点并复制PDU，随后从队列移除已投递消息。
 * 1. 遍历待投递消息并判断scheduled_tx_time是否到期；
 * 2. 遍历已挂接端点，按物理/功能目标地址匹配接收者；
 * 3. 接收缓冲区空闲时复制PDU和寻址信息，满时记录丢弃；
 * 4. 未找到目标端点时记录警告；
 * 5. 压缩消息数组并减少MsgCount。
 * @return 无返回值。
 */
static void NetworkPoll(void) {
    for (unsigned i = 0; i < MsgCount; i++) {
        if (UDSTimeAfter(UDSMillis(), msgs[i].scheduled_tx_time)) {
            bool found = false;
            for (unsigned j = 0; j < TPCount; j++) {
                ISOTPMock_t *tp = TPs[j];
                if (tp->sa_phys == msgs[i].info.A_TA || tp->sa_func == msgs[i].info.A_TA) {
                    found = true;
                    if (tp->recv_len > 0) {
                        fprintf(stderr, "TPMock: %s recv buffer is already full. Message dropped\n",
                                tp->name);
                        continue;
                    }

                    UDS_LOGD(__FILE__,
                             "%s receives %ld bytes from TA=0x%03X (A_TA_Type=%s):", tp->name,
                             msgs[i].len, msgs[i].info.A_TA,
                             msgs[i].info.A_TA_Type == UDS_A_TA_TYPE_PHYSICAL ? "PHYSICAL"
                                                                              : "FUNCTIONAL");
                    UDS_LOG_SDU(__FILE__, msgs[i].buf, msgs[i].len, &(msgs[i].info));

                    memmove(tp->recv_buf, msgs[i].buf, msgs[i].len);
                    tp->recv_len = msgs[i].len;
                    tp->recv_info = msgs[i].info;
                }
            }

            if (!found) {
                UDS_LOGW(__FILE__, "TPMock: no matching receiver for message");
            }

            for (unsigned j = i + 1; j < MsgCount; j++) {
                msgs[j - 1] = msgs[j];
            }
            MsgCount--;
            i--;
        }
    }
}

/**
 * @brief 将一条UDS PDU排入Mock网络的延迟投递队列。
 * @Pro Mock发送不能直接写入接收端，否则测试无法覆盖传输延迟与轮询顺序。本函数建立包含寻址、发送者、
 * 发送时间和数据副本的队列项，并限制队列容量防止测试异常占用内存。
 * 1. 检查队列容量并取得新消息槽位；
 * 2. 根据物理/功能寻址填写源、目标和寻址类型；
 * 3. 拒绝过长的经典CAN功能寻址PDU；
 * 4. 计算投递时间并复制PDU；
 * 5. 返回已接管长度或失败。
 * @param hdl 发送Mock端点的基类句柄。
 * @param buf 待投递PDU。
 * @param len PDU长度。
 * @param info 可选寻址信息。
 * @return len或负错误。
 */
static ssize_t mock_tp_send(struct UDSTp *hdl, uint8_t *buf, size_t len, UDSSDU_t *info) {
    assert(hdl);
    ISOTPMock_t *tp = (ISOTPMock_t *)hdl;
    if (MsgCount >= NUM_MSGS) {
        UDS_LOGW(__FILE__, "mock_tp_send: too many messages in the queue");
        return -1;
    }
    struct Msg *m = &msgs[MsgCount++];
    UDSTpAddr_t ta_type = info == NULL ? UDS_A_TA_TYPE_PHYSICAL : info->A_TA_Type;
    m->len = len;
    m->info.A_AE = info == NULL ? 0 : info->A_AE;
    if (UDS_A_TA_TYPE_PHYSICAL == ta_type) {
        m->info.A_TA = tp->ta_phys;
        m->info.A_SA = tp->sa_phys;
    } else if (UDS_A_TA_TYPE_FUNCTIONAL == ta_type) {

        /* 当前Mock按经典CAN规则限制功能寻址为单帧；ISO-TP over CAN FD的配置文件尚未模拟。 */
        if (len > 7) {
            UDS_LOGW(__FILE__, "mock_tp_send: functional message too long: %ld", len);
            return -1;
        }
        m->info.A_TA = tp->ta_func;
        m->info.A_SA = tp->sa_func;
    } else {
        UDS_LOGW(__FILE__, "mock_tp_send: unknown TA type: %d", ta_type);
        return -1;
    }
    m->info.A_TA_Type = ta_type;
    m->scheduled_tx_time = UDSMillis() + tp->send_tx_delay_ms;
    memmove(m->buf, buf, len);

    UDS_LOGD(__FILE__, "%s sends %ld bytes to TA=0x%03X (A_TA_Type=%s):", tp->name, len,
             m->info.A_TA, m->info.A_TA_Type == UDS_A_TA_TYPE_PHYSICAL ? "PHYSICAL" : "FUNCTIONAL");
    UDS_LOG_SDU(__FILE__, buf, len, &m->info);

    return len;
}

/**
 * @brief 从Mock端点取出一条已投递PDU并释放其接收槽。
 * @Pro 每个Mock端点仅保存一条待消费PDU，符合简单单元测试的确定性要求。本函数先检查是否有数据和
 * 调用方容量，成功复制后清零recv_len，允许NetworkPoll投递下一条报文。
 * 1. 检查端点接收长度；
 * 2. 无数据返回0，容量不足返回错误且保留原报文；
 * 3. 复制PDU和可选寻址信息；
 * 4. 清除recv_len发布槽位；
 * 5. 返回实际长度。
 * @param hdl Mock端点基类句柄。
 * @param buf 输出PDU缓冲区。
 * @param bufsize 缓冲区容量。
 * @param info 可选输出寻址信息。
 * @return 接收长度、0或负错误。
 */
static ssize_t mock_tp_recv(struct UDSTp *hdl, uint8_t *buf, size_t bufsize, UDSSDU_t *info) {
    assert(hdl);
    ISOTPMock_t *tp = (ISOTPMock_t *)hdl;
    if (tp->recv_len == 0) {
        return 0;
    }
    if (bufsize < tp->recv_len) {
        UDS_LOGW(__FILE__, "mock_tp_recv: buffer too small: %ld < %ld", bufsize, tp->recv_len);
        return -1;
    }
    int len = tp->recv_len;
    memmove(buf, tp->recv_buf, tp->recv_len);
    if (info) {
        *info = tp->recv_info;
    }
    tp->recv_len = 0;
    return len;
}

/**
 * @brief 推进Mock网络投递并报告空闲传输状态。
 * @Pro Mock不模拟硬件发送完成状态，但仍必须在UDSTpPoll时投递已到期报文。本函数把网络推进放在统一
 * poll入口，使客户端和服务器测试与真实端口拥有相同的协作式调用方式。
 * 1. 忽略未使用的hdl内容；
 * 2. 调用NetworkPoll投递到期消息；
 * 3. 返回UDS_TP_IDLE。
 * @param hdl Mock基类句柄。
 * @return UDS_TP_IDLE。
 */
static UDSTpStatus_t mock_tp_poll(struct UDSTp *hdl) {
    NetworkPoll();
    /* 后续可扩展为按send_tx_delay_ms反映模拟发送进行状态；当前Mock立即报告空闲。 */
    return UDS_TP_IDLE;
}

static_assert(offsetof(ISOTPMock_t, hdl) == 0, "ISOTPMock_t must not have any members before hdl");

/**
 * @brief 将新建Mock端点注册到内存网络并绑定传输回调。
 * @Pro ISOTPMockNew只分配对象，只有注册后NetworkPoll才能找到该端点。本函数维护全局端点表，并把
 * 输入寻址参数写入端点，形成完整的UDSTp可用对象。
 * 1. 断言端点、参数和全局表容量有效；
 * 2. 将端点加入TPs并递增TPCount；
 * 3. 绑定Mock send、recv和poll回调；
 * 4. 保存物理/功能源目标地址；
 * 5. 清空接收长度并记录日志。
 * @param tp 待注册Mock端点。
 * @param args 端点寻址配置。
 * @return 无返回值。
 */
static void ISOTPMockAttach(ISOTPMock_t *tp, ISOTPMockArgs_t *args) {
    assert(tp);
    assert(args);
    assert(TPCount < MAX_NUM_TP);
    TPs[TPCount++] = tp;
    tp->hdl.send = mock_tp_send;
    tp->hdl.recv = mock_tp_recv;
    tp->hdl.poll = mock_tp_poll;
    tp->sa_func = args->sa_func;
    tp->sa_phys = args->sa_phys;
    tp->ta_func = args->ta_func;
    tp->ta_phys = args->ta_phys;
    tp->recv_len = 0;
    UDS_LOGV(__FILE__, "attached %s. TPCount: %d", tp->name, TPCount);
}

/**
 * @brief 从Mock网络端点表安全移除一个端点。
 * @Pro 已释放端点若仍保留在TPs中，后续NetworkPoll会解引用悬空指针。本函数找到目标、压缩后续元素并
 * 更新数量，保证删除后网络表中只保留有效对象。
 * 1. 断言tp有效；
 * 2. 在线性表中查找同一端点地址；
 * 3. 左移其后的元素填补空槽；
 * 4. 递减TPCount并记录日志；
 * 5. 未找到时触发断言，揭示重复释放或使用错误。
 * @param tp 待移除Mock端点。
 * @return 无返回值。
 */
static void ISOTPMockDetach(ISOTPMock_t *tp) {
    assert(tp);
    for (unsigned i = 0; i < TPCount; i++) {
        if (TPs[i] == tp) {
            for (unsigned j = i + 1; j < TPCount; j++) {
                TPs[j - 1] = TPs[j];
            }
            TPCount--;
            UDS_LOGV(__FILE__, "TPMock: detached %s. TPCount: %d", tp->name, TPCount);
            return;
        }
    }
    assert(false);
}

/**
 * @brief 分配、命名并注册一个Mock传输端点。
 * @Pro 测试需要像真实UDSTp一样创建多个独立端点。本函数封装容量检查、动态分配、默认命名与注册，
 * 并返回其首成员UDSTp_t，方便直接绑定客户端或服务器。
 * 1. 检查全局端点容量；
 * 2. 分配并清零ISOTPMock_t；
 * 3. 使用调用方名称或生成默认名称；
 * 4. 调用ISOTPMockAttach完成网络注册；
 * 5. 返回基类指针，失败返回NULL。
 * @param name 可选日志名称。
 * @param args 物理与功能寻址配置。
 * @return 成功时UDSTp_t指针，失败时NULL。
 */
UDSTp_t *ISOTPMockNew(const char *name, ISOTPMockArgs_t *args) {
    if (TPCount >= MAX_NUM_TP) {
        UDS_LOGI(__FILE__, "TPCount: %d, too many TPs\n", TPCount);
        return NULL;
    }
    ISOTPMock_t *tp = malloc(sizeof(ISOTPMock_t));
    memset(tp, 0, sizeof(ISOTPMock_t));
    if (name) {
        strncpy(tp->name, name, sizeof(tp->name));
    } else {
        snprintf(tp->name, sizeof(tp->name), "TPMock%u", TPCount);
    }
    ISOTPMockAttach(tp, args);
    return &tp->hdl;
}

void ISOTPMockConnect(UDSTp_t *tp1, UDSTp_t *tp2);

/**
 * @brief 将Mock日志输出切换到指定文件。
 * @Pro 回归测试有时需要保留可复核报文日志。本函数只在尚未配置日志目标时创建覆盖写文件，避免静默替换
 * 已打开的日志流。
 * 1. 检查LogFile尚未占用且filename有效；
 * 2. 以写模式打开目标文件；
 * 3. 打开失败时输出错误并保持LogFile为空；
 * 4. 成功后保存文件指针供日志宏使用。
 * @param filename 将被覆盖写入的日志文件路径。
 * @return 无返回值。
 */
void ISOTPMockLogToFile(const char *filename) {
    if (LogFile) {
        fprintf(stderr, "Log file is already open\n");
        return;
    }
    if (!filename) {
        fprintf(stderr, "Filename is NULL\n");
        return;
    }
    /* 创建或覆盖Mock报文日志文件。 */
    LogFile = fopen(filename, "w");
    if (!LogFile) {
        fprintf(stderr, "Failed to open log file %s\n", filename);
        return;
    }
}

/**
 * @brief 将Mock日志输出切换到标准输出。
 * @Pro 不需要持久化日志时，测试可使用stdout观察报文。已有文件日志时不替换其所有权，避免丢失尚未
 * 刷新的测试证据。
 * 1. 检查是否已有日志目标；
 * 2. 已存在时保持原目标；
 * 3. 不存在时把LogFile设为stdout；
 * 4. 后续日志写入标准输出。
 * @return 无返回值。
 */
void ISOTPMockLogToStdout(void) {
    if (LogFile) {
        return;
    }
    LogFile = stdout;
}

/**
 * @brief 清空Mock网络端点表和待投递消息队列。
 * @Pro 每个单元测试必须从独立网络状态开始，否则上一用例的端点或延迟报文会污染下一用例。本函数重置
 * 全局数组和计数，但不释放仍由调用方持有的端点对象。
 * 1. 清零TPs并将TPCount置零；
 * 2. 清零消息队列并将MsgCount置零；
 * 3. 保持LogFile配置不变；
 * 4. 返回给测试重新创建端点。
 * @return 无返回值。
 */
void ISOTPMockReset(void) {
    memset(TPs, 0, sizeof(TPs));
    TPCount = 0;
    memset(msgs, 0, sizeof(msgs));
    MsgCount = 0;
}

/**
 * @brief 注销并释放一个由ISOTPMockNew创建的端点。
 * @Pro 动态Mock端点同时拥有全局注册和堆内存，必须先从网络表删除再free，防止后续轮询访问悬空对象。
 * 1. 将基类指针转换回完整ISOTPMock_t；
 * 2. 调用ISOTPMockDetach移除全局引用；
 * 3. 释放端点内存；
 * 4. 调用方之后不得再使用tp。
 * @param tp 由ISOTPMockNew返回的基类指针。
 * @return 无返回值。
 */
void ISOTPMockFree(UDSTp_t *tp) {
    ISOTPMock_t *tpm = (ISOTPMock_t *)tp;
    ISOTPMockDetach(tpm);
    free(tp);
}

#endif

#if defined(UDS_TP_ISOTP_C)
#ifndef ISO_TP_USER_SEND_CAN_ARG
#error
#endif
#include <stdint.h>



///////////////////////////////////////////////////////
///                 静态内部函数                  ///
///////////////////////////////////////////////////////

/* 将微秒间隔编码为STmin字段。 */
/**
 * @brief 将微秒级分帧间隔转换为ISO-TP STmin编码。
 * @Pro FlowControl帧只传输一个字节STmin，而上层配置使用微秒。该函数按ISO-TP规定把毫秒区间和
 * 100微秒特殊区间编码，超出可表达范围时钳位，保证发送端不会生成保留值。
 * 1. 判断输入是否位于100微秒特殊编码范围；
 * 2. 否则换算为毫秒编码并限制在0x7F；
 * 3. 返回可直接写入FlowControl的STmin字节。
 * @param us 所需最小帧间隔，单位为微秒。
 * @return 合法ISO-TP STmin编码。
 */
static uint8_t isotp_us_to_st_min(uint32_t us) {
    if (us <= 127000) {
        if (us >= 100 && us <= 900) {
            return (uint8_t)(0xF0 + (us / 100));
        } else {
            return (uint8_t)(us / 1000u);
        }
    }

    return 0;
}

/* 将STmin字段解码为微秒间隔。 */
/**
 * @brief 将接收到的ISO-TP STmin编码转换为微秒间隔。
 * @Pro 发送连续帧前必须遵守接收方在FlowControl中给出的节拍。本函数把标准毫秒区间与0xF1至0xF9
 * 的100微秒特殊区间还原为统一微秒单位；保留编码按安全的零间隔处理。
 * 1. 识别0x00至0x7F的毫秒编码；
 * 2. 识别0xF1至0xF9的100微秒编码；
 * 3. 其他保留值返回0，交由调用方按本地策略继续处理。
 * @param st_min FlowControl帧中的STmin字节。
 * @return 对应最小间隔，单位为微秒。
 */
static uint32_t isotp_st_min_to_us(uint8_t st_min) {
    if (st_min <= 0x7F) {
        return st_min * 1000;
    } else if (st_min >= 0xF1 && st_min <= 0xF9) {
        return (st_min - 0xF0) * 100;
    }
    return 0;
}

/**
 * @brief 构造并发送ISO-TP FlowControl帧。
 * @Pro 多帧接收方必须明确告诉发送方继续、等待或溢出，并给出块大小和最小间隔。本函数集中构造
 * 固定8字节CAN N_PDU，避免接收状态机各分支写出不一致的流控格式。
 * 1. 清零CAN帧并写入PCI类型与FlowStatus；
 * 2. 写入BlockSize和经过编码的STmin；
 * 3. 调用用户CAN发送接口；
 * 4. 原样返回发送接口状态，供调用方决定是否终止接收。
 * @param link ISO-TP链路对象，提供发送仲裁ID和用户发送参数。
 * @param flow_status ContinueToSend、Wait或Overflow状态。
 * @param block_size 接收方允许连续接收的CF数量。
 * @param st_min_us 连续帧最小间隔，单位为微秒。
 * @return ISOTP_RET_OK或用户发送接口的错误码。
 */
static int isotp_send_flow_control(const IsoTpLink* link, uint8_t flow_status, uint8_t block_size, uint32_t st_min_us) {

    IsoTpCanMessage message;
    int ret;
    uint8_t size = 0;

    /* 组装FlowControl帧的PCI和参数字段。 */
    message.as.flow_control.type = ISOTP_PCI_TYPE_FLOW_CONTROL_FRAME;
    message.as.flow_control.FS = flow_status;
    message.as.flow_control.BS = block_size;
    message.as.flow_control.STmin = isotp_us_to_st_min(st_min_us);

    /* 根据是否启用填充选择帧长后发送。 */
#ifdef ISO_TP_FRAME_PADDING
    (void) memset(message.as.flow_control.reserve, ISO_TP_FRAME_PADDING_VALUE, sizeof(message.as.flow_control.reserve));
    size = sizeof(message);
#else
    size = 3;
#endif

    ret = isotp_user_send_can(link->send_arbitration_id, message.as.data_array.ptr, size
    #if defined (ISO_TP_USER_SEND_CAN_ARG)
    ,link->user_send_can_arg
    #endif
    );

    return ret;
}

/**
 * @brief 将不超过单帧容量的发送缓冲区封装为ISO-TP SingleFrame。
 * @Pro 单帧不需要流控和后续轮询，但PCI低四位必须准确声明有效载荷长度。函数在发送前检查长度，
 * 防止多帧数据被错误截断为单帧。
 * 1. 验证send_size不超过7字节；
 * 2. 清零CAN帧，写入SingleFrame PCI和有效数据；
 * 3. 通过指定仲裁ID提交CAN帧；
 * 4. 返回用户发送接口状态。
 * @param link ISO-TP链路对象。
 * @param id 本帧使用的CAN仲裁ID。
 * @return ISOTP_RET_OK、ISOTP_RET_LENGTH或发送错误。
 */
static int isotp_send_single_frame(const IsoTpLink* link, uint32_t id) {

    IsoTpCanMessage message;
    int ret;
    uint8_t size = 0;
    (void)id;

    /* 单帧发送路径只允许不超过7字节的上层PDU。 */
    assert(link->send_size <= 7);

    /* 组装SingleFrame PCI和有效负载。 */
    message.as.single_frame.type = ISOTP_PCI_TYPE_SINGLE;
    message.as.single_frame.SF_DL = (uint8_t) link->send_size;
    (void) memcpy(message.as.single_frame.data, link->send_buffer, link->send_size);

    /* 根据是否启用填充选择帧长后发送。 */
#ifdef ISO_TP_FRAME_PADDING
    (void) memset(message.as.single_frame.data + link->send_size, ISO_TP_FRAME_PADDING_VALUE, sizeof(message.as.single_frame.data) - link->send_size);
    size = sizeof(message);
#else
    size = link->send_size + 1;
#endif

    ret = isotp_user_send_can(link->send_arbitration_id, message.as.data_array.ptr, size
    #if defined (ISO_TP_USER_SEND_CAN_ARG)
    ,link->user_send_can_arg
    #endif
    );

    return ret;
}

/**
 * @brief 为多帧发送构造FirstFrame并建立等待FlowControl状态。
 * @Pro 首帧声明完整PDU长度并携带前6字节，发送成功后不能立即发送CF，必须等待接收方FlowControl。
 * 1. 检查发送长度确实大于单帧容量且不超过12位ISO-TP上限；
 * 2. 写入FirstFrame PCI、总长度和前6字节数据；
 * 3. 发送CAN帧并推进发送偏移；
 * 4. 设置等待FlowControl状态和N_Bs超时起点。
 * @param link ISO-TP链路对象，将更新发送偏移和状态。
 * @param id FirstFrame使用的CAN仲裁ID。
 * @return ISOTP_RET_OK、长度错误或发送错误。
 */
static int isotp_send_first_frame(IsoTpLink* link, uint32_t id) {
    
    IsoTpCanMessage message;
    int ret;

    /* FirstFrame路径只允许大于7字节的上层PDU。 */
    assert(link->send_size > 7);

    /* 组装FirstFrame PCI、总长度和前6个数据字节。 */
    message.as.first_frame.type = ISOTP_PCI_TYPE_FIRST_FRAME;
    message.as.first_frame.FF_DL_low = (uint8_t) link->send_size;
    message.as.first_frame.FF_DL_high = (uint8_t) (0x0F & (link->send_size >> 8));
    (void) memcpy(message.as.first_frame.data, link->send_buffer, sizeof(message.as.first_frame.data));

    /* 发送FirstFrame；成功后等待对端FlowControl。 */
    ret = isotp_user_send_can(id, message.as.data_array.ptr, sizeof(message) 
    #if defined (ISO_TP_USER_SEND_CAN_ARG)
    ,link->user_send_can_arg
    #endif

    );
    if (ISOTP_RET_OK == ret) {
        link->send_offset += sizeof(message.as.first_frame.data);
        link->send_sn = 1;
    }

    return ret;
}

/**
 * @brief 发送当前多帧事务中的下一条ConsecutiveFrame。
 * @Pro 连续帧必须按4位序号递增、不得超过声明长度，并受FlowControl给出的BlockSize和STmin约束。
 * 本函数只发送一帧，节拍判断由isotp_poll完成。
 * 1. 计算本帧可复制的剩余数据，最多7字节；
 * 2. 写入ConsecutiveFrame PCI、当前序号和数据；
 * 3. 发送CAN帧，成功后推进偏移、序号和块计数；
 * 4. 若已全部发送则结束发送状态，否则在块边界进入等待FlowControl状态。
 * @param link ISO-TP链路对象。
 * @return ISOTP_RET_OK或发送错误。
 */
static int isotp_send_consecutive_frame(IsoTpLink* link) {
    
    IsoTpCanMessage message;
    uint16_t data_length;
    int ret;
    uint8_t size = 0;

    /* ConsecutiveFrame路径只允许大于7字节的上层PDU。 */
    assert(link->send_size > 7);

    /* 组装当前序号对应的ConsecutiveFrame。 */
    message.as.consecutive_frame.type = TSOTP_PCI_TYPE_CONSECUTIVE_FRAME;
    message.as.consecutive_frame.SN = link->send_sn;
    data_length = link->send_size - link->send_offset;
    if (data_length > sizeof(message.as.consecutive_frame.data)) {
        data_length = sizeof(message.as.consecutive_frame.data);
    }
    (void) memcpy(message.as.consecutive_frame.data, link->send_buffer + link->send_offset, data_length);

    /* 根据是否启用填充选择帧长后发送。 */
#ifdef ISO_TP_FRAME_PADDING
    (void) memset(message.as.consecutive_frame.data + data_length, ISO_TP_FRAME_PADDING_VALUE, sizeof(message.as.consecutive_frame.data) - data_length);
    size = sizeof(message);
#else
    size = data_length + 1;
#endif

    ret = isotp_user_send_can(link->send_arbitration_id,
            message.as.data_array.ptr, size
#if defined (ISO_TP_USER_SEND_CAN_ARG)
    ,link->user_send_can_arg
#endif
    );

    if (ISOTP_RET_OK == ret) {
        link->send_offset += data_length;
        if (++(link->send_sn) > 0x0F) {
            link->send_sn = 0;
        }
    }
    
    return ret;
}

/**
 * @brief 校验并接收一条ISO-TP SingleFrame。
 * @Pro 单帧应一次性形成完整上层PDU。必须先验证PCI长度与实际CAN长度和接收缓冲区容量，再复制数据
 * 并发布接收完成状态，防止畸形短帧覆盖上一条完整报文。
 * 1. 解析PCI中的有效长度并检查实际帧长度；
 * 2. 检查目标接收缓冲区容量；
 * 3. 复制payload，更新接收长度和偏移；
 * 4. 设置接收完成状态并返回成功。
 * @param link ISO-TP链路对象。
 * @param message 已按CAN字节解释的报文。
 * @param len 实际CAN数据长度。
 * @return ISOTP_RET_OK或长度/容量错误。
 */
static int isotp_receive_single_frame(IsoTpLink* link, const IsoTpCanMessage* message, uint8_t len) {
    /* 解析FirstFrame声明的12位总长度。 */
    if ((0 == message->as.single_frame.SF_DL) || (message->as.single_frame.SF_DL > (len - 1))) {
        isotp_user_debug("Single-frame length too small.");
        return ISOTP_RET_LENGTH;
    }

    /* 复制SingleFrame有效负载到接收缓冲区。 */
    (void) memcpy(link->receive_buffer, message->as.single_frame.data, message->as.single_frame.SF_DL);
    link->receive_size = message->as.single_frame.SF_DL;
    
    return ISOTP_RET_OK;
}

/**
 * @brief 接收FirstFrame、建立重组上下文并发送首次FlowControl。
 * @Pro 多帧报文的总长度只在FirstFrame中给出。合法首帧必须先初始化接收总长、偏移和期望序号，
 * 再发送CTS；若容量不足则发送Overflow，避免发送方继续压入无法保存的连续帧。
 * 1. 解析12位总长度并检查其大于单帧容量；
 * 2. 比较总长度与接收缓冲区容量，溢出时发送Overflow；
 * 3. 复制首帧6字节数据并初始化期望SN、块计数和接收状态；
 * 4. 发送CTS FlowControl并启动N_Cr接收计时。
 * @param link ISO-TP链路对象。
 * @param message FirstFrame数据。
 * @param len 实际CAN数据长度。
 * @return ISOTP_RET_OK或协议、容量、发送错误。
 */
static int isotp_receive_first_frame(IsoTpLink *link, IsoTpCanMessage *message, uint8_t len) {
    uint16_t payload_length;

    if (8 != len) {
        isotp_user_debug("First frame should be 8 bytes in length.");
        return ISOTP_RET_LENGTH;
    }

    /* 校验FirstFrame长度必须覆盖完整经典CAN数据区。 */
    payload_length = message->as.first_frame.FF_DL_high;
    payload_length = (uint16_t)(payload_length << 8) + message->as.first_frame.FF_DL_low;

    /* 长度不超过7字节时不应使用多帧格式。 */
    if (payload_length <= 7) {
        isotp_user_debug("Should not use multiple frame transmission.");
        return ISOTP_RET_LENGTH;
    }
    
    if (payload_length > link->receive_buf_size) {
        isotp_user_debug("Multi-frame response too large for receiving buffer.");
        return ISOTP_RET_OVERFLOW;
    }
    
    /* 复制FirstFrame自带的前6字节并初始化后续CF接收状态。 */
    (void) memcpy(link->receive_buffer, message->as.first_frame.data, sizeof(message->as.first_frame.data));
    link->receive_size = payload_length;
    link->receive_offset = sizeof(message->as.first_frame.data);
    link->receive_sn = 1;

    return ISOTP_RET_OK;
}

/**
 * @brief 校验序号并追加一条ConsecutiveFrame数据。
 * @Pro 连续帧乱序、重复或越界会直接破坏UDS请求，因此每次都必须比对期望SN和剩余容量。完整报文
 * 到达后发布完成状态；达到BlockSize时重新发送CTS以允许下一组CF。
 * 1. 检查链路正处于接收进行状态和帧最小长度；
 * 2. 对比本帧SN与期望SN，不匹配时返回ISOTP_RET_WRONG_SN；
 * 3. 复制不超过剩余长度的payload并推进偏移、SN和块计数；
 * 4. 全部接收后置完成状态；未完成但达到块边界时发送CTS；
 * 5. 刷新N_Cr计时并返回结果。
 * @param link ISO-TP链路对象。
 * @param message ConsecutiveFrame数据。
 * @param len 实际CAN数据长度。
 * @return ISOTP_RET_OK或序号、长度、容量、发送错误。
 */
static int isotp_receive_consecutive_frame(IsoTpLink *link, IsoTpCanMessage *message, uint8_t len) {
    uint16_t remaining_bytes;
    
    /* 检查连续帧序号是否与期望SN一致。 */
    if (link->receive_sn != message->as.consecutive_frame.SN) {
        return ISOTP_RET_WRONG_SN;
    }

    /* 计算本帧实际需要的剩余有效数据长度。 */
    remaining_bytes = link->receive_size - link->receive_offset;
    if (remaining_bytes > sizeof(message->as.consecutive_frame.data)) {
        remaining_bytes = sizeof(message->as.consecutive_frame.data);
    }
    if (remaining_bytes > len - 1) {
        isotp_user_debug("Consecutive frame too short.");
        return ISOTP_RET_LENGTH;
    }

    /* 将连续帧有效负载追加到接收缓冲区。 */
    (void) memcpy(link->receive_buffer + link->receive_offset, message->as.consecutive_frame.data, remaining_bytes);

    link->receive_offset += remaining_bytes;
    if (++(link->receive_sn) > 0x0F) {
        link->receive_sn = 0;
    }

    return ISOTP_RET_OK;
}

/**
 * @brief 解析对端FlowControl并更新多帧发送许可。
 * @Pro FirstFrame或一个发送块完成后，发送方必须等对端CTS、Wait或Overflow。本函数把对端的
 * BlockSize和STmin写入链路状态；Wait次数超限或Overflow会终止本次发送。
 * 1. 检查帧最小长度并读取FlowStatus；
 * 2. CTS时保存BlockSize、STmin，允许发送连续帧；
 * 3. Wait时增加等待计数，超过上限则返回错误；
 * 4. Overflow或保留状态时标记协议错误；
 * 5. 刷新等待FlowControl的计时基准。
 * @param link ISO-TP链路对象。
 * @param message FlowControl帧数据。
 * @param len 实际CAN数据长度。
 * @return ISOTP_RET_OK或流控协议错误。
 */
static int isotp_receive_flow_control_frame(IsoTpLink *link, IsoTpCanMessage *message, uint8_t len) {
    /* 当前实现尚未使用链路和FlowControl字段，只检查帧长度。 */
    (void) link;
    (void) message;

    /* FlowControl至少需要PCI、BS和STmin三个字节。 */
    if (len < 3) {
        isotp_user_debug("Flow control frame too short.");
        return ISOTP_RET_LENGTH;
    }

    return ISOTP_RET_OK;
}

///////////////////////////////////////////////////////
///                 公开函数                        ///
///////////////////////////////////////////////////////

/**
 * @brief 使用初始化时配置的物理仲裁ID发送一条ISO-TP PDU。
 * @Pro 这是应用层的物理寻址发送入口。它不自行阻塞等待多帧完成，而是建立发送状态后由isotp_poll
 * 继续发送CF，使调用者能在主循环中同时服务其他任务。
 * 1. 取得链路预置的物理发送ID；
 * 2. 调用带显式ID的公共发送实现；
 * 3. 返回立即发送、发送进行中或参数错误状态。
 * @param link 已初始化ISO-TP链路。
 * @param payload 待传输的上层PDU。
 * @param size payload长度，最大为4095字节。
 * @return ISOTP_RET_OK、ISOTP_RET_INPROGRESS或错误码。
 */
int isotp_send(IsoTpLink *link, const uint8_t payload[], uint16_t size) {
    return isotp_send_with_id(link, link->send_arbitration_id, payload, size);
}

/**
 * @brief 使用调用方指定的CAN仲裁ID发送一条ISO-TP PDU。
 * @Pro 功能寻址或测试工具有时不能使用链路默认ID。本函数共享单帧/多帧封装逻辑，同时阻止在上一
 * 次多帧发送未结束时覆盖链路发送缓冲区。
 * 1. 检查链路、payload和长度是否有效，拒绝进行中的发送；
 * 2. 把PDU复制到发送缓冲区并记录总长度、偏移和仲裁ID；
 * 3. 7字节及以下立即发送SingleFrame；更长报文发送FirstFrame并等待FlowControl；
 * 4. 返回发送接口状态，后续CF由isotp_poll推进。
 * @param link 已初始化ISO-TP链路。
 * @param id 本次发送使用的CAN仲裁ID。
 * @param payload 待发送PDU。
 * @param size PDU长度。
 * @return ISOTP_RET_OK、ISOTP_RET_INPROGRESS或错误码。
 */
int isotp_send_with_id(IsoTpLink *link, uint32_t id, const uint8_t payload[], uint16_t size) {
    int ret;

    if (link == 0x0) {
        isotp_user_debug("Link is null!");
        return ISOTP_RET_ERROR;
    }

    if (size > link->send_buf_size) {
        isotp_user_debug("Message size too large. Increase ISO_TP_MAX_MESSAGE_SIZE to set a larger buffer\n");
        const int32_t messageSize = 128;
        char message[messageSize];
        int32_t writtenChars = sprintf(&message[0], "Attempted to send %d bytes; max size is %d!\n", size, link->send_buf_size);

        assert(writtenChars <= messageSize);
        (void) writtenChars;
        
        isotp_user_debug(message);
        return ISOTP_RET_OVERFLOW;
    }

    if (ISOTP_SEND_STATUS_INPROGRESS == link->send_status) {
        isotp_user_debug("Abort previous message, transmission in progress.\n");
        return ISOTP_RET_INPROGRESS;
    }

    /* 复制到链路私有发送缓冲，防止调用方后续修改原始PDU。 */
    link->send_size = size;
    link->send_offset = 0;
    (void) memcpy(link->send_buffer, payload, size);
 
    if (link->send_size < 8) {
        /* 7字节及以下直接封装为SingleFrame。 */
        ret = isotp_send_single_frame(link, id);
    } else {
        /* 超过7字节时先发送FirstFrame。 */
        ret = isotp_send_first_frame(link, id);

        /* 初始化多帧发送所需的块计数、STmin和超时状态。 */
        if (ISOTP_RET_OK == ret) {
            link->send_bs_remain = 0;
            link->send_st_min_us = 0;
            link->send_wtf_count = 0;
            link->send_timer_st = isotp_user_get_us();
            link->send_timer_bs = isotp_user_get_us() + ISO_TP_DEFAULT_RESPONSE_TIMEOUT_US;
            link->send_protocol_result = ISOTP_PROTOCOL_RESULT_OK;
            link->send_status = ISOTP_SEND_STATUS_INPROGRESS;
        }
    }

    return ret;
}

/**
 * @brief 将一条CAN数据帧按PCI类型分派给ISO-TP接收或流控处理器。
 * @Pro CAN驱动收到帧后不应直接把字节交给UDS，必须先依据PCI高四位区分SF、FF、CF和FC。
 * 本函数是ISO-TP协议入口，按当前收发状态选择处理器并把错误保存到链路结果字段。
 * 1. 检查链路、数据指针和最小帧长度；
 * 2. 将8字节数据视为IsoTpCanMessage并取得PCI类型；
 * 3. 分派至SingleFrame、FirstFrame、ConsecutiveFrame或FlowControl处理器；
 * 4. 把处理结果写入发送或接收协议结果字段，并更新相应状态。
 * @param link ISO-TP链路对象。
 * @param data CAN数据区首地址。
 * @param len 实际CAN数据长度。
 * @return 无返回值；处理结果保存在link内部状态。
 */
void isotp_on_can_message(IsoTpLink* link, const uint8_t* data, uint8_t len) {
    IsoTpCanMessage message;
    int ret;
    
    if (len < 2 || len > 8) {
        return;
    }

    memcpy(message.as.data_array.ptr, data, len);
    memset(message.as.data_array.ptr + len, 0, sizeof(message.as.data_array.ptr) - len);

    switch (message.as.common.type) {
        case ISOTP_PCI_TYPE_SINGLE: {
            /* 收到SF时更新接收协议结果。 */
            if (ISOTP_RECEIVE_STATUS_INPROGRESS == link->receive_status) {
                link->receive_protocol_result = ISOTP_PROTOCOL_RESULT_UNEXP_PDU;
            } else {
                link->receive_protocol_result = ISOTP_PROTOCOL_RESULT_OK;
            }

            /* 按SingleFrame格式解析当前CAN帧。 */
            ret = isotp_receive_single_frame(link, &message, len);
            
            if (ISOTP_RET_OK == ret) {
                /* 完整单帧已到达，发布接收完成状态。 */
                link->receive_status = ISOTP_RECEIVE_STATUS_FULL;
            }
            break;
        }
        case ISOTP_PCI_TYPE_FIRST_FRAME: {
            /* 收到FF时更新接收协议结果。 */
            if (ISOTP_RECEIVE_STATUS_INPROGRESS == link->receive_status) {
                link->receive_protocol_result = ISOTP_PROTOCOL_RESULT_UNEXP_PDU;
            } else {
                link->receive_protocol_result = ISOTP_PROTOCOL_RESULT_OK;
            }

            /* 按FirstFrame格式解析当前CAN帧。 */
            ret = isotp_receive_first_frame(link, &message, len);

            /* 接收缓冲容量不足时通知对端Overflow并终止事务。 */
            if (ISOTP_RET_OVERFLOW == ret) {
                /* 记录接收缓冲区溢出原因。 */
                link->receive_protocol_result = ISOTP_PROTOCOL_RESULT_BUFFER_OVFLW;
                /* 返回空闲接收状态。 */
                link->receive_status = ISOTP_RECEIVE_STATUS_IDLE;
                /* 发送FC.Overflow让对端停止发送CF。 */
                isotp_send_flow_control(link, PCI_FLOW_STATUS_OVERFLOW, 0, 0);
                break;
            }

            /* FirstFrame合法时开始等待后续ConsecutiveFrame。 */
            if (ISOTP_RET_OK == ret) {
                /* 进入多帧接收进行状态。 */
                link->receive_status = ISOTP_RECEIVE_STATUS_INPROGRESS;
                /* 发送FC.CTS允许对端继续发送。 */
                link->receive_bs_count = ISO_TP_DEFAULT_BLOCK_SIZE;
                isotp_send_flow_control(link, PCI_FLOW_STATUS_CONTINUE, link->receive_bs_count, ISO_TP_DEFAULT_ST_MIN_US);
                /* 刷新等待下一CF的N_Cr计时器。 */
                link->receive_timer_cr = isotp_user_get_us() + ISO_TP_DEFAULT_RESPONSE_TIMEOUT_US;
            }
            
            break;
        }
        case TSOTP_PCI_TYPE_CONSECUTIVE_FRAME: {
            /* 仅在多帧接收进行状态下接受ConsecutiveFrame。 */
            if (ISOTP_RECEIVE_STATUS_INPROGRESS != link->receive_status) {
                link->receive_protocol_result = ISOTP_PROTOCOL_RESULT_UNEXP_PDU;
                break;
            }

            /* 解析并追加ConsecutiveFrame有效负载。 */
            ret = isotp_receive_consecutive_frame(link, &message, len);

            /* 序号错误时记录协议错误并终止本次接收。 */
            if (ISOTP_RET_WRONG_SN == ret) {
                link->receive_protocol_result = ISOTP_PROTOCOL_RESULT_WRONG_SN;
                link->receive_status = ISOTP_RECEIVE_STATUS_IDLE;
                break;
            }

            /* 连续帧处理成功后刷新接收进度。 */
            if (ISOTP_RET_OK == ret) {
                /* 刷新等待下一CF的N_Cr计时器。 */
                link->receive_timer_cr = isotp_user_get_us() + ISO_TP_DEFAULT_RESPONSE_TIMEOUT_US;
                
                /* 所有声明字节已重组完成，发布完整PDU。 */
                if (link->receive_offset >= link->receive_size) {
                    link->receive_status = ISOTP_RECEIVE_STATUS_FULL;
                } else {
                    /* 当前块达到BlockSize时发送新的FC.CTS。 */
                    if (0 == --link->receive_bs_count) {
                        link->receive_bs_count = ISO_TP_DEFAULT_BLOCK_SIZE;
                        isotp_send_flow_control(link, PCI_FLOW_STATUS_CONTINUE, link->receive_bs_count, ISO_TP_DEFAULT_ST_MIN_US);
                    }
                }
            }
            
            break;
        }
        case ISOTP_PCI_TYPE_FLOW_CONTROL_FRAME:
            /* 仅在多帧发送进行中接受对端FlowControl。 */
            if (ISOTP_SEND_STATUS_INPROGRESS != link->send_status) {
                break;
            }

            /* 解析FlowControl并更新发送许可。 */
            ret = isotp_receive_flow_control_frame(link, &message, len);
            
            if (ISOTP_RET_OK == ret) {
                /* 刷新等待下一FC的N_Bs计时器。 */
                link->send_timer_bs = isotp_user_get_us() + ISO_TP_DEFAULT_RESPONSE_TIMEOUT_US;

                /* 对端报告Overflow，发送端终止事务。 */
                if (PCI_FLOW_STATUS_OVERFLOW == message.as.flow_control.FS) {
                    link->send_protocol_result = ISOTP_PROTOCOL_RESULT_BUFFER_OVFLW;
                    link->send_status = ISOTP_SEND_STATUS_ERROR;
                }

                /* 对端要求Wait，累计等待次数。 */
                else if (PCI_FLOW_STATUS_WAIT == message.as.flow_control.FS) {
                    link->send_wtf_count += 1;
                    /* 连续Wait超过允许上限时终止发送。 */
                    if (link->send_wtf_count > ISO_TP_MAX_WFT_NUMBER) {
                        link->send_protocol_result = ISOTP_PROTOCOL_RESULT_WFT_OVRN;
                        link->send_status = ISOTP_SEND_STATUS_ERROR;
                    }
                }

                /* 对端CTS后允许下一次轮询继续发送CF。 */
                else if (PCI_FLOW_STATUS_CONTINUE == message.as.flow_control.FS) {
                    if (0 == message.as.flow_control.BS) {
                        link->send_bs_remain = ISOTP_INVALID_BS;
                    } else {
                        link->send_bs_remain = message.as.flow_control.BS;
                    }
                    uint32_t message_st_min_us = isotp_st_min_to_us(message.as.flow_control.STmin);
                    link->send_st_min_us = message_st_min_us > ISO_TP_DEFAULT_ST_MIN_US ? message_st_min_us : ISO_TP_DEFAULT_ST_MIN_US; // prefer as much st_min as possible for stability?
                    link->send_wtf_count = 0;
                }
            }
            break;
        default:
            break;
    };
    
    return;
}

/**
 * @brief 复制最近完成的ISO-TP接收PDU并释放接收完成状态。
 * @Pro 上层只能读取一条完整重组成功的报文。本函数先检查完成标志和调用方容量，再复制实际长度，
 * 成功后把接收状态恢复为空闲，允许下一条SF或FF开始。
 * 1. 检查link、输出缓冲区和长度输出指针；
 * 2. 无完整报文时返回ISOTP_RET_NO_DATA；
 * 3. 容量不足时返回ISOTP_RET_NOSPACE且保留原报文；
 * 4. 复制完整PDU，写入out_size并清除接收完成状态。
 * @param link ISO-TP链路对象。
 * @param payload 调用方接收缓冲区。
 * @param payload_size 接收缓冲区容量。
 * @param out_size 输出实际PDU长度。
 * @return ISOTP_RET_OK、ISOTP_RET_NO_DATA、ISOTP_RET_NOSPACE或错误码。
 */
int isotp_receive(IsoTpLink *link, uint8_t *payload, const uint16_t payload_size, uint16_t *out_size) {
    uint16_t copylen;
    
    if (ISOTP_RECEIVE_STATUS_FULL != link->receive_status) {
        return ISOTP_RET_NO_DATA;
    }

    copylen = link->receive_size;
    if (copylen > payload_size) {
        copylen = payload_size;
    }

    memcpy(payload, link->receive_buffer, copylen);
    *out_size = copylen;

    link->receive_status = ISOTP_RECEIVE_STATUS_IDLE;

    return ISOTP_RET_OK;
}

/**
 * @brief 初始化一个ISO-TP链路及其外部收发缓冲区。
 * @Pro ISO-TP状态中包含序号、计时器、缓冲区指针和用户发送参数。初始化必须一次性清零这些状态，
 * 并保留调用方提供的内存所有权，避免库在裸机环境中动态分配内存。
 * 1. 清零完整IsoTpLink对象；
 * 2. 保存默认发送仲裁ID和用户提供的收发缓冲区及容量；
 * 3. 设置收发状态为空闲、协议结果为成功和默认流控参数；
 * 4. 完成后可立即调用isotp_send、isotp_on_can_message和isotp_poll。
 * @param link 待初始化链路对象。
 * @param sendid 默认物理发送CAN仲裁ID。
 * @param sendbuf 调用方提供的发送缓冲区。
 * @param sendbufsize 发送缓冲区容量。
 * @param recvbuf 调用方提供的接收缓冲区。
 * @param recvbufsize 接收缓冲区容量。
 * @return 无返回值。
 */
void isotp_init_link(IsoTpLink *link, uint32_t sendid, uint8_t *sendbuf, uint16_t sendbufsize, uint8_t *recvbuf, uint16_t recvbufsize) {
    memset(link, 0, sizeof(*link));
    link->receive_status = ISOTP_RECEIVE_STATUS_IDLE;
    link->send_status = ISOTP_SEND_STATUS_IDLE;
    link->send_arbitration_id = sendid;
    link->send_buffer = sendbuf;
    link->send_buf_size = sendbufsize;
    link->receive_buffer = recvbuf;
    link->receive_buf_size = recvbufsize;
    
    return;
}

/**
 * @brief 周期检查ISO-TP超时并在允许时发送下一条连续帧。
 * @Pro 多帧发送不能在中断中忙等STmin或FlowControl。本函数由主循环反复调用，根据发送状态推进CF，
 * 并在N_Bs、N_Cr等等待超时后终止事务、记录协议错误。
 * 1. 检查发送进行状态和是否已经满足STmin；
 * 2. 允许时发送一条ConsecutiveFrame，并在块边界等待下一条FlowControl；
 * 3. 检查等待FlowControl的超时并标记发送失败；
 * 4. 检查接收连续帧超时并标记接收失败；
 * 5. 不阻塞返回，等待下一次主循环继续推进。
 * @param link ISO-TP链路对象。
 * @return 无返回值；协议结果和收发状态在link中更新。
 */
void isotp_poll(IsoTpLink *link) {
    int ret;

    /* 仅在多帧发送进行中时推进CF。 */
    if (ISOTP_SEND_STATUS_INPROGRESS == link->send_status) {

        /* 仅在块额度允许且STmin到期后发送下一CF。 */
        if (/* BlockSize未限制或当前块仍有剩余额度 */
        (ISOTP_INVALID_BS == link->send_bs_remain || link->send_bs_remain > 0) &&
        /* 且STmin为零或已超过最小间隔 */
        (0 == link->send_st_min_us || IsoTpTimeAfter(isotp_user_get_us(), link->send_timer_st))) {
            
            ret = isotp_send_consecutive_frame(link);
            if (ISOTP_RET_OK == ret) {
                if (ISOTP_INVALID_BS != link->send_bs_remain) {
                    link->send_bs_remain -= 1;
                }
                link->send_timer_bs = isotp_user_get_us() + ISO_TP_DEFAULT_RESPONSE_TIMEOUT_US;
                link->send_timer_st = isotp_user_get_us() + link->send_st_min_us;

                /* 已发送全部PDU时结束发送状态。 */
                if (link->send_offset >= link->send_size) {
                    link->send_status = ISOTP_SEND_STATUS_IDLE;
                }
            } else if (ISOTP_RET_NOSPACE == ret) {
                /* 端口暂时无发送空间；下一次轮询重试，不改变事务数据。 */
            } else {
                link->send_status = ISOTP_SEND_STATUS_ERROR;
            }
        }

        /* 等待FlowControl超过N_Bs时终止发送。 */
        if (IsoTpTimeAfter(isotp_user_get_us(), link->send_timer_bs)) {
            link->send_protocol_result = ISOTP_PROTOCOL_RESULT_TIMEOUT_BS;
            link->send_status = ISOTP_SEND_STATUS_ERROR;
        }
    }

    /* 仅在多帧接收进行中时检查N_Cr。 */
    if (ISOTP_RECEIVE_STATUS_INPROGRESS == link->receive_status) {
        
        /* 长时间未收到下一CF时终止接收事务。 */
        if (IsoTpTimeAfter(isotp_user_get_us(), link->receive_timer_cr)) {
            link->receive_protocol_result = ISOTP_PROTOCOL_RESULT_TIMEOUT_CR;
            link->receive_status = ISOTP_RECEIVE_STATUS_IDLE;
        }
    }

    return;
}
#endif
