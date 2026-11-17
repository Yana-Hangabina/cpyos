// Phase-0 probe for the SD code-paging plan. It does not render PDFs; it only
// proves whether ESP32-S3 can execute PSRAM-backed code pages through an MMU
// window and whether an ITLB-miss handler can remap a page on demand.
//
// Enable with -DCROSSPOINT_PAGING_PROBE. The serial entry point is CMD:PGPROBE.
#if defined(CROSSPOINT_PAGING_PROBE)

#include <Arduino.h>
#include <Logging.h>
#include <esp_cache.h>
#include <esp_mmu_map.h>
#include <esp_heap_caps.h>
#include <hal/mmu_hal.h>
#include <soc/soc.h>
#include <xtensa_api.h>

#include <cstdint>
#include <cstring>

namespace {

constexpr uint32_t kProbeVaddr2 = 0x43100000;  // never mapped: forces ITLB miss

// Xtensa little-endian machine code for: int probe_add(int x) { return x + 1; }
constexpr uint8_t kProbeCode[] = {0x36, 0x21, 0x00, 0x1b, 0x22, 0x1d, 0xf0};

uint8_t* gPage = nullptr;
uint32_t gPaddr = 0;
uint32_t gVaddr = 0;
uint32_t gPageSize = 0;
bool gHandlerInstalled = false;
volatile uint32_t gFaultCount = 0;

void IRAM_ATTR itlbMissHandler(XtExcFrame* frame) {
  ++gFaultCount;
  const uint32_t faultPc = frame->pc;
  LOG_ERR("PGPROBE", "ITLB miss pc=0x%08x", static_cast<unsigned>(faultPc));
  if (gPaddr == 0 || gVaddr == 0 || gPageSize == 0) return;

  const uint32_t pageBase = gVaddr & ~(gPageSize - 1);
  uint32_t mapped = 0;
  // ESP32-S3 has one MMU peripheral; instruction/data mappings share it.
  mmu_hal_map_region(0, MMU_TARGET_PSRAM0, pageBase, static_cast<uint32_t>(gPaddr), gPageSize, &mapped);
  esp_cache_msync(reinterpret_cast<void*>(pageBase), gPageSize,
                  ESP_CACHE_MSYNC_FLAG_INVALIDATE | ESP_CACHE_MSYNC_FLAG_TYPE_INST);
  if (mapped < gPageSize) {
    LOG_ERR("PGPROBE", "remap failed: mapped=%u", static_cast<unsigned>(mapped));
  }
}

}  // namespace

namespace pdf_paging_probe {

void run() {
  gPageSize = mmu_hal_pages_to_bytes(0, 1);
  gPage = static_cast<uint8_t*>(heap_caps_aligned_alloc(gPageSize, gPageSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (gPage == nullptr) {
    LOG_ERR("PGPROBE", "PSRAM page allocation failed");
    return;
  }
  std::memset(gPage, 0, gPageSize);
  std::memcpy(gPage, kProbeCode, sizeof(kProbeCode));
  esp_cache_msync(gPage, gPageSize, 0);

  // PSRAM external virtual space starts at SOC_DROM_LOW; the MMU paddr is
  // the offset from that base for a heap_caps_malloc(SPIRAM) block.
  mmu_target_t target = MMU_TARGET_FLASH0;
  esp_err_t perr = esp_mmu_vaddr_to_paddr(gPage, reinterpret_cast<esp_paddr_t*>(&gPaddr), &target);
  if (perr != ESP_OK) {
    gPaddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(gPage) - SOC_DROM_LOW);
  }
  LOG_INF("PGPROBE", "page=%p paddr=0x%08x target=%d err=%d", gPage, static_cast<unsigned>(gPaddr),
          static_cast<int>(target), static_cast<int>(perr));
  void* mapped = nullptr;
  esp_err_t merr = esp_mmu_map(gPaddr, gPageSize, MMU_TARGET_PSRAM0,
                               static_cast<mmu_mem_caps_t>(MMU_MEM_CAP_EXEC | MMU_MEM_CAP_READ), 0, &mapped);
  LOG_INF("PGPROBE", "esp_mmu_map err=%d mapped=%p", static_cast<int>(merr), mapped);
  if (merr != ESP_OK || mapped == nullptr) return;
  gVaddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(mapped));

  using AddFn = int (*)(int);
  auto add = reinterpret_cast<AddFn>(mapped);
  const int first = add(41);
  LOG_INF("PGPROBE", "exec mapped page=%p result=%d (expect 42)", mapped, first);

  if (!gHandlerInstalled) {
    xt_set_exception_handler(EXCCAUSE_ITLB_MISS, &itlbMissHandler);
    xt_set_exception_handler(EXCCAUSE_INSTR_ERROR, &itlbMissHandler);
    xt_set_exception_handler(EXCCAUSE_INSTR_ADDR_ERROR, &itlbMissHandler);
    xt_set_exception_handler(EXCCAUSE_LOAD_STORE_ADDR_ERROR, &itlbMissHandler);
    gHandlerInstalled = true;
  }
  mmu_hal_unmap_region(0, gVaddr, gPageSize);
  gVaddr = kProbeVaddr2;
  auto add2 = reinterpret_cast<AddFn>(reinterpret_cast<void*>(static_cast<uintptr_t>(kProbeVaddr2)));
  LOG_INF("PGPROBE", "calling never-mapped page=%p to force ITLB miss", add2);
  const int second = add2(41);
  LOG_INF("PGPROBE", "ITLB remap result=%d faults=%u (expect 42/1)", second,
          static_cast<unsigned>(gFaultCount));
  LOG_INF("PGPROBE", "SUMMARY mapped=%u first=%d second=%d faults=%u", gPageSize, first, second,
          static_cast<unsigned>(gFaultCount));
}

}  // namespace pdf_paging_probe

#endif  // CROSSPOINT_PAGING_PROBE
