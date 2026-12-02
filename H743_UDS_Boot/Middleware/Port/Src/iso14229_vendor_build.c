/*
 * The fixed upstream snapshot stays in the top-level ThirdParty directory.
 * This translation unit lets STM32CubeIDE build that source without copying
 * or editing generated makefiles.
 */
/* 阶段5由项目UdsServer统一执行“三次失败后10秒”等待，避免与上游逐次1秒限流产生双重NRC语义。 */
#define UDS_SERVER_0x27_BRUTE_FORCE_MITIGATION_AUTH_FAIL_DELAY_MS (0)
#include "uds_request_guard.h"
#define UDS_SERVER_REQUEST_VALIDATION UdsRequestGuard_Validate
#include "../../../../ThirdParty/iso14229/iso14229.c"
