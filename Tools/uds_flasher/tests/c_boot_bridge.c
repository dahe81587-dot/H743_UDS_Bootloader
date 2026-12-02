/**
 * @file c_boot_bridge.c
 * @brief 将PC真实ISO-TP帧送入项目实际C协议/更新/镜像代码。
 * @Pro Python模型双方使用同一ISO-TP实现，可能共同犯错，因此增加独立C端互操作验证。
 * stdin/stdout管道代替CAN电气，沿用已有Flash地址映射模型；不修改生产C代码。
 * 不执行BootManager物理跳转、H743 HAL、Cache/ECC、STM706或真实NVIC复位。
 */
#include <windows.h>
#include <mmsystem.h>
#define main Bridge_ImageBaseline
#define FlashIf_ProgramAppFlashWord Bridge_FinalFirstWord
#include "../../../../Tests/host/test_stage6_image.c"
#undef FlashIf_ProgramAppFlashWord
#undef main
#include "../../../../H743_UDS_Boot/Middleware/Port/Src/iso14229_vendor_build.c"
#include "../../../../H743_UDS_Boot/App/Src/uds_server.c"
#include "../../../../H743_UDS_Boot/App/Src/uds_runtime.c"

uint32_t test_now, test_resets; /* stage4 HAL模型的可控时基/复位计数。 */
static bool s_input_ready, s_armed, s_sent;
static can_if_frame_t s_input;
static uint32_t s_boot_crc;

bool CanIf_Init(void) { s_input_ready = s_armed = s_sent = false; return true; }
bool CanIf_IsOperational(void) { return true; }
bool CanIf_Receive(can_if_frame_t *frame)
{
  if (!s_input_ready) return false;
  *frame = s_input;
  s_input_ready = false;
  return true;
}
bool CanIf_Transmit(const can_if_frame_t *frame)
{
  assert(frame->id == CAN_IF_RESPONSE_ID && frame->length == 8U);
  printf("%03X ", (unsigned)frame->id);
  for (unsigned i = 0; i < frame->length; ++i) printf("%02X", frame->data[i]);
  printf("\n");
  fflush(stdout); /* FC必须立即传给PC，否则PC无法继续CF。 */
  if (s_armed && frame->data[0] == 2U && frame->data[1] == 0x51U && frame->data[2] == 1U)
    s_sent = true;
  return true;
}
void CanIf_GetStats(can_if_stats_t *stats) { memset(stats, 0, sizeof(*stats)); }
void CanIf_ArmResetResponse(void) { s_armed = true; s_sent = false; }
bool CanIf_ResetResponseComplete(void) { return s_armed && s_sent; }
void BootManager_RequestStay(uint32_t reason) { assert(reason == BOOT_REASON_DIAGNOSTIC); }
boot_state_t BootManager_GetState(void) { return BOOT_STATE_STAY_REQUESTED; }
uint32_t BootManager_GetRequestReason(void) { return BOOT_REASON_DIAGNOSTIC; }
uint32_t BootManager_GetResetStatus(void) { return 0U; }
void Watchdog_GetStatus(watchdog_status_t *status) { memset(status, 0, sizeof(*status)); }

flash_if_result_t FlashIf_EraseAppSector(uint32_t sector)
{
  assert(sector < FLASH_IF_APP_SECTOR_COUNT);
  Sleep(10); /* 合成擦除延迟：使长操作真实走C端0x78；不是H743擦除时长证据。 */
  memset(&s_flash[APP_FLASH_BASE_ADDRESS - BOOT_FLASH_BASE_ADDRESS + sector * 0x20000U], 0xFF, 0x20000U);
  return FLASH_IF_OK;
}
flash_if_result_t FlashIf_EraseMetadataSector(void)
{
  Sleep(10);
  memset(&s_flash[IMAGE_METADATA_ADDRESS - BOOT_FLASH_BASE_ADDRESS], 0xFF, IMAGE_METADATA_SIZE_BYTES);
  return FLASH_IF_OK;
}
flash_if_result_t FlashIf_ProgramAppFlashWord(uint32_t address, const uint8_t data[32])
{
  assert(address >= APP_FLASH_BASE_ADDRESS + 32U && address <= APP_FLASH_END_ADDRESS - 32U);
  assert((address & 31U) == 0U);
  for (unsigned i = 0; i < 32; ++i)
  {
    uint8_t *target = &s_flash[address - BOOT_FLASH_BASE_ADDRESS + i];
    assert((*target & data[i]) == data[i]);
    *target &= data[i];
  }
  return FLASH_IF_OK;
}
uint32_t FlashIf_GetLastHalError(void) { return 0U; }

/** @brief 在退出时检查Boot模型区域未被写入，并报告真实镜像算法的启动准入。 */
static void Bridge_Report(void)
{
  const bool valid = ImageManager_IsApplicationValid();
  assert(Crc32_Calculate(s_flash, BOOT_FLASH_SIZE_BYTES) == s_boot_crc);
  for (size_t i = 0; i < BOOT_FLASH_SIZE_BYTES; ++i) assert(s_flash[i] == 0xA5U);
  fprintf(stderr, "{\"c_boot_model\":true,\"boot_model_unchanged\":true,\"image_admission_valid\":%s,\"model_resets\":%u,\"update_state\":%u,\"actual_app_executed\":false}\n",
          valid ? "true" : "false", (unsigned)test_resets, (unsigned)UpdateManager_GetState());
}

int main(void)
{
  HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  const DWORD started = GetTickCount();
  timeBeginPeriod(1); /* 仅主机模型请求毫秒级Sleep；退出时撤销，不更改ECU时限。 */
  setvbuf(stdin, NULL, _IONBF, 0); /* 禁止stdio预取后让PeekNamedPipe误判还有没有待处理帧。 */
  memset(s_flash, 0xFF, sizeof(s_flash));
  memset(s_flash, 0xA5, BOOT_FLASH_SIZE_BYTES); /* Boot哨兵，擦除/写入不得碰它。 */
  s_boot_crc = Crc32_Calculate(s_flash, BOOT_FLASH_SIZE_BYTES);
  assert(UdsRuntime_Init());
  printf("READY\n"); fflush(stdout);
  while (true)
  {
    DWORD available = 0;
    if (!PeekNamedPipe(input, NULL, 0, NULL, &available, NULL)) break;
    if (available)
    {
      char line[80], hex[17];
      unsigned id;
      if (!fgets(line, sizeof(line), stdin)) break;
      if (strncmp(line, "QUIT", 4) == 0) break;
      assert(sscanf(line, "%x %16s", &id, hex) == 2 && strlen(hex) == 16);
      assert(id == CAN_IF_REQUEST_ID);
      memset(&s_input, 0, sizeof(s_input));
      s_input.id = id; s_input.length = 8U;
      for (unsigned i = 0; i < 8; ++i)
      {
        unsigned value;
        assert(sscanf(&hex[i * 2U], "%2x", &value) == 1);
        s_input.data[i] = (uint8_t)value;
      }
      s_input_ready = true;
    }
    test_now = GetTickCount() - started;
    UdsRuntime_Task(); /* 真实C层从CAN帧起执行，不把完整PDU直接塞进Server。 */
    if (test_resets) break;
    Sleep(1);
  }
  Bridge_Report();
  timeEndPeriod(1);
  return 0;
}
