#include "HalSystem.h"

#include <FaultLog.h>
#include <HalStorage.h>
#include <Logging.h>
#include <NewTrace.h>

#include <cxxabi.h>

#include <cstdio>
#include <cstring>
#include <exception>
#include <new>

#include <Arduino.h>

#include <esp_chip_info.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_system.h>
#include <esp_timer.h>
#include "soc/lp_system_reg.h"
#include "soc/soc.h"

namespace HalSystem {

namespace {

// The last exception type the terminate handler saw, in static storage: the crash
// screen prints `throw=<name>` and must not allocate to get it. Empty until a C++
// failure happens, and empty after any clean boot.
char gExceptionName[48];

// The crash hooks the shared tree installs in lib/hal/HalSystem.cpp. This port
// cannot use that file (it links the Arduino wrappers and IDF panic hooks), but
// leaving the hooks uninstalled meant a `bad_alloc` or an uncaught type aborted
// with no record at all -- the 0.8.4 field report class, on the other device.
void portTerminateHandler() {
  // Same reasoning as Read Pico: `__terminate` names no exception, so the type is
  // the only fact that separates an empty std::function from a failed allocation.
  // The name stays mangled on purpose -- __cxa_demangle allocates, and this
  // handler runs because the heap or the code is already in trouble.
  const std::type_info* type = abi::__cxa_current_exception_type();
  snprintf(gExceptionName, sizeof(gExceptionName), "%s",
           type != nullptr && type->name() != nullptr ? type->name() : "terminate");
  fault::noteCppFailure(gExceptionName);
  abort();
}

void portNewHandler() {
  // The size of the request is the one fact a photograph cannot otherwise carry:
  // operator new() calls this handler, so the abort PC IS this function and even a
  // symbolized ELF names no caller (AGENTS 71, and the reason Read Pico's
  // crashNewHandler reads newtrace). NewTrace is fed by the --wrap=_Znwj/_Znaj
  // shims this component enables (CMakeLists.txt: CROSSPOINT_NEW_TRACE).
  const std::size_t requested = newtrace::take();
  fault::noteCppFailure("operator new failed (bad_alloc)",
                        requested > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(requested));
  {
    // Packed 16 bits of KB each, the same encoding CrashActivity decodes for
    // `new=<bytes>B heap=<free>K/<largest>K`.
    const uint32_t freeKb = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >> 10);
    const uint32_t largestKb = static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >> 10);
    fault::raise(fault::Code::HeapAtAllocFailure,
                 (freeKb > 0xFFFFu ? 0xFFFFu : freeKb) | ((largestKb > 0xFFFFu ? 0xFFFFu : largestKb) << 16));
  }
  // Returning would loop: operator new() expects the handler to fix the heap or die.
  abort();
}

}  // namespace

void begin() {}

void installCppFailureHandlers() {
  static bool installed = false;
  if (installed) return;
  installed = true;
  std::set_terminate(portTerminateHandler);
  std::set_new_handler(portNewHandler);
  // A panic/watchdog/brown-out boot keeps the fault ring (the shared CrashActivity
  // prints it); a deliberate reset discards the previous session's trail.
  fault::onBoot(isRebootDeliberate());
}
void restart() { esp_restart(); }

namespace {

// Short ASCII names, never translated: this file is read by a tool, not a reader.
const char* resetReasonName(const esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int-wdt";
    case ESP_RST_TASK_WDT: return "task-wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_DEEPSLEEP: return "deep-sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    case ESP_RST_USB: return "usb";
    case ESP_RST_JTAG: return "jtag";
    case ESP_RST_CPU_LOCKUP: return "cpu-lockup";
    default: return "unknown";
  }
}

// Writes the same facts Read Pico's writer emits (lib/hal/HalSystem.cpp:305): the
// reset reason, the live activity/stage stamps, whatever address evidence exists,
// the memory snapshot and the fault ring in both its compact and its readable
// form.
//
// This port has no panic/backtrace hook, so there is no task name, no pc/lr/sp and
// no stack window to write; the file says "<none>" for those instead of printing a
// plausible zero, because a fabricated address in a crash report is worse than an
// empty field. The reset reason plus the fault ring is what this target can prove
// about its own death.
//
// Called from the boot task (app_main) with the card already mounted. It writes SD
// only -- never the internal flash, so it needs no memory::guardInternalFlash -- and
// it must stay out of the panic path: a panic handler that touches the card can
// turn one death into a wedged device.
void writeCrashReportToSd() {
  HalFile file = Storage.open("/crash_report.txt", O_WRITE | O_CREAT | O_TRUNC);
  if (!file) {
    LOG_ERR("SYS", "Failed to open crash_report.txt for writing");
    return;
  }
  size_t written = 0;
  auto emit = [&](const char* text) {
    const size_t length = strlen(text);
    if (length == 0) return;
    const size_t did = file.write(reinterpret_cast<const uint8_t*>(text), length);
    written += did;
  };
  char line[256];
  const esp_reset_reason_t reason = esp_reset_reason();
  const CrashContext ctx = getCrashContext();

  emit("CPYOS crash report (Metalio E-INK4 Plus)\n");
#ifdef CROSSPOINT_VERSION
  snprintf(line, sizeof(line), "ver %s\n", CROSSPOINT_VERSION);
#else
  snprintf(line, sizeof(line), "ver unknown\n");
#endif
  emit(line);
  snprintf(line, sizeof(line), "reset %s (%d)\n", resetReasonName(reason), static_cast<int>(reason));
  emit(line);
  snprintf(line, sizeof(line), "activity=%s stage=%s\n", ctx.activity[0] != '\0' ? ctx.activity : "<none>",
           ctx.stage[0] != '\0' ? ctx.stage : "<none>");
  emit(line);
  emit("task=<none> pc=<none> lr=<none> sp=<none> frames=<none>\n");
  emit("note: this port installs no IDF panic hooks; reset reason and the fault ring are the record\n");
  if (ctx.exceptionName[0] != '\0') {
    snprintf(line, sizeof(line), "throw=%s\n", ctx.exceptionName);
    emit(line);
  }
  snprintf(line, sizeof(line), "mem free=%u largest=%u psram=%u uptime=%ums\n",
           static_cast<unsigned>(ctx.heapFree), static_cast<unsigned>(ctx.heapLargest),
           static_cast<unsigned>(ctx.psramFree), static_cast<unsigned>(ctx.uptimeMs));
  emit(line);

  const CrashHistory history = getCrashHistory();
  snprintf(line, sizeof(line), "history streak=%u records=%u\n", static_cast<unsigned>(history.streak),
           static_cast<unsigned>(history.count));
  emit(line);
  fault::Slot slots[fault::kCapacity];
  const uint8_t recorded = fault::copy(slots, fault::kCapacity);
  if (recorded == 0) {
    emit("faults: none recorded\n");
  } else {
    char codes[fault::kLineCapacity];
    fault::formatLine(codes, sizeof(codes), fault::kCapacity, nullptr);
    snprintf(line, sizeof(line), "faults: %s\n", codes);
    emit(line);
    for (uint8_t i = 0; i < recorded; ++i) {
      char detail[160];
      fault::formatDetail(detail, sizeof(detail), slots[i]);
      snprintf(line, sizeof(line), "  %s\n", detail);
      emit(line);
    }
  }
  if (fault::assertLocation()[0] != '\0') {
    snprintf(line, sizeof(line), "assert at %s\n", fault::assertLocation());
    emit(line);
  }
  if (written == 0) LOG_ERR("SYS", "crash_report.txt received no bytes");
}

}  // namespace

void checkPanic() {
  // Read Pico calls its equivalent from setup(); the port calls this from its boot
  // path once the card has answered (main/shell_demo.cpp). Only a boot the device
  // did not ask for has something to report, which is the same rule the shared
  // writer uses.
  if (!isRebootFromPanic() && !isRebootUnexplained()) return;
  writeCrashReportToSd();
}

void clearPanic() {}

std::string getPanicInfo(bool /*full*/) { return {}; }
size_t getPanicMessage(char* out, size_t capacity) {
  if (out != nullptr && capacity > 0) out[0] = '\0';
  return 0;
}

// --- crash context, as far as this port can take it -------------------------------------
// The shared build keeps its panic record in RTC_NOINIT and hooks
// panic_abort/panic_print_backtrace through the linker wrappers in
// lib/hal/HalSystem.cpp, which this port does not use. The five entry points
// below exist because the shared main.cpp, ActivityManager.cpp and
// CrashActivity.cpp call them unconditionally; without them the port would fail
// to link, which is a build error, not a missing feature.
//
// They are filled only with what this port can actually observe:
//   * activity/stage and the heap snapshot are kept in RTC memory, so a watchdog
//     or brown-out reset still names the screen that was live;
//   * getCrashHistory() reads the shared fault ring (abnormalBootStreak() for the
//     streak), so a repeat report says "the same fault again";
//   * checkPanic() writes /crash_report.txt on the next boot from the reset reason
//     and that ring (see writeCrashReportToSd above).
// There is still no panic/backtrace hook, so task name, pc/lr/sp and the stack
// window stay empty -- an empty field is the truth; a default-filled one would put
// invented evidence on a screen whose whole purpose is to be believed. That work
// is open, not done here.
// Activity/stage are kept in RTC memory so the crash screen can name what was on
// screen when the device died; the shared HalSystem does the same, but this port
// owns its own copy because it does not link that file.
namespace {
RTC_NOINIT_ATTR char gActivity[24];
RTC_NOINIT_ATTR char gStage[16];
RTC_NOINIT_ATTR uint32_t gHeapFree;
RTC_NOINIT_ATTR uint32_t gHeapLargest;
RTC_NOINIT_ATTR uint32_t gPsramFree;
RTC_NOINIT_ATTR uint32_t gUptimeMs;
RTC_NOINIT_ATTR uint32_t gContextMagic;
constexpr uint32_t kContextMagic = 0x504C4358;  // 'PLCX'
}  // namespace

void noteActivityStage(const char* activityName, const char* stage) {
  if (activityName != nullptr) snprintf(gActivity, sizeof(gActivity), "%s", activityName);
  if (stage != nullptr) snprintf(gStage, sizeof(gStage), "%s", stage);
  gContextMagic = kContextMagic;
}

void snapshotCrashAmbience() {
  gHeapFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  gHeapLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  gPsramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  gUptimeMs = static_cast<uint32_t>(millis());
  if (gContextMagic != kContextMagic) gContextMagic = kContextMagic;
}

CrashContext getCrashContext() {
  CrashContext ctx;
  if (gContextMagic == kContextMagic) {
    ctx.activity = gActivity;
    ctx.stage = gStage;
    ctx.heapFree = gHeapFree;
    ctx.heapLargest = gHeapLargest;
    ctx.psramFree = gPsramFree;
    ctx.uptimeMs = gUptimeMs;
  }
  // The type name is written only when a C++ failure actually happened, so
  // `throw=` on the crash screen still means "there was an exception".
  ctx.exceptionName = gExceptionName;
  return ctx;
}

CrashHistory getCrashHistory() {
  // One ring, not two: the fault slots in lib/Diagnostics/FaultLog are the same
  // ones the flash guard, the callback guard, the scan watchdog and the C++
  // handlers record into, and that ring is what survives the reboot.
  //
  // This port installs no IDF panic hook, so nothing captures an instruction
  // address. `pc[]` therefore carries the recorded fault CODE and `uptimeMs[]`
  // the slot's last occurrence, which makes `repeats()` answer "the same fault
  // again" -- the repeat question a Plus photograph can actually answer. The crash
  // screen only prints `crash#N (same as last|new address)` and this port's
  // crash_report.txt prints the codes by tag, so no reader is ever asked to decode
  // a fault code as an address.
  CrashHistory out;
  out.streak = fault::abnormalBootStreak();
  fault::Slot slots[fault::kCapacity];
  const uint8_t recorded = fault::copy(slots, fault::kCapacity);
  out.count = recorded < CrashHistory::kDepth ? recorded : CrashHistory::kDepth;
  for (uint8_t i = 0; i < out.count; ++i) {
    out.pc[i] = slots[i].code;
    out.uptimeMs[i] = slots[i].lastSec * 1000u;
  }
  return out;
}

// Same set as the shared owner (lib/hal/HalSystem.cpp): a CPU lockup is a crash
// class, not a requested reset, and this port's crash screen is the only place it
// can be shown on.
bool isRebootFromPanic() {
  const esp_reset_reason_t reason = esp_reset_reason();
  return reason == ESP_RST_PANIC || reason == ESP_RST_CPU_LOCKUP;
}

bool isRebootUnexplained() {
    const esp_reset_reason_t reason = esp_reset_reason();
    return reason == ESP_RST_TASK_WDT || reason == ESP_RST_INT_WDT || reason == ESP_RST_WDT ||
           reason == ESP_RST_BROWNOUT;
}

bool isRebootDeliberate() {
    switch (esp_reset_reason()) {
        case ESP_RST_USB:
        case ESP_RST_JTAG:
        case ESP_RST_SW:
        case ESP_RST_EXT:
        case ESP_RST_DEEPSLEEP:
            return true;
        default:
            return false;
    }
}

bool supportsUsbDownloadMode() { return true; }

bool rebootToUsbDownload() {
    REG_WRITE(LP_SYSTEM_REG_SYS_CTRL_REG,
              REG_READ(LP_SYSTEM_REG_SYS_CTRL_REG) | LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT);
    esp_restart();
    return false;
}

const char* getDeviceModel() { return "Metalio E-INK4 Plus"; }

const char* getChipModel() {
    esp_chip_info_t info{};
    esp_chip_info(&info);
    switch (info.model) {
        case CHIP_ESP32S3: return "ESP32-S3";
        case CHIP_ESP32C3: return "ESP32-C3";
        default: return "ESP32-S31";
    }
}

bool getDeviceId(DeviceId& out) {
    out.fill(0);
    return esp_read_mac(out.data(), ESP_MAC_WIFI_STA) == ESP_OK;
}

bool getWifiStationMac(DeviceId& out) { return getDeviceId(out); }

bool getChipTemperatureCelsius(float& /*out*/) {
    // No temperature sensor is wired on the Plus BSP.
    return false;
}

uint64_t getUptimeSeconds() {
    return static_cast<uint64_t>(esp_timer_get_time() / 1000000LL);
}

HeapInfo getHeapInfo() {
    HeapInfo info{};
    info.freeBytes = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_8BIT));
    info.totalBytes = static_cast<uint32_t>(heap_caps_get_total_size(MALLOC_CAP_8BIT));
    info.largestFreeBlockBytes = static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    info.freePsramBytes = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    info.totalPsramBytes = static_cast<uint32_t>(heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
    return info;
}

}  // namespace HalSystem
