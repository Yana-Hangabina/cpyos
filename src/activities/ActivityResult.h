#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include "booksource/BookSource.h"

struct WifiResult {
  bool connected = false;
  std::string ssid;
  std::string ip;
  // A failure is not a cancellation: callers that drive a job off this result
  // used to treat both as "user backed out" and returned to Home in silence,
  // which is the 0.8.4 "re-cache silently goes home" report. `failure` names why
  // so the caller can say it; `failure` is meaningless unless `failed`.
  bool failed = false;
  int failure = 0;  // StrId, stored as int so this header stays I18n-free
};

struct KeyboardResult {
  std::string text;
};

struct MenuResult {
  int action = -1;
  uint8_t orientation = 0;
  uint8_t pageTurnRate = 0;
};

struct ChapterResult {
  int spineIndex = 0;
  std::string anchor;
};

struct PercentResult {
  int percent = 0;
};

struct IntervalResult {
  int32_t value = 0;
};

struct ChapterRangeResult {
  uint32_t first = 0;
  uint32_t last = 0;
};

struct PageResult {
  uint32_t page = 0;
};

struct TxtOffsetResult {
  uint32_t sourceOffset = 0;
};

struct ProgressChangeResult {
  int spineIndex = 0;
  int page = 0;
  int totalPages = 0;
  std::string xpath;
  float percentage = 0.0f;
  bool hasSavedProgress = false;
  // Exact visible-codepoint offset within spineIndex, when the source (a bookmark) has one.
  // Preferred over xpath/percentage on resolution: it is immune to re-pagination.
  bool hasVisibleTextOffset = false;
  uint32_t visibleTextOffset = 0;
};

enum class NetworkMode;

struct NetworkModeResult {
  NetworkMode mode;
};

struct FootnoteResult {
  std::string href;
};

struct FilePathResult {
  std::string path;
};

// A format plugin converted `sourcePath` into `epubPath`. The file browser uses
// both to open the generated book and to keep one row per book.
struct ConvertedBookResult {
  std::string sourcePath;
  std::string epubPath;
};

// The plugin manager installed the converter that claims `extension`; the
// caller can retry the file it was trying to open.
struct PluginInstallResult {
  std::string id;
  std::string extension;
};

// A converter wrote bytes that are not a usable EPUB. `reason` is a short,
// already user-facing explanation (never file contents or a full path).
struct ConversionFailureResult {
  std::string sourcePath;
  std::string reason;
};

// Word picked inside a definition by DictionaryWordSelectActivity's
// select-only mode. The dictionary viewer looks it up itself, so the nested
// lookup stays inside one activity and the back stack owns its history.
struct DictionarySelectionResult {
  std::string word;
};

// A phrase lookup ran out of candidates (upstream c201af43). The reader reopens
// the word picker at the same page so the user can choose a word by hand; the
// phrase screen has no page of its own to show a picker over.
struct DictionaryPickerRequest {};

// A book source's app returns booksource::AppResult when it finished a
// maintenance action on its own (see booksource/BookSource.h).

using ResultVariant = std::variant<std::monostate, WifiResult, KeyboardResult, MenuResult, ChapterResult, PercentResult,
                                   IntervalResult, ChapterRangeResult, PageResult, TxtOffsetResult,
                                   ProgressChangeResult, NetworkModeResult, FootnoteResult, FilePathResult,
                                   DictionarySelectionResult, DictionaryPickerRequest, booksource::AppResult,
                                   ConvertedBookResult, PluginInstallResult, ConversionFailureResult>;

struct ActivityResult {
  bool isCancelled = false;
  ResultVariant data;

  explicit ActivityResult() = default;

  template <typename ResultType>
    requires std::is_constructible_v<ResultVariant, ResultType&&>
  // cppcheck-suppress noExplicitConstructor
  ActivityResult(ResultType&& result) : data{std::forward<ResultType>(result)} {}
};

using ActivityResultHandler = std::function<void(const ActivityResult&)>;
