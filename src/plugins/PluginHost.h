#pragma once

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <cstdint>
#include <string>

#include <HalStorage.h>

#include "PluginManager.h"
#include "cpyos_plugin_api.h"

// A conversion launch is one selected source file in, one EPUB out. The host
// owns both paths: the plugin never receives a filesystem path and cannot
// touch any other file.
struct PluginLaunchRequest {
  std::string sourcePath;
  bool convert = false;
};

struct PluginLaunchResult {
  int32_t pluginRc = 0;
  bool converted = false;
  bool cancelled = false;
  std::string outputPath;
  // Short English explanation when the run produced no book for a reason worth
  // showing ("converter wrote no output", "package document has no spine
  // items"). Empty when the run simply succeeded or the user cancelled.
  std::string failureReason;
};

// Owns the single native-plugin execution slot: one ELF task at a time, a
// bounded input queue filled by the hosting activity, and a crash marker that
// survives a reboot so the next scan can say the previous run died.
class PluginHost {
 public:
  enum class State { Idle, Running, Finished, Failed };

  static PluginHost& instance();

  bool start(const native_plugins::PluginInfo& info) { return start(info, PluginLaunchRequest{}); }
  bool start(const native_plugins::PluginInfo& info, const PluginLaunchRequest& request);
  void requestExit();
  void stop();
  void pushEvent(const CpyosPluginEvent& event);

  State state() const { return state_.load(std::memory_order_acquire); }
  bool active() const { return state() == State::Running; }
  const char* lastError() const { return lastError_; }
  const native_plugins::PluginInfo& info() const { return info_; }
  const PluginLaunchResult& launchResult() const { return launchResult_; }

 private:
  PluginHost() = default;
  static void taskTrampoline(void* arg);
  void taskMain();
  void fail(const char* message);
  void freeAllocations();
  bool prepareConversion(const std::string& sourcePath);
  void closeConversionFiles(bool commit);
  void abortUncommittedOutput();

  static void apiLog(const char* message);
  static void apiRequestExit();
  static int32_t apiExitRequested();
  static uint32_t apiNowMs();
  static void apiDelay(uint32_t ms);
  static int32_t apiPollEvent(CpyosPluginEvent* out);
  static void apiClear(int32_t black);
  static void apiFillRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t black);
  static void apiDrawText(int32_t x, int32_t y, int32_t font, const char* text, int32_t black);
  static int32_t apiTextWidth(int32_t font, const char* text);
  static void apiPresent();
  static void* apiAlloc(uint32_t bytes);
  static void apiRelease(void* pointer);
  static int32_t apiDataRead(const char* name, uint8_t* buffer, int32_t capacity);
  static int32_t apiDataWrite(const char* name, const uint8_t* data, int32_t length);
  static uint32_t apiCapabilities();
  static const char* apiSourceName();
  static uint64_t apiSourceSize();
  static int32_t apiSourceRead(uint64_t offset, void* buffer, int32_t capacity);
  static const char* apiOutputName();
  static int32_t apiOutputWrite(const void* data, int32_t length);
  static int32_t apiOutputFinish(int32_t commit);

  native_plugins::PluginInfo info_{};
  CpyosPluginApi api_{};
  PluginLaunchRequest launch_{};
  PluginLaunchResult launchResult_{};
  size_t allocatedBytes_ = 0;
  static constexpr size_t kMaxAllocations = 512;
  void* allocations_[kMaxAllocations] = {};
  std::atomic<State> state_{State::Idle};
  std::atomic<bool> exitRequested_{false};
  std::atomic<int32_t> pluginRc_{0};
  TaskHandle_t task_ = nullptr;
  bool taskStackInPsram_ = false;
  const char* lastError_ = "";
  // Last api->log() line from the plugin task. The converter ABI has no
  // failure-text field, so this is what lets a plugin that stops without
  // committing explain itself ("FB2 is truncated: ...") instead of leaving the
  // user with the generic "converter did not produce a book".
  std::string pluginLog_;

  // Conversion I/O. Only the plugin task touches these while it runs.
  HalFile source_;
  uint64_t sourceSize_ = 0;
  uint32_t sourceMtime_ = 0;
  std::string sourceName_;
  std::string outputName_;
  std::string outputTempPath_;
  std::string outputFinalPath_;
  HalFile output_;
  uint64_t outputBytes_ = 0;
  bool outputCommitted_ = false;
  bool outputAborted_ = false;
  uint32_t capabilities_ = 0;
};

#endif  // CROSSPOINT_PLUGIN_RUNTIME
