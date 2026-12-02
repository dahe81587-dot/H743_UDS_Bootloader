#ifndef UDS_REQUEST_GUARD_H /* 头文件保护：同一翻译单元重复包含时不重复定义模型类型。 */
#define UDS_REQUEST_GUARD_H /* 头文件/测试宏在本翻译单元生效，不改变实际目标工程的配置。 */

#include "iso14229.h" /* 导入本模型所需类型或真实接口，不连接PC端刷写工具。 */

/** H743 Boot请求门禁：只验证项目支持服务的长度和32位地址编码，不执行Flash操作。 */
UDSErr_t UdsRequestGuard_Validate(const UDSServer_t *server, const UDSReq_t *request); /* 声明模型或保护接口，具体顺序与输入输出详见实现处@Pro。 */

#endif /* 结束本头文件或条件分支的编译保护。 */
