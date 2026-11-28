// Host regression for the layout working-set policy (lib/Memory/LayoutMemory.h).
//
// What this pins, without a device:
//   * the whole-paragraph layout state goes through the layout pool (a backend
//     installed here sees every byte), so "PSRAM first" is a property of the
//     code path, not of a build flag being remembered at each allocation;
//   * the parser's soft-flush window is really disabled when
//     CROSSPOINT_LAYOUT_UNBOUNDED is defined: a long single paragraph holds a
//     much larger working set and breaks at different words, while a short
//     chapter is byte-for-byte identical to the bounded build;
//   * a refused layout pool still produces a readable failure (append/layout
//     return false) instead of aborting;
//   * two runs of the same input are deterministic.
//
// The runner compiles this file three times: bounded (production no-PSRAM
// shape), unbounded (production PSRAM shape) and a mutant that restores the
// 750-word window inside the unbounded build. The mutant must reproduce the
// bounded result, which is what proves the long-paragraph difference comes from
// the threshold and not from allocator noise.

#include <Epub/Page.h>
#include <Epub/WordStore.h>
#include <Epub/blocks/TextBlock.h>
#include <Epub/parsers/ChapterHtmlSlimParser.h>
#include <LayoutMemory.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "GfxRenderer.h"

namespace {

int g_failures = 0;

void check(const bool condition, const char* what) {
  if (condition) return;
  std::fprintf(stderr, "FAIL: %s\n", what);
  ++g_failures;
}

// --- tracking allocator backend ------------------------------------------------

struct Tracker {
  std::map<void*, size_t> live;
  size_t current = 0;
  size_t peak = 0;
  size_t total = 0;
};

Tracker g_tracker;

void* trackAlloc(const size_t bytes) {
  void* p = std::malloc(bytes);
  if (p == nullptr) return nullptr;
  g_tracker.live[p] = bytes;
  g_tracker.current += bytes;
  g_tracker.total += bytes;
  if (g_tracker.current > g_tracker.peak) g_tracker.peak = g_tracker.current;
  return p;
}

void trackFree(void* p) {
  if (p == nullptr) return;
  const auto it = g_tracker.live.find(p);
  if (it != g_tracker.live.end()) {
    g_tracker.current -= it->second;
    g_tracker.live.erase(it);
  }
  std::free(p);
}

void* refuseAlloc(const size_t) { return nullptr; }
void refuseFree(void*) {}

const layout_mem::Backend kTrackerBackend{trackAlloc, trackFree};
const layout_mem::Backend kRefusingBackend{refuseAlloc, refuseFree};

void resetTracker() {
  g_tracker = Tracker{};
  layout_mem::resetStats();
}

// --- fixture -------------------------------------------------------------------

struct BuildResult {
  std::vector<std::vector<std::string>> linesByPage;
  uint64_t digest = 0;
  size_t lineCount = 0;
  size_t peakBytes = 0;
};

uint64_t fnv1a(uint64_t h, const char* data, const size_t len) {
  for (size_t i = 0; i < len; ++i) {
    h ^= static_cast<unsigned char>(data[i]);
    h *= 1099511628211ull;
  }
  return h;
}

uint64_t digestLines(const std::vector<std::vector<std::string>>& pages) {
  uint64_t h = 14695981039346656037ull;
  for (const auto& page : pages) {
    h = fnv1a(h, "P", 1);
    for (const auto& line : page) {
      h = fnv1a(h, line.data(), line.size());
      h = fnv1a(h, "L", 1);
    }
  }
  return h;
}

struct Fixture {
  std::string dir;
  std::string htmlPath;
  GfxRenderer renderer;
  CssParser css{"/tmp"};
  std::vector<std::unique_ptr<Page>> pages;

  static constexpr int kLineHeight = 16;
  static constexpr int kPageHeight = 5 * kLineHeight;
  static constexpr int kPageWidth = 480;
  static constexpr int kSectionFontId = 7;

  bool build(const std::string& html) {
    pages.clear();
    std::error_code ec;
    dir = std::filesystem::temp_directory_path(ec) / "layout_memory_test";
    std::filesystem::create_directories(dir, ec);
    htmlPath = dir + "/chapter.xhtml";
    {
      std::ofstream out(htmlPath, std::ios::binary);
      out << html;
    }
    ChapterHtmlSlimParser parser(
        nullptr, htmlPath, renderer, kSectionFontId, /*lineCompression=*/1.0f, /*extraParagraphSpacing=*/0,
        /*firstLineIndent=*/0, /*firstLineIndentPx=*/0,
        /*paragraphAlignment=*/static_cast<uint8_t>(CssTextAlign::Justify),
        /*verticalBottomAlign=*/false, kPageWidth, kPageHeight, /*hyphenation=*/false, /*focusReading=*/false,
        [this](std::unique_ptr<Page> page, uint16_t, uint16_t, uint32_t) { pages.push_back(std::move(page)); },
        /*embeddedStyle=*/false, /*contentBase=*/"", /*imageBasePath=*/"", /*imageRendering=*/0, {}, nullptr, &css,
        /*collectTouchLinks=*/true, /*blockFonts=*/nullptr);
    return parser.parseAndBuildPages();
  }

  [[nodiscard]] std::vector<std::vector<std::string>> lineTexts() const {
    std::vector<std::vector<std::string>> out;
    for (const auto& page : pages) {
      std::vector<std::string> lines;
      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto* line = static_cast<const PageLine*>(element.get());
        const auto& words = *line->getBlock();
        std::string text;
        for (uint16_t i = 0; i < words.wordCount(); ++i) {
          if (i > 0) text += ' ';
          text += words.wordText(i);
        }
        lines.push_back(text);
      }
      out.push_back(std::move(lines));
    }
    return out;
  }
};

std::string shortChapterHtml() {
  std::string html = "<html><body>";
  for (int p = 0; p < 12; ++p) {
    html += "<p>";
    for (int w = 0; w < 20; ++w) {
      if (w != 0) html += ' ';
      html += "s" + std::to_string(p) + "_" + std::to_string(w);
    }
    html += "</p>";
  }
  html += "</body></html>";
  return html;
}

// Deterministic, deliberately ragged tokens: a uniform word width makes the
// global DP and the windowed DP agree by construction, which would hide the very
// boundary this test exists to observe.
std::vector<std::string> longTokens(const size_t wordCount) {
  std::vector<std::string> tokens;
  tokens.reserve(wordCount);
  uint32_t state = 12345u;
  for (size_t i = 0; i < wordCount; ++i) {
    state = state * 1664525u + 1013904223u;
    const size_t len = 1 + ((state >> 16) % 12);
    tokens.push_back(std::string(len, static_cast<char>('a' + (i % 26))) + std::to_string(i));
  }
  return tokens;
}

std::string longParagraphHtml(const std::vector<std::string>& tokens) {
  std::string html = "<html><body><p>";
  for (size_t w = 0; w < tokens.size(); ++w) {
    if (w != 0) html += ' ';
    html += tokens[w];
  }
  html += "</p></body></html>";
  return html;
}

BuildResult runBuild(const std::string& html) {
  Fixture fixture;
  resetTracker();
  layout_mem::setBackendForTest(&kTrackerBackend);
  const bool ok = fixture.build(html);
  BuildResult result;
  check(ok, "parser build failed");
  result.linesByPage = fixture.lineTexts();
  result.digest = digestLines(result.linesByPage);
  result.peakBytes = g_tracker.peak;
  for (const auto& page : result.linesByPage) result.lineCount += page.size();
  layout_mem::setBackendForTest(nullptr);
  return result;
}

// Words must survive layout exactly once each, in order, and no line may exceed
// the viewport. These are the two properties a broken streaming/window change
// would violate first.
void checkLongParagraph(const BuildResult& result, const std::vector<std::string>& expected) {
  std::vector<std::string> words;
  for (const auto& page : result.linesByPage) {
    for (const auto& line : page) {
      size_t start = 0;
      while (start < line.size()) {
        const size_t space = line.find(' ', start);
        const size_t end = space == std::string::npos ? line.size() : space;
        if (end > start) words.push_back(line.substr(start, end - start));
        if (space == std::string::npos) break;
        start = space + 1;
      }
    }
  }
  check(words.size() == expected.size(), "long paragraph lost or duplicated words");
  if (words.size() == expected.size()) {
    for (size_t i = 0; i < words.size(); ++i) {
      if (words[i] != expected[i]) {
        check(false, "long paragraph word order changed");
        break;
      }
    }
  }
  for (const auto& page : result.linesByPage) {
    for (const auto& line : page) {
      int width = 0;
      for (const char c : line) width += c == ' ' ? 4 : 8;
      // 480 px viewport, plus the half-em kinsoku hanging allowance (4 px) and
      // a little slack for the stub's integer metrics.
      if (width > 480 + 4 + 8) {
        check(false, "line wider than the viewport");
        return;
      }
    }
  }
}

void unitTests() {
  layout_mem::setBackendForTest(&kRefusingBackend);
  layout_mem::resetStats();
  check(layout_mem::allocate(64) == nullptr, "refusing backend must refuse");
  check(layout_mem::stats().refusals == 1, "refusal must be counted");
  layout_mem::setBackendForTest(nullptr);

  resetTracker();
  layout_mem::setBackendForTest(&kTrackerBackend);
  void* p = layout_mem::allocate(1024);
  check(p != nullptr, "tracking backend must allocate");
  check(g_tracker.peak == 1024, "peak must see the live block");
  layout_mem::deallocate(p);
  check(g_tracker.current == 0, "deallocate must release the live block");
  layout_mem::setBackendForTest(nullptr);

  resetTracker();
  layout_mem::setBackendForTest(&kRefusingBackend);
  {
    WordStore store;
    WordStore::StoredWord word;
    check(!store.append("x", 1, word), "WordStore must report a refused chunk");
  }
  layout_mem::setBackendForTest(nullptr);
}

}  // namespace

int main() {
  unitTests();

  const auto shortHtml = shortChapterHtml();
  const auto shortBuild = runBuild(shortHtml);
  check(shortBuild.lineCount > 0, "short chapter produced no lines");
  for (const auto& page : shortBuild.linesByPage) {
    for (const auto& line : page) {
      int width = 0;
      for (const char c : line) width += c == ' ' ? 4 : 8;
      if (width > 480 + 4 + 8) {
        check(false, "short line wider than the viewport");
        return 1;
      }
    }
  }

  constexpr size_t kLongWords = 5000;
  const auto tokens = longTokens(kLongWords);
  const auto longHtml = longParagraphHtml(tokens);
  const auto longA = runBuild(longHtml);
  const auto longB = runBuild(longHtml);
  checkLongParagraph(longA, tokens);
  check(longA.digest == longB.digest, "layout is not deterministic");
  check(longA.peakBytes > 0, "long paragraph allocated nothing through the layout pool");

#ifdef CROSSPOINT_LAYOUT_UNBOUNDED
  constexpr const char* kMode = "unbounded";
#else
  // No define: the parser's threshold follows the runtime pool probe. On this
  // host that is false (no caps header); the "runtime" build adds a caps stub
  // that reports PSRAM, which is the e4plus shape.
  const char* kMode = layout_mem::psramPoolAvailable() ? "runtime" : "bounded";
#endif

  check(std::strcmp(kMode, "bounded") != 0 || !layout_mem::unboundedLayoutEnabled(),
        "bounded build must report the threshold enabled");
  std::printf(
      "MODE=%s UNIT=%s SHORT=%016llx SHORT_PEAK=%zu LONG=%016llx LONG_PEAK=%zu LONG_LINES=%zu LONG_WORDS=%zu\n", kMode,
      g_failures == 0 ? "ok" : "fail", static_cast<unsigned long long>(shortBuild.digest), shortBuild.peakBytes,
      static_cast<unsigned long long>(longA.digest), longA.peakBytes, longA.lineCount, kLongWords);
  return g_failures == 0 ? 0 : 1;
}