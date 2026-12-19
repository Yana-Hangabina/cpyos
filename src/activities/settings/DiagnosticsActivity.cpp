#include "DiagnosticsActivity.h"

#include <Arduino.h>
#include <FaultLog.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <HalSystem.h>
#include <I18n.h>
#include <NetworkStartup.h>
#include <WiFi.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "BootTimings.h"
#include "CrossPointSettings.h"
#include "EmojiFont.h"
#include "SdCardFontSystem.h"
#include "SystemCoreFont.h"
#include "WifiCredentialStore.h"
#include "activities/network/WifiAttempt.h"
#include "components/UITheme.h"
#include "fontIds.h"
#if defined(CROSSPOINT_I18N_PACK)
#include <I18nPack.h>
#endif
#if defined(CROSSPOINT_SYSTEM_FONT_PACK) && CROSSPOINT_VECTOR_FONTS
#include <SystemFontPack.h>
#endif
#if defined(CROSSPOINT_PDF_XIP)
#include "pdf/PdfModuleRuntime.h"
#endif

namespace {

// The values below are ASCII on purpose: they are the language-neutral tags a
// photo can be read against (like `tier=3500`), and the embedded English i18n
// blob has no room for sentences about them (AGENTS 67.12).
constexpr uint32_t kInputGraceMs = 400;   // ignore the Confirm release that opened the page
constexpr uint32_t kIdleReturnMs = 30000;  // a page a user can forget must leave by itself

const char* failureName(const wifi_attempt::FailureKind kind) {
  switch (kind) {
    case wifi_attempt::FailureKind::NetworkNotFound: return "not-found";
    case wifi_attempt::FailureKind::Timeout: return "timeout";
    case wifi_attempt::FailureKind::Auth: return "auth";
    case wifi_attempt::FailureKind::Refused: return "refused";
    case wifi_attempt::FailureKind::General: break;
  }
  return "general";
}

// Draw a prefix of `text` that fits `maxWidth`, cutting on a UTF-8 boundary.
// The alternative is letting a long value run past the panel edge, and a
// photograph cut at the right margin loses exactly the value that mattered.
void drawClipped(GfxRenderer& renderer, const int fontId, const int x, const int y, const char* text,
                 const int maxWidth) {
  char clipped[DiagnosticsActivity::kLineChars];
  size_t used = 0;
  while (*text != '\0') {
    const auto lead = static_cast<unsigned char>(*text);
    size_t sequence = 1;
    if ((lead & 0xE0) == 0xC0) {
      sequence = 2;
    } else if ((lead & 0xF0) == 0xE0) {
      sequence = 3;
    } else if ((lead & 0xF8) == 0xF0) {
      sequence = 4;
    }
    if (used + sequence >= sizeof(clipped)) break;
    memcpy(clipped + used, text, sequence);
    clipped[used + sequence] = '\0';
    if (renderer.getTextWidth(fontId, clipped) > maxWidth) break;
    used += sequence;
    text += sequence;
  }
  clipped[used] = '\0';
  renderer.drawText(fontId, x, y, clipped);
}

}  // namespace

void DiagnosticsActivity::onEnter() {
  Activity::onEnter();
  // No work here: onEnter runs on the render task for pushed activities, and
  // the probes below read internal flash and the SD card. loop() collects them
  // from the UI task, so the first paint already has the values.
}

void DiagnosticsActivity::addf(const char* format, ...) {
  if (lineCount_ >= kMaxLines) return;
  char* out = lines_[lineCount_];
  va_list args;
  va_start(args, format);
  vsnprintf(out, kLineChars, format, args);
  va_end(args);
  ++lineCount_;
}

void DiagnosticsActivity::collect() {
  lineCount_ = 0;

  // --- build identity -----------------------------------------------------
  // Which image and which compile-time switches. 0.8.6's bench image differs
  // from the release image in ways that changed behaviour (serial bench hooks,
  // the memory ledger's wrappers), and a report that does not name the image
  // invites the wrong conclusion about what the user actually ran.
  addf("build %s", CROSSPOINT_VERSION);
  addf("dev %s", HalSystem::getDeviceModel());
  addf("chip %s", HalSystem::getChipModel());
  {
    char bench = '0';
    char ledger = '0';
    char plus = '0';
    char vfont = '0';
    char sfpack = '0';
    char ipack = '0';
#if defined(CROSSPOINT_SERIAL_BENCH)
    bench = '1';
#endif
#if defined(CROSSPOINT_MEMORY_LEDGER)
    ledger = '1';
#endif
#if defined(CROSSPOINT_PLUS_PORT) || defined(CPYOS_PLUS_BOARD_PROFILE)
    plus = '1';
#endif
#if CROSSPOINT_VECTOR_FONTS
    vfont = '1';
#endif
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
    sfpack = '1';
#endif
#if defined(CROSSPOINT_I18N_PACK)
    ipack = '1';
#endif
    addf("flag bench=%c ledger=%c plus=%c", bench, ledger, plus);
    addf("flag vfont=%c sfpack=%c i18npack=%c", vfont, sfpack, ipack);
  }

  // --- i18n ---------------------------------------------------------------
  // This is the line that decides "silently English after the upgrade": the
  // image's key count and content signature are what the data-partition pack
  // must match, and the pack's own verdict says which of the two failed.
  addf("i18n keys=%u sig=%08X", static_cast<unsigned>(I18N_KEY_COUNT),
       static_cast<unsigned>(I18N_CONTENT_SIGNATURE));
  {
    const char* language = I18N.getLanguageName(I18N.getLanguage());
#if defined(CROSSPOINT_I18N_PACK)
    const char* pack = I18n::packStatusText();
    addf("i18n pack %s", pack != nullptr ? pack : "ok");
    addf("i18n lang=%s upd=%c", language != nullptr ? language : "?", i18n_pack::needsUpdate() ? '1' : '0');
#else
    addf("i18n pack embedded");
    addf("i18n lang=%s", language != nullptr ? language : "?");
#endif
  }

  // --- fonts --------------------------------------------------------------
  // "Boxes after the network" is answered by these four: whether the reading
  // core carrier exists, whether it reached the card, whether a core face is
  // registered at all, and which tier that face is.
  {
    const system_core_font::Status status = system_core_font::status();
    addf("font core c=%c sd=%c rd=%c use=%c", status.carrierPresent ? '1' : '0', status.sdFilePresent ? '1' : '0',
         status.ready ? '1' : '0', status.faceInUse ? '1' : '0');
    addf("font tier=%s prob=%s", status.tier, system_core_font::problemName(status.problem));
  }
#if CROSSPOINT_VECTOR_FONTS
  addf("font supp=%c emoji=%d", sdFontSystem.hasSupplementFonts() ? '1' : '0', emoji_font::fontId());
#else
  addf("font supp=- emoji=%d", emoji_font::fontId());
#endif
#if defined(CROSSPOINT_SYSTEM_FONT_PACK) && CROSSPOINT_VECTOR_FONTS
  addf("font pack rd=%c 4bit=%c", system_font_pack::ready() ? '1' : '0', system_font_pack::faceIsFourBit() ? '1' : '0');
#endif
  addf("reader %upt", static_cast<unsigned>(SETTINGS.fontPointSize));

  // --- memory -------------------------------------------------------------
  {
    const HalSystem::HeapInfo heap = HalSystem::getHeapInfo();
    addf("mem int free=%u largest=%u", static_cast<unsigned>(heap.freeBytes),
         static_cast<unsigned>(heap.largestFreeBlockBytes));
    addf("mem psram free=%uK/%uK", static_cast<unsigned>(heap.freePsramBytes >> 10),
         static_cast<unsigned>(heap.totalPsramBytes >> 10));
  }

  // --- storage ------------------------------------------------------------
  {
    uint64_t total = 0;
    uint64_t free = 0;
    if (!Storage.ready()) {
      addf("sd none");
    } else if (Storage.getSpace(total, free)) {
      addf("sd ok free=%uM/%uM", static_cast<unsigned>(free >> 20), static_cast<unsigned>(total >> 20));
    } else {
      addf("sd ok size=?");
    }
  }

  // --- network ------------------------------------------------------------
  // No SSID anywhere: only counts and the classified reason. The reason is the
  // part 0.8.4 could not give ("错误:通用故障" for all of them).
  {
    const int status = static_cast<int>(WiFi.status());
    addf("net mode=%d st=%d use=%c", static_cast<int>(WiFi.getMode()), status,
         NetworkStartup::radioInUse() ? '1' : '0');
    addf("net saved=%u aff=%c", static_cast<unsigned>(WIFI_STORE.getCredentialCount()),
         NetworkStartup::canAffiliate(false) ? '1' : '0');
    if (wifi_attempt::isFailureStatus(status)) {
      const uint8_t reason = NetworkStartup::lastDisconnectReason();
      addf("net fail=%s r=%u", failureName(wifi_attempt::classifyFailure(status, reason, false)),
           static_cast<unsigned>(reason));
    }
  }

  // --- PDF engine ---------------------------------------------------------
  // The pairing that breaks silently: a rebuilt app refuses an engine whose
  // abi/layoutKey differ, and the reader then offers an update. Printing both
  // sides turns "PDF is broken" into "the engine is for another build".
#if defined(CROSSPOINT_PDF_XIP)
  addf("pdf abi=%u lay=%08X", static_cast<unsigned>(kPdfModuleAbiVersion),
       static_cast<unsigned>(kPdfModuleLayoutKey));
  addf("pdf live=%c abi=%u", pdf_module::isLoaded() ? '1' : '0', static_cast<unsigned>(pdf_module::loadedAbi()));
#endif

  // --- reset / boot -------------------------------------------------------
  {
    const char* reset = "poweron";
    if (HalSystem::isRebootFromPanic()) {
      reset = "panic";
    } else if (HalSystem::isRebootUnexplained()) {
      reset = "wdt/brownout";
    } else if (HalSystem::isRebootDeliberate()) {
      reset = "requested";
    }
    char trail[32];
    if (boottimings::incompletePrevious(trail, sizeof(trail)) == 0) {
      snprintf(trail, sizeof(trail), "clean");
    }
    addf("boot reset=%s prev=%s", reset, trail);
  }

  // --- fault ring ---------------------------------------------------------
  // The same formatter the crash screen and crash_report.txt use, so a photo of
  // this page and the file cannot disagree. Three entries is all that fits; a
  // half tag would decode to a code that does not exist, and formatLine refuses
  // to write one.
  {
    char codes[fault::kLineCapacity];
    const uint8_t shown = fault::formatLine(codes, sizeof(codes), 3, nullptr);
    addf("fault %s", shown > 0 ? codes : "none");
  }
}

void DiagnosticsActivity::loop() {
  const uint32_t now = millis();
  if (!collected_) {
    collect();
    collected_ = true;
    enteredMs_ = now;
    lastInputMs_ = now;
    requestUpdate();
    return;
  }
  // The Confirm release that opened this page is still in the snapshot for a
  // frame or two; without the grace window it would close the page instantly.
  if (now - enteredMs_ < kInputGraceMs) return;
  int tapX = 0;
  int tapY = 0;
  if (mappedInput.wasAnyPressed() || mappedInput.wasScreenTapped(tapX, tapY)) lastInputMs_ = now;
  if (mappedInput.wasPressed(MappedInputManager::Button::Back) ||
      mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    finish();
    return;
  }
  if (now - lastInputMs_ >= kIdleReturnMs) finish();
}

void DiagnosticsActivity::render(RenderLock&&) {
  // Nothing to show yet: leave the settings page on the panel rather than
  // repainting an empty card and then the real one (two flashes).
  if (!collected_) return;

  renderer.clearScreen();

  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int x = metrics.contentSidePadding;
  const int maxWidth = pageWidth - 2 * x;
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID) + 2;

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_STATUS), nullptr,
                 false);

  int y = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int bottom = renderer.getScreenHeight() - 40;
  for (uint8_t i = 0; i < lineCount_; ++i) {
    if (y + lineHeight > bottom) break;
    drawClipped(renderer, SMALL_FONT_ID, x, y, lines_[i], maxWidth);
    y += lineHeight;
  }

  // Why this page exists, in the one place a reporter looks. ASCII for the same
  // reason the values are: it costs no i18n bytes and survives any language.
  if (y + lineHeight <= bottom) {
    drawClipped(renderer, SMALL_FONT_ID, x, y, "photo=send to developer", maxWidth);
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  renderer.displayBuffer();
}