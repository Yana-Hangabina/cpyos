#include "PluginHost.h"
#include <FaultLog.h>

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <esp_elf.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>

#include "GfxRenderer.h"
#include "HalDisplay.h"
#include "HalStorage.h"
#include "I18n.h"
#include "Logging.h"
#include "activities/RenderLock.h"
#include "fontIds.h"
#include "plugins/ConvertedBooks.h"
#include "plugins/EpubValidation.h"

extern GfxRenderer renderer;

namespace {

#if defined(__XTENSA__)
// The plugin body is in PSRAM; on Read Pico the internal heap is already
// fragmented by Wi-Fi/fonts, so the loader task stack lives in PSRAM too
// (the task never writes internal flash; only SD/renderer are touched).
constexpr uint32_t kPluginTaskStackBytes = 32 * 1024;
#else
// ESP32-S31: keep the stack in internal RAM. A PSRAM stack here asserts inside
// the ELF loader/services path before the plugin draws its first frame. 24 KB
// is enough because converters keep their multi-KB working sets on the heap.
constexpr uint32_t kPluginTaskStackBytes = 24576;
#endif
constexpr UBaseType_t kPluginTaskPriority = 5;
constexpr size_t kEventQueueDepth = 16;
constexpr uint32_t kStopTimeoutMs = 4000;
constexpr size_t kPluginAllocBudget = 6u * 1024u * 1024u;
constexpr size_t kAllocHeaderBytes = 16;
struct AllocHeader {
  uint32_t magic;
  uint32_t size;
};
constexpr uint32_t kAllocMagic = 0x504C5547;  // 'PLUG'


portMUX_TYPE s_eventMux = portMUX_INITIALIZER_UNLOCKED;
CpyosPluginEvent s_events[kEventQueueDepth];
size_t s_eventHead = 0;
size_t s_eventCount = 0;

void resetEvents() {
  taskENTER_CRITICAL(&s_eventMux);
  s_eventHead = 0;
  s_eventCount = 0;
  taskEXIT_CRITICAL(&s_eventMux);
}

const char* apiText(const int32_t id) {
  switch (id) {
    case CPYOS_TEXT_TITLE_2048: return I18N.get(StrId::STR_2048_TITLE);
    case CPYOS_TEXT_TITLE_SOKOBAN: return I18N.get(StrId::STR_SOKOBAN_TITLE);
    case CPYOS_TEXT_TITLE_GOMOKU: return I18N.get(StrId::STR_GOMOKU_TITLE);
    case CPYOS_TEXT_TITLE_MINESWEEPER: return I18N.get(StrId::STR_MINESWEEPER_TITLE);
    case CPYOS_TEXT_TITLE_SUDOKU: return I18N.get(StrId::STR_SUDOKU_TITLE);
    case CPYOS_TEXT_TITLE_CHINESE_CHESS: return I18N.get(StrId::STR_CHINESE_CHESS_TITLE);
    case CPYOS_TEXT_SCORE: return I18N.get(StrId::STR_2048_SCORE);
    case CPYOS_TEXT_GAME_OVER: return I18N.get(StrId::STR_2048_GAME_OVER);
    case CPYOS_TEXT_RESTART_HINT: return I18N.get(StrId::STR_2048_HINT_RESTART);
    case CPYOS_TEXT_NEW_GAME: return I18N.get(StrId::STR_GAME_NEW_GAME);
    case CPYOS_TEXT_RESTART: return I18N.get(StrId::STR_MINESWEEPER_RESTART);
    case CPYOS_TEXT_MOVES: return I18N.get(StrId::STR_SOKOBAN_MOVES);
    case CPYOS_TEXT_LEVEL: return I18N.get(StrId::STR_SOKOBAN_LEVEL);
    case CPYOS_TEXT_BLACK: return I18N.get(StrId::STR_GOMOKU_BLACK);
    case CPYOS_TEXT_WHITE: return I18N.get(StrId::STR_GOMOKU_WHITE);
    case CPYOS_TEXT_RED: return I18N.get(StrId::STR_CHINESE_CHESS_RED);
    case CPYOS_TEXT_BLACK_WINS: return I18N.get(StrId::STR_GOMOKU_BLACK_WINS);
    case CPYOS_TEXT_WHITE_WINS: return I18N.get(StrId::STR_GOMOKU_WHITE_WINS);
    case CPYOS_TEXT_RED_WINS: return I18N.get(StrId::STR_CHINESE_CHESS_RED_WINS);
    case CPYOS_TEXT_CLEARED: return I18N.get(StrId::STR_MINESWEEPER_CLEARED);
    case CPYOS_TEXT_BOOM: return I18N.get(StrId::STR_MINESWEEPER_BOOM);
    case CPYOS_TEXT_SOLVED: return I18N.get(StrId::STR_SUDOKU_SOLVED);
    case CPYOS_TEXT_DIG: return I18N.get(StrId::STR_MINESWEEPER_MODE_DIG);
    case CPYOS_TEXT_PLACE: return I18N.get(StrId::STR_GOMOKU_PLACE);
    case CPYOS_TEXT_MOVE: return I18N.get(StrId::STR_CHINESE_CHESS_MOVE);
    case CPYOS_TEXT_SELECT: return I18N.get(StrId::STR_CHINESE_CHESS_SELECT);
    case CPYOS_TEXT_WIN_HINT: return I18N.get(StrId::STR_SOKOBAN_WIN_HINT);
    case CPYOS_TEXT_HINT_MOVE: return I18N.get(StrId::STR_PIXEL_SWITCH_INTRO_MOVE);
    case CPYOS_TEXT_WIN: return I18N.get(StrId::STR_SOKOBAN_WIN);
    case CPYOS_TEXT_CONVERTING: return I18N.get(StrId::STR_INDEXING);
    case CPYOS_TEXT_CONVERTING_HINT: return I18N.get(StrId::STR_BACK);
    case CPYOS_TEXT_CONVERT_FAILED: return I18N.get(StrId::STR_FILE_OPERATION_FAILED);
    case CPYOS_TEXT_UNSUPPORTED_FILE: return I18N.get(StrId::STR_UNSUPPORTED_RESOURCE);
    case CPYOS_TEXT_CANCELLED: return I18N.get(StrId::STR_CANCEL);
    default: return "";
  }
}

int fontIdFor(const int32_t font) {
  switch (font) {
    case CPYOS_FONT_SMALL:
      return UI_10_FONT_ID;
    case CPYOS_FONT_MEDIUM:
      return UI_12_FONT_ID;
    case CPYOS_FONT_LARGE:
      return NOTOSANS_18_FONT_ID;
    case CPYOS_FONT_TITLE:
      return NOTOSERIF_TITLE_FONT_ID;
    default:
      return UI_12_FONT_ID;
  }
}

struct PluginFile {
  HalFile file;
  size_t size = 0;
};

size_t pluginFileSize(void* ctx) { return static_cast<PluginFile*>(ctx)->size; }

int pluginFileRead(void* ctx, size_t off, void* buf, size_t len) {
  auto* source = static_cast<PluginFile*>(ctx);
  if (!source->file.isOpen()) return -EIO;
  if (!source->file.seekSet(off)) return -EIO;
  const size_t got = source->file.read(buf, len);
  return got == len ? 0 : -EIO;
}

void pluginFileClose(void* ctx) {
  auto* source = static_cast<PluginFile*>(ctx);
  source->file.close();
}

// --- Conversion launch helpers ------------------------------------------------

constexpr uint32_t kMaxReadChunk = 64u * 1024u;
constexpr uint32_t kMaxWriteChunk = 64u * 1024u;
constexpr uint64_t kMaxOutputBytes = 512ull * 1024ull * 1024ull;
constexpr char kTempPrefix[] = ".cpyos-convert-";

std::string directoryOf(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) return "/";
  return slash == 0 ? "/" : path.substr(0, slash);
}

std::string baseNameOf(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string stemOf(const std::string& name) {
  const size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || dot == 0) return name;
  return name.substr(0, dot);
}

uint32_t fnv1a(const std::string& value) {
  uint32_t hash = 2166136261u;
  for (const unsigned char c : value) {
    hash ^= c;
    hash *= 16777619u;
  }
  return hash;
}

std::string hex32(uint32_t value) {
  char buffer[9] = {};
  snprintf(buffer, sizeof(buffer), "%08x", value);
  return buffer;
}

// Never overwrite an unrelated EPUB that happens to share the source stem.
// The converted-book registry lets the file browser reuse a registered output
// instead of reaching this path again.
std::string joinFsPath(const std::string& directory, const std::string& name) {
  return directory == "/" ? "/" + name : directory + "/" + name;
}

std::string pickOutputPath(const std::string& directory, const std::string& stem) {
  const std::string first = joinFsPath(directory, stem + ".epub");
  if (!Storage.exists(first.c_str())) return first;
  for (int n = 2; n <= 99; ++n) {
    const std::string candidate = joinFsPath(directory, stem + " (" + std::to_string(n) + ").epub");
    if (!Storage.exists(candidate.c_str())) return candidate;
  }
  return joinFsPath(directory, stem + " (" + hex32(fnv1a(first)) + ").epub");
}

}  // namespace

PluginHost& PluginHost::instance() {
  static PluginHost host;
  return host;
}

bool PluginHost::start(const native_plugins::PluginInfo& info, const PluginLaunchRequest& request) {
  if (state_.load(std::memory_order_acquire) == State::Running) return false;
  if (!info.error.empty()) {
    lastError_ = "package is not loadable";
    launchResult_ = PluginLaunchResult{};
    // The caller shows this instead of a generic notice, so an unusable package
    // says what is wrong with it rather than "invalid book".
    if (request.convert) launchResult_.failureReason = info.error;
    state_.store(State::Failed, std::memory_order_release);
    return false;
  }

  info_ = info;
  launch_ = request;
  launchResult_ = PluginLaunchResult{};
  pluginRc_.store(0, std::memory_order_release);
  exitRequested_.store(false, std::memory_order_release);
  lastError_ = "";
  pluginLog_.clear();
  allocatedBytes_ = 0;
  resetEvents();
  closeConversionFiles(false);
  source_.close();
  sourceSize_ = 0;
  sourceMtime_ = 0;
  sourceName_.clear();
  outputName_.clear();
  outputTempPath_.clear();
  outputFinalPath_.clear();
  outputBytes_ = 0;
  outputCommitted_ = false;
  outputAborted_ = false;
  capabilities_ = 0;

  api_ = CpyosPluginApi{};
  api_.struct_size = sizeof(CpyosPluginApi);
  api_.api_version = CPYOS_PLUGIN_API_VERSION;
  api_.width = renderer.getScreenWidth();
  api_.height = renderer.getScreenHeight();
  api_.log = &apiLog;
  api_.request_exit = &apiRequestExit;
  api_.exit_requested = &apiExitRequested;
  api_.now_ms = &apiNowMs;
  api_.delay_ms = &apiDelay;
  api_.poll_event = &apiPollEvent;
  api_.clear = &apiClear;
  api_.fill_rect = &apiFillRect;
  api_.draw_text = &apiDrawText;
  api_.text_width = &apiTextWidth;
  api_.present = &apiPresent;
  api_.alloc = &apiAlloc;
  api_.release = &apiRelease;
  api_.data_read = &apiDataRead;
  api_.data_write = &apiDataWrite;
  api_.text = &apiText;
  api_.capabilities = &apiCapabilities;
  api_.source_name = &apiSourceName;
  api_.source_size = &apiSourceSize;
  api_.source_read = &apiSourceRead;
  api_.output_name = &apiOutputName;
  api_.output_write = &apiOutputWrite;
  api_.output_finish = &apiOutputFinish;

  if (launch_.convert) {
    if (!prepareConversion(launch_.sourcePath)) {
      // prepareConversion() names the actual problem; a generic "cannot prepare
      // conversion" would put the user back at "invalid book".
      launchResult_.failureReason = lastError_;
      state_.store(State::Failed, std::memory_order_release);
      return false;
    }
    capabilities_ = CPYOS_CAP_CONVERT_SOURCE | CPYOS_CAP_CONVERT_OUTPUT;
  }

  state_.store(State::Running, std::memory_order_release);
  BaseType_t created = pdFAIL;
#if defined(__XTENSA__) && defined(BOARD_HAS_PSRAM)
  created = xTaskCreatePinnedToCoreWithCaps(taskTrampoline, "native-plugin",
                                            kPluginTaskStackBytes / sizeof(StackType_t), this, kPluginTaskPriority,
                                            &task_, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  taskStackInPsram_ = created == pdPASS;
  if (created != pdPASS) {
    LOG_ERR("PLUG", "PSRAM plugin stack refused (%d); trying internal RAM", static_cast<int>(created));
    fault::raise(fault::Code::PluginStackFallback, static_cast<uint32_t>(kPluginTaskStackBytes));
    task_ = nullptr;
  }
#endif
  if (created != pdPASS) {
    taskStackInPsram_ = false;
    created = xTaskCreate(taskTrampoline, "native-plugin", kPluginTaskStackBytes / sizeof(StackType_t), this,
                          kPluginTaskPriority, &task_);
  }
  if (created != pdPASS) {
    // No task at all: the plugin cannot run, which a user cannot tell apart from
    // a plugin that was never installed unless it is recorded.
    fault::raise(fault::Code::WorkerCreateFailed, static_cast<uint32_t>(created));
    task_ = nullptr;
    lastError_ = "cannot create the plugin task";
    closeConversionFiles(false);
    source_.close();
    state_.store(State::Failed, std::memory_order_release);
    return false;
  }
  return true;
}

bool PluginHost::prepareConversion(const std::string& sourcePath) {
  if (sourcePath.empty()) {
    lastError_ = "no source file";
    return false;
  }
  source_ = Storage.open(sourcePath.c_str(), O_RDONLY);
  if (!source_.isOpen() || source_.isDirectory()) {
    source_.close();
    lastError_ = "source file is missing or unreadable";
    return false;
  }
  sourceSize_ = source_.fileSize();
  if (sourceSize_ == 0) {
    source_.close();
    lastError_ = "source file is empty";
    return false;
  }
  if (sourceSize_ > (1ull << 31)) {
    source_.close();
    lastError_ = "source file is too large";
    return false;
  }
  sourceMtime_ = source_.modificationTime();
  sourceName_ = baseNameOf(sourcePath);

  const std::string directory = directoryOf(sourcePath);
  const std::string stem = stemOf(sourceName_);
  if (stem.empty()) {
    source_.close();
    lastError_ = "source file has no usable name";
    return false;
  }
  std::string reused;
  if (converted_books::outputForSource(sourcePath, &reused) && !reused.empty()) {
    outputFinalPath_ = reused;
  } else {
    outputFinalPath_ = pickOutputPath(directory, stem);
  }
  outputName_ = baseNameOf(outputFinalPath_);
  outputTempPath_ = joinFsPath(directory, std::string(kTempPrefix) + hex32(fnv1a(sourcePath)) + ".part");
  Storage.remove(outputTempPath_.c_str());
  if (!Storage.openFileForWrite("PLUG", outputTempPath_.c_str(), output_)) {
    source_.close();
    outputTempPath_.clear();
    outputFinalPath_.clear();
    outputName_.clear();
    lastError_ = "cannot create the conversion temp file";
    return false;
  }
  outputBytes_ = 0;
  outputCommitted_ = false;
  outputAborted_ = false;
  LOG_INF("PLUG", "convert source=%s size=%llu -> %s", sourceName_.c_str(),
          static_cast<unsigned long long>(sourceSize_), outputName_.c_str());
  return true;
}

void PluginHost::closeConversionFiles(bool commit) {
  if (source_.isOpen()) source_.close();
  if (output_.isOpen()) output_.close();
  if (!outputTempPath_.empty() && !outputCommitted_ && !outputAborted_) {
    // Every path that does not commit must leave no partial file behind.
    Storage.remove(outputTempPath_.c_str());
    outputAborted_ = true;
  }
  (void)commit;
}

void PluginHost::abortUncommittedOutput() {
  if (output_.isOpen()) output_.close();
  if (!outputCommitted_ && !outputAborted_ && !outputTempPath_.empty()) {
    Storage.remove(outputTempPath_.c_str());
    outputAborted_ = true;
  }
}

void PluginHost::requestExit() { exitRequested_.store(true, std::memory_order_release); }

void PluginHost::stop() {
  requestExit();
  const uint32_t startMs = static_cast<uint32_t>(esp_timer_get_time() / 1000);
  while (state_.load(std::memory_order_acquire) == State::Running) {
    if (static_cast<uint32_t>(esp_timer_get_time() / 1000) - startMs > kStopTimeoutMs) break;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (state_.load(std::memory_order_acquire) == State::Running && task_ != nullptr) {
    // The plugin ignored the cooperative exit. Deleting its task is never safe:
    // while running it may hold the non-recursive render mutex (draw/present) or
    // the SD storage mutex, and vTaskDelete would leave that mutex taken forever
    // -- the UI then blocks with no crash record. A reset is the only recovery
    // that cannot wedge; the .running marker stays and reports this on boot.
    LOG_ERR("PLUG", "plugin did not stop in %u ms; restarting instead of deleting its task",
            static_cast<unsigned>(kStopTimeoutMs));
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
  }
  abortUncommittedOutput();
  if (source_.isOpen()) source_.close();
  task_ = nullptr;
  resetEvents();
}

void PluginHost::pushEvent(const CpyosPluginEvent& event) {
  taskENTER_CRITICAL(&s_eventMux);
  if (s_eventCount < kEventQueueDepth) {
    s_events[(s_eventHead + s_eventCount) % kEventQueueDepth] = event;
    ++s_eventCount;
  }
  taskEXIT_CRITICAL(&s_eventMux);
}

void PluginHost::taskTrampoline(void* arg) { static_cast<PluginHost*>(arg)->taskMain(); }

void PluginHost::fail(const char* message) {
  lastError_ = message;
  LOG_ERR("PLUG", "%s: %s", info_.id.c_str(), message);
  printf("plugin: %s failed: %s\n", info_.id.c_str(), message);
}

void PluginHost::taskMain() {
  const std::string marker = std::string(native_plugins::kPluginRoot) + "/" + info_.dirName + "/" +
                             native_plugins::kCrashMarkerName;
  Storage.writeFile(marker.c_str(), "running");

  printf("plugin: load %s (%u bytes)\n", info_.id.c_str(), static_cast<unsigned>(info_.elfSize));

  PluginFile file;
  file.file = Storage.open(info_.elfPath.c_str(), O_RDONLY);
  file.size = info_.elfSize;
  if (!file.file.isOpen()) {
    fail("cannot open plugin.elf");
    if (launch_.convert) launchResult_.failureReason = lastError_;
    Storage.remove(marker.c_str());
    state_.store(State::Failed, std::memory_order_release);
    if (taskStackInPsram_) vTaskDeleteWithCaps(nullptr); else vTaskDelete(nullptr);
    return;
  }
  const elf_source_t source = {pluginFileSize, pluginFileRead, pluginFileClose, &file};

  esp_elf_t elf{};
  const int initRc = esp_elf_init(&elf);
  int rc = initRc;
  if (rc == 0) {
    rc = esp_elf_relocate_source(&elf, &source);
  }
  if (rc != 0) {
    fail("ELF relocation failed");
    if (launch_.convert) launchResult_.failureReason = lastError_;
    printf("plugin: relocate rc=%d\n", rc);
    if (initRc == 0) esp_elf_deinit(&elf);
    file.file.close();
    Storage.remove(marker.c_str());
    state_.store(State::Failed, std::memory_order_release);
    if (taskStackInPsram_) vTaskDeleteWithCaps(nullptr); else vTaskDelete(nullptr);
    return;
  }

  char* argv[2] = {reinterpret_cast<char*>(&api_), const_cast<char*>(info_.id.c_str())};
  const int64_t runStart = esp_timer_get_time();
  const int pluginRc = esp_elf_request(&elf, 0, 2, argv);
  const int64_t runEnd = esp_timer_get_time();
  pluginRc_.store(pluginRc, std::memory_order_release);

  freeAllocations();
  esp_elf_deinit(&elf);
  file.file.close();

  launchResult_.pluginRc = pluginRc;
  launchResult_.converted = outputCommitted_;
  launchResult_.cancelled = exitRequested_.load(std::memory_order_acquire) && !outputCommitted_;
  launchResult_.outputPath = outputCommitted_ ? outputFinalPath_ : std::string();
  if (launch_.convert && !outputCommitted_ && launchResult_.failureReason.empty() && !launchResult_.cancelled) {
    // The plugin returned without a successful output_finish(1) and did not run
    // to a validation failure we already described. Say so: the caller cannot
    // otherwise tell this apart from a book the reader rejects. A converter's
    // own last log line is more specific than the generic sentence, and the ABI
    // has no other failure-text channel.
    if (lastError_[0] != '\0') {
      launchResult_.failureReason = lastError_;
    } else if (!pluginLog_.empty()) {
      launchResult_.failureReason = pluginLog_;
    } else {
      launchResult_.failureReason = "converter did not produce a book";
    }
  }
  abortUncommittedOutput();
  if (source_.isOpen()) source_.close();
  Storage.remove(marker.c_str());
  printf("plugin: %s finished rc=%d exec=%lldus\n", info_.id.c_str(), pluginRc,
         static_cast<long long>(runEnd - runStart));

  state_.store(State::Finished, std::memory_order_release);
  task_ = nullptr;
  if (taskStackInPsram_) vTaskDeleteWithCaps(nullptr); else vTaskDelete(nullptr);
}

void PluginHost::apiLog(const char* message) {
  PluginHost& host = instance();
  if (message != nullptr && message[0] != '\0') host.pluginLog_.assign(message);
  printf("plugin[%s]: %s\n", host.info_.id.c_str(), message == nullptr ? "(null)" : message);
}

void PluginHost::apiRequestExit() { instance().requestExit(); }

int32_t PluginHost::apiExitRequested() {
  return instance().exitRequested_.load(std::memory_order_acquire) ? 1 : 0;
}

uint32_t PluginHost::apiNowMs() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void PluginHost::apiDelay(uint32_t ms) {
  if (ms == 0) {
    vTaskDelay(1);
    return;
  }
  vTaskDelay(pdMS_TO_TICKS(ms));
}

int32_t PluginHost::apiPollEvent(CpyosPluginEvent* out) {
  if (out == nullptr) return 0;
  taskENTER_CRITICAL(&s_eventMux);
  const bool have = s_eventCount > 0;
  if (have) {
    *out = s_events[s_eventHead];
    s_eventHead = (s_eventHead + 1) % kEventQueueDepth;
    --s_eventCount;
  }
  taskEXIT_CRITICAL(&s_eventMux);
  return have ? 1 : 0;
}

void PluginHost::apiClear(int32_t black) {
  RenderLock lock;
  renderer.clearScreen(black ? 0x00 : 0xFF);
}

void PluginHost::apiFillRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t black) {
  RenderLock lock;
  renderer.fillRect(x, y, w, h, black != 0);
}

void PluginHost::apiDrawText(int32_t x, int32_t y, int32_t font, const char* text, int32_t black) {
  if (text == nullptr) return;
  RenderLock lock;
  renderer.drawText(fontIdFor(font), x, y, text, black != 0);
}

int32_t PluginHost::apiTextWidth(int32_t font, const char* text) {
  if (text == nullptr) return 0;
  RenderLock lock;
  return renderer.getTextWidth(fontIdFor(font), text);
}

void PluginHost::apiPresent() {
  RenderLock lock;
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

void* PluginHost::apiAlloc(uint32_t bytes) {
  PluginHost& host = instance();
  size_t slot = kMaxAllocations;
  for (size_t i = 0; i < kMaxAllocations; ++i) {
    if (host.allocations_[i] == nullptr) {
      slot = i;
      break;
    }
  }
  if (bytes == 0 || slot == kMaxAllocations || bytes > kPluginAllocBudget ||
      host.allocatedBytes_ > kPluginAllocBudget - bytes) {
    printf("plugin[%s]: allocation refused (%u bytes)\n", host.info_.id.c_str(), static_cast<unsigned>(bytes));
    return nullptr;
  }
  auto* raw = static_cast<uint8_t*>(
      heap_caps_malloc(bytes + kAllocHeaderBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (raw == nullptr) return nullptr;
  auto* header = reinterpret_cast<AllocHeader*>(raw);
  header->magic = kAllocMagic;
  header->size = bytes;
  host.allocatedBytes_ += bytes;
  host.allocations_[slot] = raw;
  return raw + kAllocHeaderBytes;
}

namespace {
bool safeDataName(const char* name) {
  if (name == nullptr || *name == '\0') return false;
  size_t length = 0;
  for (const char* p = name; *p != '\0'; ++p) {
    const char c = *p;
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                    c == '_' || c == '.';
    if (!ok || ++length > 48) return false;
  }
  return name[0] != '.';
}

std::string dataPath(const std::string& id, const char* name) {
  return std::string("/.crosspoint/plugin_data/") + id + "/" + name;
}
}  // namespace

void PluginHost::apiRelease(void* pointer) {
  if (pointer == nullptr) return;
  auto* raw = static_cast<uint8_t*>(pointer) - kAllocHeaderBytes;
  auto* header = reinterpret_cast<AllocHeader*>(raw);
  if (header->magic != kAllocMagic) return;
  PluginHost& host = instance();
  host.allocatedBytes_ -= header->size;
  for (size_t i = 0; i < kMaxAllocations; ++i) {
    if (host.allocations_[i] == raw) host.allocations_[i] = nullptr;
  }
  header->magic = 0;
  free(raw);
}

int32_t PluginHost::apiDataRead(const char* name, uint8_t* buffer, int32_t capacity) {
  if (!safeDataName(name) || buffer == nullptr || capacity <= 0) return -1;
  PluginHost& host = instance();
  const std::string path = dataPath(host.info_.id, name);
  HalFile file;
  if (!Storage.openFileForRead("PLUG", path.c_str(), file)) return -1;
  const size_t size = file.fileSize();
  if (size > static_cast<size_t>(capacity)) {
    file.close();
    return -1;
  }
  const int read = file.read(buffer, size);
  file.close();
  return read == static_cast<int>(size) ? static_cast<int32_t>(size) : -1;
}

int32_t PluginHost::apiDataWrite(const char* name, const uint8_t* data, int32_t length) {
  if (!safeDataName(name) || data == nullptr || length <= 0 || length > 64 * 1024) return -1;
  PluginHost& host = instance();
  const std::string dir = std::string("/.crosspoint/plugin_data/") + host.info_.id;
  Storage.ensureDirectoryExists("/.crosspoint");
  Storage.ensureDirectoryExists("/.crosspoint/plugin_data");
  Storage.ensureDirectoryExists(dir.c_str());
  HalFile file;
  if (!Storage.openFileForWrite("PLUG", dataPath(host.info_.id, name), file)) return -1;
  const size_t written = file.write(data, static_cast<size_t>(length));
  file.close();
  return written == static_cast<size_t>(length) ? 0 : -1;
}

uint32_t PluginHost::apiCapabilities() { return instance().capabilities_; }

const char* PluginHost::apiSourceName() { return instance().sourceName_.c_str(); }

uint64_t PluginHost::apiSourceSize() { return instance().sourceSize_; }

int32_t PluginHost::apiSourceRead(uint64_t offset, void* buffer, int32_t capacity) {
  PluginHost& host = instance();
  if ((host.capabilities_ & CPYOS_CAP_CONVERT_SOURCE) == 0) return CPYOS_PLUGIN_ERR_NOT_AVAILABLE;
  if (buffer == nullptr || capacity <= 0) return CPYOS_PLUGIN_ERR_ARG;
  if (capacity > static_cast<int32_t>(kMaxReadChunk)) return CPYOS_PLUGIN_ERR_RANGE;
  if (offset > host.sourceSize_) return CPYOS_PLUGIN_ERR_RANGE;
  if (offset == host.sourceSize_) return 0;
  if (!host.source_.isOpen()) return CPYOS_PLUGIN_ERR_IO;
  const uint64_t remaining = host.sourceSize_ - offset;
  const uint32_t count =
      static_cast<uint32_t>(remaining < static_cast<uint64_t>(capacity) ? remaining : static_cast<uint64_t>(capacity));
  if (!host.source_.seekSet(offset)) return CPYOS_PLUGIN_ERR_IO;
  const int read = host.source_.read(buffer, count);
  return read < 0 ? CPYOS_PLUGIN_ERR_IO : read;
}

const char* PluginHost::apiOutputName() { return instance().outputName_.c_str(); }

int32_t PluginHost::apiOutputWrite(const void* data, int32_t length) {
  PluginHost& host = instance();
  if ((host.capabilities_ & CPYOS_CAP_CONVERT_OUTPUT) == 0) return CPYOS_PLUGIN_ERR_NOT_AVAILABLE;
  if (data == nullptr || length <= 0 || length > static_cast<int32_t>(kMaxWriteChunk)) return CPYOS_PLUGIN_ERR_ARG;
  if (host.outputCommitted_ || host.outputAborted_ || !host.output_.isOpen()) return CPYOS_PLUGIN_ERR_ARG;
  if (host.outputBytes_ + static_cast<uint64_t>(length) > kMaxOutputBytes) return CPYOS_PLUGIN_ERR_NO_SPACE;
  const size_t written = host.output_.write(data, static_cast<size_t>(length));
  if (written != static_cast<size_t>(length)) return CPYOS_PLUGIN_ERR_IO;
  host.outputBytes_ += static_cast<uint64_t>(written);
  return CPYOS_PLUGIN_OK;
}

int32_t PluginHost::apiOutputFinish(int32_t commit) {
  PluginHost& host = instance();
  if ((host.capabilities_ & CPYOS_CAP_CONVERT_OUTPUT) == 0) return CPYOS_PLUGIN_ERR_NOT_AVAILABLE;
  if (host.outputCommitted_ || host.outputAborted_) return CPYOS_PLUGIN_ERR_ARG;
  if (host.output_.isOpen()) host.output_.close();

  // Every rejection path is the same shape: discard the temporary, remember why
  // in words the caller can show, and leave any previously committed EPUB
  // untouched.
  const auto reject = [&host](const std::string& reason, const int32_t code) {
    host.outputAborted_ = true;
    host.launchResult_.converted = false;
    host.launchResult_.cancelled = false;
    host.launchResult_.failureReason = reason;
    host.launchResult_.outputPath.clear();
    if (!host.outputTempPath_.empty()) Storage.remove(host.outputTempPath_.c_str());
    LOG_ERR("PLUG", "%s: conversion rejected: %s", host.info_.id.c_str(), reason.c_str());
    return code;
  };

  if (!commit) {
    host.outputAborted_ = true;
    if (!host.outputTempPath_.empty()) Storage.remove(host.outputTempPath_.c_str());
    host.launchResult_.cancelled = true;
    return CPYOS_PLUGIN_OK;
  }

  if (host.outputBytes_ == 0) return reject("converter wrote no output", CPYOS_PLUGIN_ERR_ARG);

  std::string reason;
  if (!epub_validation::validateEpubFile(host.outputTempPath_, reason)) {
    return reject(reason, CPYOS_PLUGIN_ERR_ARG);
  }

  if (!Storage.replaceFile(host.outputTempPath_.c_str(), host.outputFinalPath_.c_str())) {
    return reject("cannot commit converted book", CPYOS_PLUGIN_ERR_IO);
  }
  host.outputCommitted_ = true;
  host.launchResult_.converted = true;
  host.launchResult_.outputPath = host.outputFinalPath_;
  host.launchResult_.failureReason.clear();
  converted_books::record(host.launch_.sourcePath, host.outputFinalPath_, host.sourceSize_, host.sourceMtime_,
                          host.info_.id, host.info_.version, host.info_.elfSha);
  LOG_INF("PLUG", "converted %s -> %s (%llu bytes)", host.sourceName_.c_str(), host.outputName_.c_str(),
          static_cast<unsigned long long>(host.outputBytes_));
  return CPYOS_PLUGIN_OK;
}

void PluginHost::freeAllocations() {
  for (size_t i = 0; i < kMaxAllocations; ++i) {
    if (allocations_[i] != nullptr) {
      free(allocations_[i]);
      allocations_[i] = nullptr;
    }
  }
  allocatedBytes_ = 0;
}

#endif  // CROSSPOINT_PLUGIN_RUNTIME
