#include "JjwxcActivity.h"

#include <HalStorage.h>
#include <I18n.h>
#include <JpegToBmpConverter.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <PngToBmpConverter.h>
#include <TxtEncoding.h>

#include <Arduino.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <new>
#include <strings.h>
#include <type_traits>

#include "CrossPointState.h"
#include "NetworkStartup.h"
#include "SilentRestart.h"
#include "activities/ActivityManager.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "components/themes/cpy/CpyTheme.h"
#include "fontIds.h"
#include "util/BookCacheUtils.h"

#include "JjwxcEpub.h"

#include <JjwxcFontMap.h>
#include <JjwxcWap.h>
#include <JjwxcWapLogin.h>

#ifdef ARDUINO
#include <WiFi.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h>
#endif

namespace {

constexpr const char* kTag = "JJWXC";

constexpr int kBodyFont = NOTOSANS_16_FONT_ID;
constexpr int kSmallFont = UI_10_FONT_ID;
constexpr int kListFont = NOTOSANS_14_FONT_ID;

// Gap between the header-adjacent info block and the first list row. Rule #14
// wants at least 6 px of visible space between interactive controls; the block
// itself is inert text, and 12 px keeps it clear of the selection background.
constexpr int kInfoBlockGap = 12;
// CPY frame 12: the double rule between the pill band and the blurb, with its
// gaps (5px rule block + air on both sides).
constexpr int kCpyBlurbRuleBlock = 17;
// Longest composed info-block line: label + a 96-byte NovelInfo text field.
constexpr size_t kInfoLineBytes = 192;
// Longest one wrapped blurb line held on the stack while it is drawn. At
// NOTOSANS_14 a 684-px panel fits ~40 Chinese characters (120 bytes) and an 800-px
// one ~50 (150 bytes), so this is 2.5x the realistic worst case. A line that did
// not fit would be cut on a code-point boundary by copyWrappedLine() rather than
// split mid-character, and the next line still starts where the measurement said it
// would, so nothing is duplicated or lost -- only that one line comes up short.
constexpr size_t kBlurbLineBytes = 384;
// Appended to the last visible blurb line when the rest did not fit.
constexpr const char* kEllipsis = "\xE2\x80\xA6";

// Same 5% bucketing WeRead uses for chapter progress
// (WeReadActivity.cpp:102-106): a 300-chapter download then asks the panel for
// ~20 refreshes instead of 300.
constexpr uint8_t progressBucket(const size_t completed, const size_t total, const uint8_t bucketCount) {
  if (total == 0 || bucketCount == 0) return 0;
  const uint64_t bucket = (static_cast<uint64_t>(completed) * bucketCount) / total;
  return static_cast<uint8_t>(std::min<uint64_t>(bucket, bucketCount));
}

static_assert(progressBucket(0, 100, 20) == 0);
static_assert(progressBucket(4, 100, 20) == 0);
static_assert(progressBucket(5, 100, 20) == 1);
static_assert(progressBucket(99, 100, 20) == 19);
static_assert(progressBucket(100, 100, 20) == 20);
static_assert(progressBucket(7, 0, 20) == 0);

// Parses a keyboard entry as a 1-based chapter ordinal. Anything that is not a
// plain positive decimal is rejected rather than partially interpreted, so "12a"
// cannot silently become 12.
int parseOrdinal(const std::string& text, const int maximum) {
  if (text.empty() || text.size() > 7) return -1;
  int value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return -1;
    value = value * 10 + (c - '0');
  }
  if (value < 1 || value > maximum) return -1;
  return value;
}

// Truncates a UTF-8 string in place so it fits `maxWidth` px, never splitting a
// code point. renderer.truncatedText() would do this but returns a std::string,
// and this runs inside render(), which must stay allocation-free.
void truncateToWidth(const GfxRenderer& renderer, const int fontId, char* buf, const int maxWidth) {
  if (buf == nullptr) return;
  if (maxWidth <= 0 || buf[0] == '\0') {
    buf[0] = '\0';
    return;
  }
  const size_t total = strlen(buf);
  int width = 0;
  size_t i = 0;
  while (i < total) {
    // Length of the code point starting at i, from its lead byte.
    const auto lead = static_cast<unsigned char>(buf[i]);
    size_t len = 1;
    if (lead >= 0xF0) len = 4;
    else if (lead >= 0xE0) len = 3;
    else if (lead >= 0xC0) len = 2;
    if (i + len > total) len = total - i;  // truncated tail: take what is left

    char glyph[8] = {};
    if (len >= sizeof(glyph)) break;
    memcpy(glyph, buf + i, len);
    const int advance = renderer.getTextAdvanceX(fontId, glyph, EpdFontFamily::REGULAR);
    if (width + advance > maxWidth) {
      buf[i] = '\0';
      return;
    }
    width += advance;
    i += len;
  }
}

// Copies `len` bytes of a wrapped line into `dst`, NUL-terminating it and backing
// off to a code-point boundary if the buffer is narrower than the line.
// measureWrappedLine() already guarantees a clean boundary at `len`; this covers the
// other side, where a very wide panel could measure a line longer than the stack
// buffer. Half a UTF-8 sequence reaching drawText() renders as a box, which is the
// one failure this app's text handling is not allowed to have.
void copyWrappedLine(char* dst, const size_t dstSize, const char* src, const size_t len) {
  if (dst == nullptr || dstSize == 0) return;
  size_t n = len < dstSize - 1 ? len : dstSize - 1;
  // A continuation byte is 0b10xxxxxx; stepping back while the first dropped byte is
  // one lands on a lead byte after at most three steps.
  while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;
  memcpy(dst, src, n);
  dst[n] = '\0';
}

// Marks a line whose continuation was left out, by cutting the line back by exactly what
// the mark will add and then appending it. Both the fact column and the blurb use it: the
// line was measured WITHOUT the mark, so appending it without shortening the text would
// overflow the column by one glyph.
void appendEllipsis(const GfxRenderer& renderer, const int fontId, char* buf, const size_t bufSize,
                    const int maxWidth) {
  if (buf == nullptr || bufSize == 0 || buf[0] == '\0') return;
  const int markWidth = renderer.getTextWidth(fontId, kEllipsis);
  if (markWidth <= 0 || maxWidth <= markWidth) return;
  truncateToWidth(renderer, fontId, buf, maxWidth - markWidth);
  const size_t used = strlen(buf);
  const size_t markLen = strlen(kEllipsis);
  if (used + markLen < bufSize) memcpy(buf + used, kEllipsis, markLen + 1);
}

// The catalogue sink needs both the activity (for the in-memory list) and the
// merger that is streaming toc.bin, so it gets one context carrying both. The
// merger lives on the worker task's stack for the duration of the fetch.
struct ChapterListCtx {
  JjwxcActivity* self;
  JjwxcStore::TocMerger* merger;
};

// Bridges jjwxc::fetchChapter's text sink onto the XHTML writer for ONE chapter.
struct ChapterSinkCtx {
  JjwxcEpub::ChapterWriter* writer;
  bool failed = false;
};

struct CoverSinkCtx {
  HalFile* file = nullptr;
  size_t bytes = 0;
  bool failed = false;
};

struct CoverHeaderCtx {
  // Longest cover URL seen in NovelInfo::coverUrl is 191 bytes; a redirect target
  // gets the same budget.
  char location[256] = {};
};

}  // namespace

// ---------------------------------------------------------------------------
// Worker task
//
// A chapter download can take tens of seconds. Running it inside loop() would
// stop main.cpp from calling yield(), so the idle task on this core would starve
// and the task watchdog would fire. Everything that touches the network or the
// SD card therefore runs on a pinned worker task; loop() only polls jobDone_.
// ---------------------------------------------------------------------------

namespace {

// Collects a whole response into a caller-owned buffer, NUL-terminating it. Used by
// the WAP paths, which all hand their answer to a parser that wants a complete
// document rather than a stream: the verification-code JSON (a few hundred bytes) and
// the shelf and chapter pages (tens of kilobytes, transcoded in place afterwards).
struct BufferCollector {
  char* buf;
  size_t cap;
  size_t len;
  bool overflow;
};

bool collectBuffer(void* ctx, const uint8_t* data, size_t len) {
  auto* c = static_cast<BufferCollector*>(ctx);
  const size_t room = c->cap > c->len + 1 ? c->cap - c->len - 1 : 0;
  const size_t n = len < room ? len : room;
  if (n > 0) memcpy(c->buf + c->len, data, n);
  c->len += n;
  c->buf[c->len] = '\0';
  if (n < len) c->overflow = true;
  // Keep receiving: an over-long answer still has to be reported as one, and aborting
  // would surface as a transport error with no hint that the buffer was the problem.
  return true;
}

// The task never deletes itself. The owning activity deletes the handle exactly
// once in reapJob(), which removes the race between self-deletion and a forced
// delete of the same handle -- and any code after vTaskDelete(nullptr) would be
// unreachable anyway.
void jobTrampoline(void* param) {
  auto* self = static_cast<JjwxcActivity*>(param);
  self->runJobBody();
  self->signalJobDone();
  vTaskSuspend(nullptr);
}

}  // namespace

// ---------------------------------------------------------------------------
// WAP session
// ---------------------------------------------------------------------------

uint64_t JjwxcActivity::cookieClock() {
  const time_t t = time(nullptr);
  // 2020-01-01. An ESP32 with no NTP yet reports seconds since its own boot, or a
  // stale RTC value, and either is a small non-zero number. Passing that to the jar
  // would compare it against a sid whose Max-Age was stamped from a real clock and
  // find it expired, which surfaces as "logged out" on every cold boot -- the exact
  // failure the jar's nowUnix == 0 convention exists to prevent.
  if (t < 1577836800) return 0;
  return static_cast<uint64_t>(t);
}

bool JjwxcActivity::ensureWapSession() {
  if (wap_ != nullptr && jar_ != nullptr && wapIo_ != nullptr) {
    wap_->setNowUnix(cookieClock());
    return true;
  }

  // makePsramByteBufferNoThrow already carries the BOARD_HAS_PSRAM / heap_caps guards
  // and falls back to calloc, so this does not need its own #if. The objects are
  // placement-new'd into it and released by hand in releaseWapSession(); free() is the
  // documented owner release for a heap_caps allocation.
  if (jar_ == nullptr) {
    auto buf = memory::makePsramByteBufferNoThrow(sizeof(jjwxc::CookieJar));
    if (!buf) {
      LOG_ERR(kTag, "no PSRAM for the cookie jar (%u bytes)", (unsigned)sizeof(jjwxc::CookieJar));
      return false;
    }
    jar_ = new (buf.release()) jjwxc::CookieJar();
  }
  if (wapIo_ == nullptr) {
    auto buf = memory::makePsramByteBufferNoThrow(sizeof(jjwxc::WapIo));
    if (!buf) {
      LOG_ERR(kTag, "no PSRAM for the WAP io buffers (%u bytes)", (unsigned)sizeof(jjwxc::WapIo));
      return false;
    }
    wapIo_ = new (buf.release()) jjwxc::WapIo();
  }
  if (wap_ == nullptr) {
    auto client = makeUniqueNoThrow<jjwxc::WapClient>(transport_, *jar_, *wapIo_);
    if (!client) {
      LOG_ERR(kTag, "no RAM for the WAP client");
      return false;
    }
    wap_ = client.release();
  }
  wap_->setNowUnix(cookieClock());
  return true;
}

void JjwxcActivity::releaseWapSession() {
  if (wap_ != nullptr) {
    delete wap_;
    wap_ = nullptr;
  }
  // Placement-new'd, so the destructor runs by hand and the memory goes back through
  // the same release the allocator documents.
  if (wapIo_ != nullptr) {
    wapIo_->~WapIo();
    free(wapIo_);
    wapIo_ = nullptr;
  }
  if (jar_ != nullptr) {
    jar_->~CookieJar();
    free(jar_);
    jar_ = nullptr;
  }
}

bool JjwxcActivity::haveSession() const {
  return jar_ != nullptr && JjwxcStore::hasSession(*jar_, cookieClock());
}

void JjwxcActivity::onEnter() {
  Activity::onEnter();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);
  // Reclaims the SD font and the renderer font cache when PSRAM/internal
  // headroom is low, before the Wi-Fi driver starts allocating. This board needs
  // ~45 KB of *contiguous* internal RAM for the display DMA and a dead panel
  // reports nothing, so the same call WeRead makes on entry
  // (WeReadActivity.cpp:482) applies here: it is a no-op while headroom is
  // healthy (NetworkStartup.cpp:71-82).
  NetworkStartup::prepare(renderer);

  if (!scratch_) {
    // Try the full region, then the fallback. The VIP chain needs the page and its
    // UTF-8 form in one buffer at once, so a scratch that is merely "some PSRAM" is not
    // usable; fetchWapVipChapter checks against kWapVipScratchBytes and says so.
    size_t want = kScratchBytes;
    while (want >= kScratchBytesFallback) {
      auto buf = memory::makePsramByteBufferUninitializedNoThrow(want);
      if (buf) {
        scratch_ = buf.release();
        scratchCap_ = want;
        if (want != kScratchBytes) LOG_ERR(kTag, "PSRAM scratch reduced to %u bytes", (unsigned)want);
        break;
      }
      LOG_ERR(kTag, "PSRAM scratch alloc failed at %u bytes", (unsigned)want);
      want = kScratchBytesFallback;
      if (scratchCap_ != 0) break;
    }
  }
  JjwxcStore::ensureRoot();
  // One-shot migration off the pre-EPUB TXT products. Nothing reads them any more
  // and the reader progress they anchored is discarded by design, so this only
  // reclaims card space. It is idempotent (a missing directory is success) and a
  // failure here must never keep the app from starting.
  if (!JjwxcStore::cleanupLegacyBooks()) {
    LOG_ERR(kTag, "legacy TXT cleanup incomplete; will retry on next entry");
  }
  JjwxcStore::loadCredentials(cred_);
  // The WAP session is a separate file from `credentials` and is what "logged in"
  // means now: sid is 133 characters and Credentials::token is 48. A failure here is
  // not an error worth showing -- it means "no session", which the account page
  // already offers a way out of.
  if (ensureWapSession()) {
    if (JjwxcStore::loadCookies(*jar_, cookieClock())) {
      LOG_INF(kTag, "WAP session restored: %u cookies, readerId=%lu", (unsigned)jar_->count(cookieClock()),
              (unsigned long)jar_->readerIdFromSid(cookieClock()));
    } else {
      LOG_INF(kTag, "no persisted WAP session");
    }
  }
  // The fingerprint outlives the session: a logout removes `credentials` and must
  // not cost us the identity that stops JJWXC treating every login as a new device.
  JjwxcStore::DeviceIdentity device;
  if (JjwxcStore::loadDevice(device)) {
    if (!cred_.hasIdentifiers()) snprintf(cred_.identifiers, sizeof(cred_.identifiers), "%s", device.identifiers);
    if (cred_.readerId[0] == '\0') snprintf(cred_.readerId, sizeof(cred_.readerId), "%s", device.readerId);
  }
  // The login shortcut is a separate file from the session on purpose, so it is
  // read separately: a logout clears the token and deliberately leaves this one.
  if (!JjwxcStore::loadAccount(savedAccount_)) savedAccount_ = JjwxcStore::SavedAccount{};
  // A saved scope is the next default; with nothing saved, preselect the middle
  // option so the password stays opt-in.
  saveScope_ = savedAccount_.valid() ? savedAccount_.scope : JjwxcStore::SaveScope::AccountOnly;
  // Never carry a plaintext password across an entry into the app.
  password_.clear();
  jobAccountPersisted_.store(false);
  // A half-finished verification sequence must not survive leaving the app.
  needDeviceCode_ = false;
  pendingPromptDeviceCode_ = false;
  deviceCodeSent_ = false;

  vipChainProven_ = false;
  busyScreen_ = false;
  sleepHoldoffUntil_ = 0;
  lastProgressBucket_ = 0;
  lastProgressPhase_ = 0;
  dlPhase_ = 0;
  openAfterJob_ = false;
  cacheMode_ = CacheMode::Incremental;
  refreshPending_ = false;
  appendOnlyRun_ = true;
  jobPackageFailed_ = false;
  jobStoppedAtPurchase_ = false;
  jobStoppedOrdinal_ = 0;
  jobTargetSpine_ = -1;
  dlSkipped_ = 0;
  tokenProbed_ = false;
  tokenLiveness_ = jjwxc::TokenLiveness::Alive;
  probeStatus_ = jjwxc::Status::Ok;
  dlPath_.clear();
  novel_ = JjwxcStore::NovelRecord{};
  intro_.clear();
  tocSummary_ = JjwxcStore::TocSummary{};
  detailLayoutValid_ = false;
  optionPopup_.dismiss();
  optionPopupClosing_ = false;

  enter(JjwxcStore::isDisclaimerAccepted() ? State::Menu : State::Disclaimer);
}

void JjwxcActivity::onExit() {
  // Rule #9: the worker task must be gone before the activity is destroyed, and
  // the popup must not outlive the screen that owns it.
  optionPopup_.dismiss();
  stopJob();
  // Rule #5, and the bitmap points at this file: both go before the activity does.
  releaseCover();
  transport_.resetSession();
  // Drop TLS before the radio, and only tear Wi-Fi down if this activity brought
  // it up -- a connection the user already had is not ours to close.
  if (wifiSessionActive_ && WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(100);
    WiFi.mode(WIFI_OFF);
    esp_wifi_deinit();
  }
  wifiSessionActive_ = false;
  if (scratch_) {
    free(scratch_);
    scratch_ = nullptr;
    scratchCap_ = 0;
  }
  releaseWapSession();
  // The PSRAM-backed catalogues need no explicit release here: exitActivity()
  // destroys this activity immediately after onExit() returns
  // (ActivityManager.cpp:442-450), so their destructors give the memory back.
  Activity::onExit();
}

// A long download can outlast the auto-sleep window: main.cpp keeps accumulating
// inactivity while preventAutoSleep() holds the timer off (main.cpp:1223), so
// without a grace window the device would sleep the instant the result appeared.
// The window is bounded and loop() drops it on the first real input, so a device
// nobody comes back to still sleeps.
bool JjwxcActivity::preventAutoSleep() {
  if (jobRunning_) return true;
  return sleepHoldoffUntil_ != 0 && static_cast<int32_t>(millis() - sleepHoldoffUntil_) < 0;
}

void JjwxcActivity::enter(State next) {
  state_ = next;
  selected_ = 0;
  scroll_ = 0;
  // Every page opens collapsed and unscrolled: a book the user comes back to later should
  // look like the one they left, not like a paragraph they had expanded once.
  blurbExpanded_ = false;
  detailScroll_ = 0;
  infoLineCount_ = -1;
  detailLayoutValid_ = false;
  // The cover belongs to one BookDetail screen: it is opened on the way in and let go
  // on the way out, so no SD handle is held across a download or a reader hand-off.
  releaseCover();
  optionPopup_.dismiss();
  optionPopupClosing_ = false;
  // A download finishes by entering Library directly, so the on-disk list has to
  // be re-read here rather than only in loadLibrary().
  if (next == State::Library) loadLibrary();
  if (next == State::BookDetail && novel_.novelId[0] != '\0') {
    // Re-read what the card holds: a cache job that just finished changed the
    // counts and, on a first download, the title the artefact's path is built
    // from. One 380-byte record -- deliberately not readTocSummary(), whose walk
    // of a 4000-chapter index has no business running inside an input handler.
    char keepId[16];
    snprintf(keepId, sizeof(keepId), "%s", novel_.novelId);
    if (JjwxcStore::loadNovel(keepId, novel_)) {
      snprintf(novel_.novelId, sizeof(novel_.novelId), "%s", keepId);
    }
  }
  // Opened here rather than per frame: a Bitmap parses its headers once and keeps its
  // row scratch for every draw after that, which is what keeps render() free of
  // allocations.
  if (next == State::BookDetail) loadCoverThumb();
  // Refresh only applies to the range screen the confirmation led to.
  if (next != State::DownloadRange) refreshPending_ = false;
  armInputBarrier();
  rebuildRows();
  // The detail page's first row can be the expand/collapse marker, which is an affordance
  // rather than the thing the user came here to do: land on the first real action instead,
  // so a stray Confirm caches chapters rather than unfolding the blurb.
  if (next == State::BookDetail && rows_.size() > 1 && rowIds_[0] == "intro") selected_ = 1;
  requestUpdate();
}

void JjwxcActivity::armInputBarrier() {
  // The gesture that caused a transition is still in this frame's shared input
  // snapshot, so the frame is dropped whole; then wait out any physical button
  // that is genuinely still held. One gesture must produce one action.
  entryFrame_ = true;
  fullRefreshPending_ = true;
  waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  waitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
}

void JjwxcActivity::showMessage(std::string text, State returnTo, std::string heading) {
  message_ = std::move(text);
  messageHeading_ = std::move(heading);
  returnState_ = returnTo;
  state_ = State::Message;
  infoLineCount_ = -1;
  detailLayoutValid_ = false;
  busyScreen_ = false;
  armInputBarrier();
  requestUpdate();
}

// Maps a protocol status onto a translated, actionable message. The library's
// statusText() returns hardcoded Chinese and stays a logging helper only: every
// user-visible string has to come from tr() (AGENTS.md rule #3).
StrId JjwxcActivity::statusMessageId(jjwxc::Status s) {
  switch (s) {
    case jjwxc::Status::Ok:
      return StrId::STR_JJWXC_LOADING;  // never shown; keeps the switch total
    case jjwxc::Status::NeedLogin:
      return StrId::STR_JJWXC_NEED_LOGIN;
    case jjwxc::Status::NeedDeviceCode:
      return StrId::STR_JJWXC_ERR_DEVICE_CODE;
    case jjwxc::Status::BadCredentials:
      return StrId::STR_JJWXC_ERR_BAD_CREDENTIALS;
    case jjwxc::Status::BadUserAgent:
    case jjwxc::Status::BadVersion:
    case jjwxc::Status::WrongCredentialSource:
    case jjwxc::Status::SignError:
      return StrId::STR_JJWXC_ERR_CLIENT_REJECTED;
    case jjwxc::Status::EmptyResult:
      return StrId::STR_JJWXC_ERR_EMPTY;
    case jjwxc::Status::PurchaseRequired:
      return StrId::STR_JJWXC_ERR_PURCHASE;
    case jjwxc::Status::Server:
      return StrId::STR_JJWXC_ERR_SERVER;
    case jjwxc::Status::Network:
    case jjwxc::Status::NoNetwork:
      return StrId::STR_JJWXC_ERR_NETWORK;
    case jjwxc::Status::Protocol:
      return StrId::STR_JJWXC_ERR_PROTOCOL;
    case jjwxc::Status::Decrypt:
      return StrId::STR_JJWXC_ERR_DECRYPT;
    case jjwxc::Status::TooLarge:
      return StrId::STR_JJWXC_ERR_TOO_LARGE;
    case jjwxc::Status::Cancelled:
      return StrId::STR_JJWXC_CANCELLED;
  }
  return StrId::STR_JJWXC_ERR_UNKNOWN;
}

void JjwxcActivity::fail(jjwxc::Status s) {
  LOG_ERR(kTag, "%s -> %s (code=%ld)", jobWhat_.c_str(), jjwxc::statusText(s), jobDetailCode_);
  if (jobServerMessage_[0] != '\0') LOG_ERR(kTag, "server said: %s", jobServerMessage_);
  StrId id = statusMessageId(s);
  switch (jobFailKind_) {
    case FailKind::StorageWrite:
      // "Check the free space and the SD card" is the only actionable advice for
      // a write failure; a generic server error would send the user looking in
      // the wrong place.
      id = StrId::STR_JJWXC_ERR_STORAGE;
      break;
    case FailKind::OutOfMemory:
      id = StrId::STR_JJWXC_ERR_MEMORY;
      break;
    case FailKind::LoginReturned:
      id = StrId::STR_JJWXC_ERR_LOGIN_RETURNED;
      break;
    case FailKind::Protocol:
      if (s == jjwxc::Status::NoNetwork) id = StrId::STR_JJWXC_NO_WIFI;
      break;
  }
  // The failed operation becomes the heading, so no translated fragment is ever
  // concatenated into a sentence.
  std::string text = I18N.get(id);
  // "Server error" is the arm statusFromCode() falls into for every code it does not
  // know, so on its own it says nothing -- and it has sent four debugging sessions
  // looking for a broken server instead of an unrecognised answer. Where the service
  // did send a sentence, that sentence replaces the generic one; the numeric code is
  // still appended below, so an empty message is still diagnosable from the screen.
  if ((id == StrId::STR_JJWXC_ERR_SERVER || id == StrId::STR_JJWXC_ERR_DEVICE_CODE) && jobServerMessage_[0] != '\0') {
    text = jobServerMessage_;
  }
  // Append the service's own numeric code when it gave one. It is a number, not a
  // word, so this splices no untranslated text into the message -- and for any code
  // statusFromCode() does not know it is the only part of the screen that says
  // what actually happened.
  if (jobDetailCode_ != 0) {
    char code[24];
    snprintf(code, sizeof(code), "%ld", jobDetailCode_);
    text += " (";
    text += code;
    text += ")";
  }
  showMessage(std::move(text), returnState_, jobWhat_);
}

const char* JjwxcActivity::stateLabel(const uint8_t rawState) {
  switch (static_cast<JjwxcStore::ChapterState>(rawState)) {
    case JjwxcStore::ChapterState::Cached:
      return tr(STR_JJWXC_STATE_CACHED);
    case JjwxcStore::ChapterState::Unpurchased:
      return tr(STR_JJWXC_CHAPTER_UNPURCHASED);
    case JjwxcStore::ChapterState::Locked:
      return tr(STR_JJWXC_STATE_LOCKED);
    case JjwxcStore::ChapterState::Missing:
      break;
  }
  return tr(STR_JJWXC_STATE_MISSING);
}

// ---------------------------------------------------------------------------
// Row model
// ---------------------------------------------------------------------------

void JjwxcActivity::rebuildRows() {
  rows_.clear();
  rowIds_.clear();
  // The detail block reserves room for the action rows, so a change in how many
  // there are changes the block's height. Invalidating here rather than at each call
  // site is what keeps that true for rows added later.
  detailLayoutValid_ = false;
  char sub[128];
  switch (state_) {
    case State::Disclaimer:
      break;
    case State::Menu:
      rows_.push_back({tr(STR_JJWXC_SHELF), haveSession() ? tr(STR_JJWXC_SHELF_HINT) : tr(STR_JJWXC_NEED_LOGIN)});
      rowIds_.push_back("shelf");
      // Says plainly that search is not wired up, rather than offering it and then
      // reporting a login problem the user cannot fix by logging in.
      rows_.push_back({tr(STR_JJWXC_SEARCH), tr(STR_JJWXC_SEARCH_HINT)});
      rowIds_.push_back("search");
      rows_.push_back({tr(STR_JJWXC_LIBRARY), tr(STR_JJWXC_LIBRARY_HINT)});
      rowIds_.push_back("library");
      // WAP hands back no nickName in a JSON field; there is a `nickname` cookie, but
      // it is percent-encoded UTF-8 and decoding it is not worth a branch here. The
      // generic label is honest about what we know.
      rows_.push_back({tr(STR_JJWXC_ACCOUNT),
                       haveSession() ? (cred_.nickName[0] ? cred_.nickName : tr(STR_JJWXC_LOGGED_IN))
                                     : tr(STR_JJWXC_NOT_LOGGED_IN)});
      rowIds_.push_back("account");
      break;
    case State::Account: {
      // Two distinct entry points rather than one "Login" that silently reuses the
      // saved name: the user has to be able to tell whether confirming will log in
      // immediately, ask for a password, or ask for an account too. The subtitle
      // answers that before the key is pressed.
      if (savedAccount_.valid()) {
        snprintf(sub, sizeof(sub), "%s · %s", savedAccount_.loginName.c_str(),
                 savedAccount_.hasPassword() ? tr(STR_JJWXC_SAVED_PASSWORD) : tr(STR_JJWXC_NEEDS_PASSWORD));
        rows_.push_back({tr(STR_JJWXC_LOGIN_LAST), sub});
        rowIds_.push_back("last");
      }
      const char* loginLabel = tr(STR_JJWXC_LOGIN);
      if (savedAccount_.valid()) {
        loginLabel = tr(STR_JJWXC_LOGIN_MANUAL);
      } else if (haveSession()) {
        loginLabel = tr(STR_JJWXC_RELOGIN);
      }
      rows_.push_back({loginLabel, tr(STR_JJWXC_LOGIN_HINT)});
      rowIds_.push_back("login");
      if (haveSession()) {
        rows_.push_back({tr(STR_JJWXC_LOGOUT), tr(STR_JJWXC_LOGOUT_HINT)});
        rowIds_.push_back("logout");
      }
      // Separate from logout: clearing the shortcut is the only way to get a
      // stored password off the card, and logging out must not do it by surprise.
      if (savedAccount_.valid()) {
        rows_.push_back({tr(STR_JJWXC_CLEAR_ACCOUNT), tr(STR_JJWXC_CLEAR_ACCOUNT_HINT)});
        rowIds_.push_back("clearaccount");
      }
      break;
    }
    case State::Shelf:
      for (const auto& b : shelf_) {
        // The WAP shelf page carries no chapter count -- only the title, the author,
        // the update marker and two timestamps -- so it arrives as 0. Printing "0章"
        // would state a fact the page never gave us; the count is filled in later by
        // the anonymous app-cdn chapterList when the book is opened.
        // TODO(§9.11): this line and its " · 有更新" fragment are hardcoded Chinese and
        // should go through tr(); it needs a format-string key, not a concatenation.
        if (b.chapterCount > 0) {
          snprintf(sub, sizeof(sub), "%s · %lu章%s", b.authorName, static_cast<unsigned long>(b.chapterCount),
                   b.renewStatus ? " · 有更新" : "");
        } else {
          snprintf(sub, sizeof(sub), "%s%s", b.authorName, b.renewStatus ? " · 有更新" : "");
        }
        rows_.push_back({b.novelName, sub});
        rowIds_.push_back(b.novelId);
      }
      break;
    case State::SearchResults:
      for (const auto& s : search_) {
        // The WAP search page carries only the title, the author and two links, so
        // sizeText and introShort are empty for every row it produces (see
        // onSearchEntryAdapter). Printing the separator anyway left every result
        // reading "岐山娘 · " -- a dangling "·" that claims a second fact the page
        // never gave, which is the same mistake the shelf row's "0章" was.
        if (s.sizeText[0] != '\0') {
          snprintf(sub, sizeof(sub), "%s · %s", s.authorName, s.sizeText);
        } else if (s.introShort[0] != '\0') {
          snprintf(sub, sizeof(sub), "%s · %s", s.authorName, s.introShort);
        } else {
          snprintf(sub, sizeof(sub), "%s", s.authorName);
        }
        rows_.push_back({s.novelName, sub});
        rowIds_.push_back(s.novelId);
      }
      break;
    case State::BookDetail: {
      // The book's facts live in the info block above these rows (renderInfoBlock),
      // so the rows themselves are pure actions and carry no subtitle.
      rows_.push_back({tr(STR_JJWXC_CACHE_CHAPTERS), ""});
      rowIds_.push_back("cache");
      rows_.push_back({tr(STR_JJWXC_CHAPTERS), ""});
      rowIds_.push_back("chapters");
      // Gated on a chapter that can actually be read, not on the artefact merely
      // existing: a book whose every entry is a purchase stub used to offer itself
      // here and then page through nothing but refusals.
      if (novel_.cachedChapterCount > 0 && Storage.exists(JjwxcStore::finalBookPath(novel_).c_str())) {
        rows_.push_back({tr(STR_JJWXC_OPEN_LOCAL), ""});
        rowIds_.push_back("open");
      }
      // Refreshing is an explicit action, never a side effect of the artefact
      // already existing: that is the half of WeRead's `refreshingBook` logic this
      // app deliberately does not have.
      if (novel_.packagedChapterCount > 0) {
        rows_.push_back({tr(STR_JJWXC_REFRESH_CACHE), ""});
        rowIds_.push_back("refresh");
      }
      // The expand/collapse row, decided from the COLLAPSED layout and never from the
      // current one: an expanded page shows everything by definition, so asking "is
      // anything hidden right now" would remove the very row the user needs in order to
      // collapse it again. The reserve saturates at kDetailRowsReserve rows and this
      // state always has at least that many action rows, so the answer is the same with
      // and without this row -- it cannot decide its own existence into a loop.
      const bool savedExpanded = blurbExpanded_;
      blurbExpanded_ = false;
      detailLayoutValid_ = false;
      const DetailLayout& collapsed = detailLayout();
      const bool hidden =
          collapsed.factCut || collapsed.blurbCut || (blurbLen() > 0 && collapsed.blurbLines == 0);
      blurbExpanded_ = savedExpanded;
      detailLayoutValid_ = false;
      if (hidden) {
        // First, not last: the collapsed page guarantees only the first
        // kDetailRowsReserve rows, so this is the one row that is always on screen, and
        // an affordance the user has to scroll to find is not an affordance. The label is
        // the section it controls (the blurb's own heading, or "more details" when the
        // book has no blurb and it is the fact column that was cut); the subtitle is the
        // state, so the row reads as an action rather than as a heading.
        const char* label = blurbLen() > 0 ? tr(STR_JJWXC_DETAIL_INTRO) : tr(STR_MORE_DETAILS);
        rows_.insert(rows_.begin(), Row{label, savedExpanded ? tr(STR_HIDE) : tr(STR_SHOW)});
        rowIds_.insert(rowIds_.begin(), jjwxc::PsramString("intro"));
      }
      break;
    }
    case State::DownloadRange: {
      // Presets instead of the old "walk the endpoints one key press at a time"
      // picker: the common cases are one confirm, and the custom case is two
      // keyboard entries rather than N direction-key presses.
      snprintf(sub, sizeof(sub), "%lu", static_cast<unsigned long>(tocSummary_.count));
      rows_.push_back({tr(STR_JJWXC_RANGE_WHOLE), sub});
      rowIds_.push_back("whole");

      snprintf(sub, sizeof(sub), "%d", firstN_);
      rows_.push_back({tr(STR_JJWXC_RANGE_FIRST_N), sub});
      rowIds_.push_back("firstn");

      // "Not cached yet" spans every chapter without a real body, refused ones
      // included. The old Missing-only range is what made a book whose tail was 72
      // purchase stubs offer nothing to do and report itself fully cached.
      if (tocSummary_.hasPending) {
        snprintf(sub, sizeof(sub), "%lu - %lu", static_cast<unsigned long>(tocSummary_.firstPending + 1),
                 static_cast<unsigned long>(tocSummary_.lastPending + 1));
      } else {
        snprintf(sub, sizeof(sub), "%s", tr(STR_JJWXC_ALL_CACHED));
      }
      rows_.push_back({tr(STR_JJWXC_RANGE_UNCACHED), sub});
      rowIds_.push_back("uncached");

      if (tocSummary_.unpurchased > 0) {
        // Re-requesting a recorded refusal is the only way a chapter bought later,
        // on the phone, ever reaches the card -- so it is its own row and says how
        // many. It is also the only preset that re-sends a request the service may
        // answer with a purchase attempt (cacheChapterRange's refusal branch), which
        // is why it is not folded into "uncached".
        snprintf(sub, sizeof(sub), "%lu", static_cast<unsigned long>(tocSummary_.unpurchased));
        rows_.push_back({tr(STR_JJWXC_RETRY_UNPURCHASED), sub});
        rowIds_.push_back("retry");
      }

      if (rangeFrom_ >= 0 && rangeTo_ >= 0) {
        snprintf(sub, sizeof(sub), "%d - %d", rangeFrom_ + 1, rangeTo_ + 1);
      } else {
        sub[0] = '\0';
      }
      rows_.push_back({tr(STR_JJWXC_RANGE_CUSTOM), sub});
      rowIds_.push_back("custom");
      break;
    }
    case State::ChapterList:
      // Capped by kMaxRows. The cache state comes from chapterStates_, filled by the
      // same sink that filled chapters_, so a row never costs a Storage.exists() per
      // frame.
      for (size_t i = 0; i < chapters_.size() && rows_.size() < kMaxRows; ++i) {
        const auto& c = chapters_[i];
        const uint8_t rawState = i < chapterStates_.size() ? chapterStates_[i] : 0;
        const bool haveRange = rangeFrom_ >= 0 && rangeTo_ >= 0;
        const bool inRange =
            haveRange && static_cast<int>(i) >= std::min(rangeFrom_, rangeTo_) &&
            static_cast<int>(i) <= std::max(rangeFrom_, rangeTo_);
        snprintf(sub, sizeof(sub), "%s%lu · %s%s · %lu字", inRange ? "● " : "", static_cast<unsigned long>(i + 1),
                 stateLabel(rawState), c.isVip ? " · VIP" : "", static_cast<unsigned long>(c.size));
        rows_.push_back({c.name, sub});
        // Not std::to_string(): that builds a std::string, whose characters would land
        // in internal RAM -- the exact allocation this container exists to avoid.
        char idBuf[12];
        snprintf(idBuf, sizeof(idBuf), "%lu", static_cast<unsigned long>(c.chapterId));
        rowIds_.push_back(idBuf);
      }
      if (chapters_.size() > kMaxRows) {
        LOG_ERR(kTag, "chapter list truncated: %u chapters, %u rows shown", (unsigned)chapters_.size(),
                (unsigned)kMaxRows);
      }
      break;
    case State::Library:
      for (const auto& b : books_) {
        // readable/remote. A record written before the split has the two equal (see
        // loadNovel()'s compatibility note), so the extra clause simply does not fire.
        const uint32_t blocked = b.packagedChapterCount > b.cachedChapterCount
                                     ? b.packagedChapterCount - b.cachedChapterCount
                                     : 0;
        if (b.remoteChapterCount > 0) {
          snprintf(sub, sizeof(sub), "%s · %lu/%lu", b.author, static_cast<unsigned long>(b.cachedChapterCount),
                   static_cast<unsigned long>(b.remoteChapterCount));
        } else {
          // A zero denominator reads as a bug, so show only what is known.
          snprintf(sub, sizeof(sub), "%s · %lu", b.author, static_cast<unsigned long>(b.cachedChapterCount));
        }
        if (blocked > 0) {
          const size_t used = strlen(sub);
          snprintf(sub + used, sizeof(sub) - used, " · %s%lu", tr(STR_JJWXC_DETAIL_BLOCKED_SHORT),
                   static_cast<unsigned long>(blocked));
        }
        rows_.push_back({b.title, sub});
        rowIds_.push_back(b.novelId);
      }
      break;
    case State::Downloading:
    case State::Message:
      break;
  }
  if (selected_ >= static_cast<int>(rows_.size())) selected_ = rows_.empty() ? 0 : static_cast<int>(rows_.size()) - 1;
  // The rows just changed, so the page's own scroll limit changed with them. Clamping
  // here rather than at each call site is what keeps a stale offset from leaving the user
  // looking at blank panel after a rebuild; it is free outside BookDetail.
  clampDetailScroll();
}

void JjwxcActivity::moveSelection(int delta) {
  if (rows_.empty()) return;
  selected_ = (selected_ + delta + static_cast<int>(rows_.size())) % static_cast<int>(rows_.size());
  ensureVisible();
  requestUpdate();
}

// ---------------------------------------------------------------------------
// Network / SD jobs
// ---------------------------------------------------------------------------

// Brings Wi-Fi up when needed, then runs `job` -- inline if already connected,
// otherwise from the Wi-Fi activity's result callback. Mirrors WeRead's
// connectThen(): the autoConnect flag is what makes WifiSelectionActivity reuse
// the credentials already saved in WifiCredentialStore instead of presenting a
// network picker, so a configured device connects without user interaction.
void JjwxcActivity::withNetwork(std::function<void()> job, const State onCancel) {
  if (transport_.networkReady()) {
    job();
    return;
  }
  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput, true);
  if (!wifi) {
    LOG_ERR(kTag, "OOM: Wi-Fi activity");
    showMessage(tr(STR_JJWXC_NO_WIFI), onCancel);
    return;
  }
  wifiSessionActive_ = true;
  startActivityForResult(std::move(wifi), [this, job, onCancel](const ActivityResult& result) {
    // The child can close on a key edge; arm the release barrier so that same
    // edge cannot also drive this activity.
    waitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
    if (!result.isCancelled && transport_.networkReady()) {
      job();
      return;
    }
    // Back to where the user was, not to the main menu: they backed out of the
    // Wi-Fi page, they did not ask to leave the book.
    showMessage(tr(STR_JJWXC_NO_WIFI), onCancel);
  });
}

bool JjwxcActivity::startJob(std::function<void()> body, const char* busyText, const bool openAfter) {
  if (jobRunning_) return false;
  jobBody_ = std::move(body);
  jobDone_.store(false);
  jobStatus_ = jjwxc::Status::Ok;
  // Without the PSRAM scratch buffer an envelope-shaped response cannot be
  // decoded at all, so every failure of that job is reported as a memory problem
  // rather than as a server one.
  jobFailKind_ = scratch_ != nullptr ? FailKind::Protocol : FailKind::OutOfMemory;
  jobReplacedTarget_ = false;
  jobPackageFailed_ = false;
  jobRangeUnreadable_ = false;
  jobDetailCode_ = 0;
  jobServerMessage_[0] = '\0';
  jobAccountPersisted_.store(false);
  openAfterJob_ = openAfter;
  jobRunning_ = true;
  busyText_ = busyText ? busyText : "";
  // Drop the TLS session BEFORE creating the task: it holds internal-RAM buffers that the
  // handshake inside the job is about to need, and the job then reuses its own session for
  // every request it makes. Cost is one extra handshake (~0.7 s measured) per job.
  transport_.resetSession();

  // The stack goes in PSRAM, and that is the actual fix for a download that reports a
  // network error. Measured on the device, one job task creation followed by one request:
  //
  //   [197645] wolfSSL TLS closed: free=32675 largest=18420        <- UI task, pre-job
  //   [199783] wolfSSL TLS new: host=m.jjwxc.net free=18871 largest=8692
  //   [200653] MEM Free: 8156 MaxAlloc: 5620                       <- handshake took 10,715
  //            ... 40 s of heartbeats, Free pinned at 8156, nothing moving ...
  //   [SecureClient] handshake timeout (auto): last err 2, transport up, free heap 8156
  //
  // Creating the task cost 13,804 bytes of internal RAM and the handshake then needed
  // 10,715 more. At 8,156 free / 5,620 largest wolfSSL could no longer get a buffer -- and
  // it does not fail fast on that, it stalls until the timeout. The abandoned handshake
  // then took DNS and the socket layer down with it: every later request in that session
  // died with `errno 113` and `DNS Failed ... -54`, including to app-cdn.jjwxc.net which
  // had answered minutes earlier, and with 30 KB free. That is why the failure looked like
  // a broken network, why it did not recover, and why opening another book hung too.
  //
  // Every handshake in every captured log that started above ~30 KB free completed; the one
  // that started at 18,871 did not. So the requirement is not "a bigger stack" but "do not
  // spend the internal RAM the handshake is about to need". PSRAM is the obvious place to
  // spend it instead: 4.9 MB free against ~30 KB of internal headroom.
  //
  // CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY is set for readpico, and the framework keeps
  // the TCB in internal RAM itself -- which is the reason to use this API rather than
  // handing xTaskCreateStaticPinnedToCore a heap_caps_malloc'd buffer. Note that the
  // effective stack is kJobStackBytes * sizeof(StackType_t): the allocation and the kernel
  // both scale the depth by sizeof(StackType_t), so the header's "number of bytes" is off by
  // that factor. 48 KB of PSRAM is a deliberate purchase -- it also removes any chance of
  // overflowing on the deepest path here (sfnt walk + AES + in-place GBK transcode), whose
  // true peak was never measured.
  //
  // A PSRAM-stacked task must not write internal flash, since the cache is disabled during
  // a write and the stack would vanish underneath it. That holds: this app touches only the
  // SD card, and there is no NVS, Preferences or esp_flash call anywhere in jjwxc/ or
  // lib/JjwxcApi/.
  BaseType_t ok = pdFAIL;
#ifdef JJWXC_ALLOCATOR_HAS_HEAP_CAPS
  ok = xTaskCreatePinnedToCoreWithCaps(jobTrampoline, "jjwxcJob", kJobStackBytes, this, 1, &jobTask_, 0,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  jobStackInPsram_ = ok == pdPASS;
  if (ok != pdPASS) LOG_ERR(kTag, "PSRAM job stack refused (%d); falling back to internal RAM", (int)ok);
#else
  // Never silent. The last time this branch was reached by accident the cause was a guard
  // macro that Memory.h #undef'd, and the only evidence was ten task creations each
  // reporting "stack in INTERNAL RAM" with no explanation anywhere.
  LOG_ERR(kTag, "no PSRAM stack in this build; job stack must come from internal RAM");
#endif
  // Pinned to core 0 so the UI core keeps yielding and feeding the watchdog.
  if (ok != pdPASS) {
    jobStackInPsram_ = false;
    ok = xTaskCreatePinnedToCore(jobTrampoline, "jjwxcJob", kJobStackBytes, this, 1, &jobTask_, 0);
  }
  if (ok == pdPASS) {
    // Printed so the next log settles where the stack landed and what it cost. Before this
    // change the same point in the flow read free=18871; a stack in PSRAM should leave it
    // near the 32675 the UI task had a moment earlier, which is the range every successful
    // handshake in every captured log started from.
    LOG_INF(kTag, "job task up: stack in %s, free=%u largest=%u", jobStackInPsram_ ? "PSRAM" : "INTERNAL RAM",
            (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  }
  if (ok != pdPASS) {
    jobTask_ = nullptr;
    jobRunning_ = false;
    jobStackInPsram_ = false;
    // Both numbers, because only the pair is diagnostic. This once failed on a device with
    // 25,815 bytes free -- plenty on paper -- and a largest contiguous block of 12,276
    // against a 12,288 requirement: short by twelve bytes, killed by fragmentation rather
    // than exhaustion. Logging only the stack size says "out of memory" and sends the next
    // reader hunting for a leak that is not there.
    LOG_ERR(kTag, "job task creation failed (PSRAM then internal): need %u, free=%u largest=%u",
            (unsigned)kJobStackBytes, (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    return false;
  }
  // The busy page replaces whatever was on screen, so the job owns the display
  // from here on; loop() gates every other input while it is up.
  busyScreen_ = true;
  requestUpdate();
  return true;
}

bool JjwxcActivity::launchJob(std::function<void()> body, const char* busyText, const bool openAfter) {
  if (startJob(std::move(body), busyText, openAfter)) return true;
  // startJob() failed, so jobRunning_ is false and pollJob() will never run:
  // leaving busyScreen_ up here would strand the user on a page with no way out.
  // A task-creation failure means the 12 KB internal-RAM stack was not
  // available, which is a memory condition, not a server one.
  busyScreen_ = false;
  LOG_ERR(kTag, "job launch failed for %s", jobWhat_.c_str());
  showMessage(tr(STR_JJWXC_JOB_START_FAILED), returnState_);
  return false;
}

void JjwxcActivity::runJobBody() {
  if (jobBody_) jobBody_();
}

void JjwxcActivity::signalJobDone() { jobDone_.store(true); }

void JjwxcActivity::reapJob() {
  if (jobTask_) {
    // Must match how the task was created. A task made with xTaskCreatePinnedToCoreWithCaps
    // owns a heap_caps-allocated stack that plain vTaskDelete() will not free -- it treats
    // the stack as caller-owned -- so every job would leak 48 KB of PSRAM. Deleting from
    // here (the UI task) rather than from the job itself is also what the API asks for.
    if (jobStackInPsram_) {
      vTaskDeleteWithCaps(jobTask_);
    } else {
      vTaskDelete(jobTask_);
    }
    jobTask_ = nullptr;
    jobStackInPsram_ = false;
  }
  jobRunning_ = false;
  busyScreen_ = false;
  jobDone_.store(false);
  // Whatever the job cost, give the user a bounded window to see the result
  // before the inactivity timer can sleep the device.
  sleepHoldoffUntil_ = millis() + kSleepHoldoffMs;
}

void JjwxcActivity::stopJob() {
  if (!jobRunning_) return;
  // The job holds no locks, so waiting for it to notice jobCancel_ is enough.
  jobCancel_.store(true);
  const uint32_t deadline = millis() + kJobStopTimeoutMs;
  while (!jobDone_.load() && millis() < deadline) {
    delay(20);
  }
  if (!jobDone_.load()) {
    // A blocking TLS read can outlast the deadline. reapJob() deletes the task
    // either way, so it can no longer touch this activity or scratch_ once
    // onExit() frees them. Whatever it held inside the HTTP client dies with it,
    // which is why onExit() also drops the session.
    LOG_ERR(kTag, "job did not stop within %ums; deleting task", (unsigned)kJobStopTimeoutMs);
  }
  jobCancel_.store(false);
  reapJob();
}

void JjwxcActivity::pollJob() {
  if (!jobRunning_ || !jobDone_.load()) return;
  reapJob();
  // Published by the login job; ordered after jobDone_, which is what makes the
  // flag safe to read here.
  applyPersistedAccount();
  const bool cancelled = jobCancel_.exchange(false);
  const State after = jobNextState_;
  const bool openAfter = openAfterJob_;
  openAfterJob_ = false;

  const bool wasCache = jobWasCache_;
  jobWasCache_ = false;
  cacheMode_ = CacheMode::Incremental;

  if (cancelled) {
    // Keep what the stream already delivered instead of discarding it: a
    // cancelled shelf, search or catalogue fetch still has usable rows, and a
    // cancelled download keeps every chapter that reached the card. Landing a
    // cancelled download back on the chapter list is deliberate -- its per-chapter
    // states were updated in place, so the list itself is the report of what got
    // cached, and the busy page already said "cancelled" the moment Back was
    // pressed.
    const size_t streamed = after == State::Shelf           ? shelf_.size()
                            : after == State::SearchResults ? search_.size()
                            : after == State::ChapterList   ? chapters_.size()
                                                            : 0;
    if (streamed > 0) {
      enter(after);
      return;
    }
    showMessage(tr(STR_JJWXC_CANCELLED), returnState_);
    return;
  }
  if (needDeviceCode_) {
    needDeviceCode_ = false;
    if (deviceCodeSent_) {
      // The service asked for a code again after we sent one and the user typed it
      // in. Sending another would email them once per attempt with no way out, so
      // stop and report. Whatever 6018 really means, it is not satisfied by the
      // code we just supplied, and guessing again is not free.
      LOG_ERR(kTag, "verification code rejected or still required (code=%ld); not sending another", jobDetailCode_);
      fail(jjwxc::Status::NeedDeviceCode);
      return;
    }
    deviceCodeSent_ = true;
    const std::string checkType = pendingCheckType_.empty() ? std::string("email") : pendingCheckType_;
    // Ask the server to send the code, then collect it on the keyboard.
    jobWhat_ = tr(STR_JJWXC_DEVICE_CODE);
    jobNextState_ = State::Account;
    returnState_ = State::Account;
    // promptDeviceCode() is issued once the send job reports back.
    pendingPromptDeviceCode_ = true;
    launchJob(
        [this, checkType] {
          if (!ensureWapSession() || scratch_ == nullptr || scratchCap_ < kWapFormBytes + 4096) {
            jobStatus_ = jjwxc::Status::TooLarge;
            jobFailKind_ = FailKind::OutOfMemory;
            return;
          }
          // WAP asks with a GET carrying checktype/username in the query; the App API
          // used a POST. Same backend, different shape, and the answer is still that
          // backend's JSON envelope -- so parseDeviceCode() reads it unchanged, and
          // with it the rule that success here is code 200 rather than 0.
          BufferCollector col{reinterpret_cast<char*>(scratch_), 4096, 0, false};
          const int http = jjwxc::wapRequestDeviceCode(*wap_, accountName_.c_str(), checkType.c_str(), &collectBuffer,
                                                       &col);
          if (http < 0) {
            jobStatus_ = jjwxc::Status::Network;
            jobDetailCode_ = http;
            LOG_ERR(kTag, "getDeviceSecurityCode transport error %d", http);
            return;
          }
          if (col.overflow) {
            jobStatus_ = jjwxc::Status::TooLarge;
            LOG_ERR(kTag, "getDeviceSecurityCode answer exceeded %u bytes", (unsigned)col.cap);
            return;
          }
          jjwxc::DeviceCodeResult res;
          if (!jjwxc::parseDeviceCode(col.buf, col.len, res)) {
            jobStatus_ = jjwxc::Status::Protocol;
            jobDetailCode_ = http;
            LOG_ERR(kTag, "getDeviceSecurityCode answer did not parse (http=%d, %u bytes)", http, (unsigned)col.len);
            return;
          }
          jobStatus_ = res.status;
          // Same rule as the login path: the mapped status is lossy and the service's
          // own sentence is the only account of what it actually objected to.
          snprintf(jobServerMessage_, sizeof(jobServerMessage_), "%s", res.message);
          if (jobStatus_ != jjwxc::Status::Ok) {
            LOG_ERR(kTag, "getDeviceSecurityCode -> %s http=%d message='%s'", jjwxc::statusText(jobStatus_), http,
                    res.message);
          }
        },
        tr(STR_JJWXC_SENDING_CODE));
    return;
  }
  if (pendingPromptDeviceCode_) {
    pendingPromptDeviceCode_ = false;
    if (jobStatus_ != jjwxc::Status::Ok) {
      fail(jobStatus_);
      return;
    }
    promptDeviceCode();
    return;
  }
  // A packaging failure is not a protocol status, so it gets its own wording: the
  // chapters are on the card and only the assembly step failed, which tells the
  // user a retry is cheap.
  if (jobPackageFailed_) {
    jobPackageFailed_ = false;
    LOG_ERR(kTag, "%s -> packaging failed", jobWhat_.c_str());
    showMessage(tr(STR_JJWXC_EPUB_FAILED), returnState_, jobWhat_);
    return;
  }
  if (jobStatus_ != jjwxc::Status::Ok) {
    fail(jobStatus_);
    return;
  }
  if (openAfter && !dlPath_.empty()) {
    if (jobRangeUnreadable_) {
      // "Cache and read this chapter" was aimed at a chapter this account cannot
      // read. The book was still packaged -- every other cached chapter belongs in
      // it -- but opening it would drop the reader into a document that does not
      // contain what they asked for, so say what happened instead.
      jobRangeUnreadable_ = false;
      jobTargetSpine_ = -1;
      showMessage(tr(STR_JJWXC_ERR_PURCHASE), returnState_, jobWhat_);
      return;
    }
    // The EPUB is complete and closed, so hand it to the reader instead of
    // entering a list state. One artefact per novel means this is the same file a
    // whole-book cache produces. jobTargetSpine_ is what makes "read this chapter"
    // land on that chapter: without it the reader restores progress.bin, so a tap
    // on chapter 50 of a book last read at chapter 120 reopened chapter 120.
    if (jobTargetSpine_ >= 0) writeReaderSpineTarget(dlPath_, static_cast<uint32_t>(jobTargetSpine_));
    jobTargetSpine_ = -1;
    handOffToReader(dlPath_);
    return;
  }
  jobRangeUnreadable_ = false;
  jobTargetSpine_ = -1;
  jobNextState_ = State::Menu;
  if (wasCache) {
    showMessage(cacheSummary(), after, jobWhat_);
    return;
  }
  enter(after);
}

// ---- individual jobs -------------------------------------------------------

bool JjwxcActivity::onWapShelfEntry(void* ctx, const jjwxc::WapShelfEntry& e, size_t index) {
  // WapShelfEntry is a redeclaration of ShelfEntry with the same layout. The asserts
  // are here rather than in the header because this is the only place both types are
  // visible together: JjwxcWapShelf.h deliberately does not include JjwxcProtocol.h,
  // which would drag the JSON SAX library into every host test of the shelf parser.
  static_assert(sizeof(jjwxc::WapShelfEntry) == sizeof(jjwxc::ShelfEntry), "WAP shelf entry layout drifted");
  static_assert(offsetof(jjwxc::WapShelfEntry, novelId) == offsetof(jjwxc::ShelfEntry, novelId), "novelId offset");
  static_assert(offsetof(jjwxc::WapShelfEntry, novelName) == offsetof(jjwxc::ShelfEntry, novelName), "novelName offset");
  static_assert(offsetof(jjwxc::WapShelfEntry, authorName) == offsetof(jjwxc::ShelfEntry, authorName),
                "authorName offset");
  static_assert(offsetof(jjwxc::WapShelfEntry, coverUrl) == offsetof(jjwxc::ShelfEntry, coverUrl), "coverUrl offset");
  static_assert(offsetof(jjwxc::WapShelfEntry, lastChapterName) == offsetof(jjwxc::ShelfEntry, lastChapterName),
                "lastChapterName offset");
  static_assert(offsetof(jjwxc::WapShelfEntry, chapterCount) == offsetof(jjwxc::ShelfEntry, chapterCount),
                "chapterCount offset");
  static_assert(offsetof(jjwxc::WapShelfEntry, lastChapterId) == offsetof(jjwxc::ShelfEntry, lastChapterId),
                "lastChapterId offset");
  static_assert(offsetof(jjwxc::WapShelfEntry, lastChapterTime) == offsetof(jjwxc::ShelfEntry, lastChapterTime),
                "lastChapterTime offset");
  static_assert(offsetof(jjwxc::WapShelfEntry, renewStatus) == offsetof(jjwxc::ShelfEntry, renewStatus),
                "renewStatus offset");
  static_assert(std::is_trivially_copyable<jjwxc::WapShelfEntry>::value, "WapShelfEntry must stay trivially copyable");

  jjwxc::ShelfEntry copy;
  memcpy(&copy, &e, sizeof(copy));
  return onShelfEntry(ctx, copy, index);
}

jjwxc::Status JjwxcActivity::fetchWapShelf() {
  if (!ensureWapSession()) {
    jobFailKind_ = FailKind::OutOfMemory;
    return jjwxc::Status::TooLarge;
  }
  if (scratch_ == nullptr || scratchCap_ < kWapPageRawCap + 32 * 1024) {
    LOG_ERR(kTag, "scratch too small for a WAP shelf page (%u bytes)", (unsigned)scratchCap_);
    jobFailKind_ = FailKind::OutOfMemory;
    return jjwxc::Status::TooLarge;
  }
  wap_->setNowUnix(cookieClock());

  auto* page = reinterpret_cast<char*>(scratch_);
  size_t collected = 0;
  uint32_t requested = 1;

  for (int hop = 0; hop < kMaxShelfPages; ++hop) {
    if (jobCancel_.load()) return jjwxc::Status::Cancelled;

    char url[128];
    const int n = snprintf(url, sizeof(url), "%s/my/fav?p=%u", jjwxc::kWapHost, (unsigned)requested);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(url)) return jjwxc::Status::Protocol;

    BufferCollector col{page, kWapPageRawCap, 0, false};
    // maxRedirects stays 0 on purpose. A dead sid answers 302 -> /my/login, and
    // following it would hand back a login page that parses as an empty shelf -- so
    // "no books" and "signed out" would become the same screen.
    jjwxc::WapOptions opt;
    jjwxc::WapResponse res;
    const int http = wap_->get(url, opt, &collectBuffer, &col, res);
    if (http < 0) {
      jobDetailCode_ = http;
      LOG_ERR(kTag, "shelf request failed (%d) url=%.60s", http, url);
      return jjwxc::Status::Network;
    }
    if (res.sawRedirect) {
      LOG_ERR(kTag, "shelf redirected to %.80s -- the session is dead", res.location);
      return jjwxc::Status::NeedLogin;
    }
    if (http != 200) {
      jobDetailCode_ = http;
      LOG_ERR(kTag, "shelf page %u returned %d", (unsigned)requested, http);
      return jjwxc::Status::Server;
    }
    if (col.overflow) {
      LOG_ERR(kTag, "shelf page %u exceeded %u bytes", (unsigned)requested, (unsigned)kWapPageRawCap);
      return jjwxc::Status::TooLarge;
    }
    if (col.len == 0) return jjwxc::Status::EmptyResult;
    page[col.len] = '\0';

    // The page is GB18030 and the parser wants UTF-8. transcodeGbkInPlace writes into
    // the same buffer, which is why the collection cap is well under scratchCap_.
    size_t textLen = col.len;
    const auto enc = txt_encoding::detect(reinterpret_cast<const uint8_t*>(page), col.len, true);
    if (enc == txt_encoding::Encoding::Gbk) {
      const auto conv =
          txt_encoding::transcodeGbkInPlace(reinterpret_cast<uint8_t*>(page), col.len, scratchCap_, true);
      if (conv.rawLength == 0 || conv.utf8Length == 0) {
        LOG_ERR(kTag, "shelf page %u would not transcode (%u raw bytes)", (unsigned)requested, (unsigned)col.len);
        return jjwxc::Status::Protocol;
      }
      textLen = conv.utf8Length;
      page[textLen] = '\0';
    }

    jjwxc::WapShelfPage pager;
    // `requested` is passed rather than left to the parser: the caller knows what it
    // asked for, while the highlighted pager entry has only ever been observed on one
    // capture. Without it an undetectable current page forces next=0 and the walk ends
    // at page one.
    const size_t got = jjwxc::parseWapShelf(page, textLen, &onWapShelfEntry, this, &pager, requested);
    collected += got;
    LOG_INF(kTag, "shelf page %u: %u books, pager current=%u next=%u max=%u (%u bytes, gbk=%d)", (unsigned)requested,
            (unsigned)got, (unsigned)pager.current, (unsigned)pager.next, (unsigned)pager.max, (unsigned)col.len,
            (int)(enc == txt_encoding::Encoding::Gbk));

    if (jobCancel_.load()) return jjwxc::Status::Cancelled;
    if (pager.next == 0 || pager.next <= requested) break;
    if (collected >= kMaxRows) {
      LOG_INF(kTag, "shelf stopped at %u books (kMaxRows=%u)", (unsigned)collected, (unsigned)kMaxRows);
      break;
    }
    requested = pager.next;
  }

  if (collected == 0) {
    // Not an error worth a popup on its own terms -- an account with no favourites is
    // a legitimate state -- but EmptyResult is what the existing UI already words.
    return jjwxc::Status::EmptyResult;
  }
  return jjwxc::Status::Ok;
}

namespace {

// Scans for the per-session watermark font's name, which is what the outline-hash
// table is keyed against. The shape is fixed: `jjwxcfont_` plus five lowercase
// alphanumerics, observed identical across every capture and every chapter.
bool findWapFontName(const char* page, size_t len, char* out, size_t outCap) {
  static const char kPrefix[] = "jjwxcfont_";
  constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
  constexpr size_t kSuffixLen = 5;
  if (outCap < kPrefixLen + kSuffixLen + 1) return false;
  for (size_t i = 0; i + kPrefixLen + kSuffixLen <= len; ++i) {
    if (memcmp(page + i, kPrefix, kPrefixLen) != 0) continue;
    bool ok = true;
    for (size_t k = 0; k < kSuffixLen; ++k) {
      const char c = page[i + kPrefixLen + k];
      const bool valid = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z');
      if (!valid) {
        ok = false;
        break;
      }
    }
    if (!ok) continue;
    memcpy(out, page + i, kPrefixLen + kSuffixLen);
    out[kPrefixLen + kSuffixLen] = '\0';
    return true;
  }
  return false;
}

// Bounded byte search. memmem() is a GNU extension and is not declared by the newlib
// this project builds against, which is the same reason the repo carries its own
// civil-from-days conversion instead of timegm().
const uint8_t* findBytes(const uint8_t* hay, size_t hayLen, const char* needle) {
  const size_t nl = strlen(needle);
  if (nl == 0 || nl > hayLen) return nullptr;
  for (size_t i = 0; i + nl <= hayLen; ++i) {
    if (memcmp(hay + i, needle, nl) == 0) return hay + i;
  }
  return nullptr;
}

// Backs jjwxc::PuaLookup with the map the font parser built. Returning 0 for an
// unmapped code point is deliberate and load-bearing: wapPageToText counts those and
// reports them, so a font whose glyph set is not in the shipped table fails loudly
// instead of quietly putting a box or a wrong character into the book.
size_t puaLookupFromMap(void* ctx, uint32_t codePoint, char out[4]) {
  const auto* map = static_cast<const jjwxc::PuaMap*>(ctx);
  if (map == nullptr) return 0;
  const jjwxc::PuaEntry* e = map->find(codePoint);
  if (e == nullptr || e->utf8Len == 0) return 0;
  memcpy(out, e->utf8, e->utf8Len);
  return e->utf8Len;
}

}  // namespace

jjwxc::Status JjwxcActivity::fetchWapVipChapter(const char* novelId, const uint32_t chapterId,
                                                jjwxc::ChapterMeta& meta, jjwxc::TextSink onText, void* textCtx) {
  meta = jjwxc::ChapterMeta{};
  if (novelId == nullptr || novelId[0] == '\0' || chapterId == 0 || onText == nullptr) return jjwxc::Status::Protocol;
  if (!ensureWapSession()) {
    jobFailKind_ = FailKind::OutOfMemory;
    return jjwxc::Status::TooLarge;
  }
  if (scratch_ == nullptr || scratchCap_ < kWapVipScratchBytes) {
    LOG_ERR(kTag, "scratch too small for the WAP VIP chain: have %u, need %u", (unsigned)scratchCap_,
            (unsigned)kWapVipScratchBytes);
    jobFailKind_ = FailKind::OutOfMemory;
    return jjwxc::Status::TooLarge;
  }
  wap_->setNowUnix(cookieClock());

  uint8_t* pageSlice = scratch_;
  uint8_t* fontSlice = scratch_ + kWapPageSlice;
  uint8_t* workSlice = fontSlice + kWapFontSlice;
  uint8_t* bodySlice = workSlice + kWapWorkSlice;
  uint8_t* textSlice = bodySlice + kWapBodySlice;
  auto* mapSlice = reinterpret_cast<jjwxc::PuaMap*>(textSlice + kWapTextSlice);

  char url[128];
  const int n = snprintf(url, sizeof(url), "%s/vip/%s/%lu", jjwxc::kWapHost, novelId, (unsigned long)chapterId);
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(url)) return jjwxc::Status::Protocol;

  BufferCollector col{reinterpret_cast<char*>(pageSlice), kWapPageRawCap, 0, false};
  // maxRedirects stays 0. The VIP path's dead-session answer is NOT always a redirect
  // (see below), and following one would hand back a login page that the decrypt chain
  // would then report as a malformed chapter.
  jjwxc::WapOptions opt;
  jjwxc::WapResponse res;
  // Diagnostics for the failure paths below. "Progress stuck at 0%, then 网络错误" is
  // unactionable as reported: it does not say which of the two requests this chapter
  // makes failed, how long it took, or whether the session was even attached. Every
  // failure path now says all three, because a 45 s transport timeout retried once is
  // 90 s of a frozen progress bar with nothing on screen to explain it.
  const uint32_t t0 = millis();
  const auto failInfo = [&](const char* stage, int code) {
    LOG_ERR(kTag, "VIP ch %lu %s failed: code=%d after %lums cookie=%uB%s url=%.100s", (unsigned long)chapterId, stage,
            code, (unsigned long)(millis() - t0), (unsigned)strlen(wapIo_->cookie),
            res.cookieHeaderTruncated ? " TRUNCATED" : "", res.finalUrl);
  };
  const int http = wap_->get(url, opt, &collectBuffer, &col, res);
  if (http < 0) {
    jobDetailCode_ = http;
    failInfo("page request", http);
    return jjwxc::Status::Network;
  }
  if (res.cookieHeaderTruncated) {
    // buildHeader() stops at the first cookie that does not fit, so a truncated header
    // may be missing sid entirely -- which the server answers as an anonymous request.
    // Loud, because every symptom downstream of it looks like something else.
    LOG_ERR(kTag, "VIP ch %lu: cookie header hit the %u-byte cap; the session may not have been sent",
            (unsigned long)chapterId, (unsigned)jjwxc::WapIo::kCookieCap);
  }
  if (res.sawRedirect) {
    // Classified in the library, not here, so a host test can pin it: this exact rule
    // was guessed wrong once already, and the wrong guess aborted a whole-book download
    // at the first unpurchased chapter while telling the user to sign in again.
    const auto meaning = jjwxc::wapClassifyChapterRedirect(res.location);
    switch (meaning) {
      case jjwxc::WapRedirectMeaning::Purchase:
        // 302 -> /buy/<novelId>/<chapterId>. The service named the chapter, not the
        // credential, so this is per-chapter: stub it and carry on. WAP does not
        // auto-purchase -- it just sends you to the purchase page.
        LOG_INF(kTag, "VIP chapter %lu is not purchased (%.80s)", (unsigned long)chapterId, res.location);
        return jjwxc::Status::PurchaseRequired;
      case jjwxc::WapRedirectMeaning::SessionDead:
        LOG_ERR(kTag, "VIP chapter %lu redirected to the login page -- the session is dead", (unsigned long)chapterId);
        return jjwxc::Status::NeedLogin;
      case jjwxc::WapRedirectMeaning::Unknown:
      default:
        // A shape nobody has observed. Reporting it as "not purchased" would silently
        // fill a book with placeholders; reporting it as a dead session would send the
        // user to log in for nothing. Say what actually happened.
        LOG_ERR(kTag, "VIP chapter %lu redirected somewhere unrecognised: %.120s", (unsigned long)chapterId,
                res.location);
        return jjwxc::Status::Protocol;
    }
  }
  if (http != 200) {
    jobDetailCode_ = http;
    return jjwxc::Status::Server;
  }
  if (col.overflow) {
    LOG_ERR(kTag, "VIP chapter %lu page exceeded %u bytes", (unsigned long)chapterId, (unsigned)kWapPageRawCap);
    return jjwxc::Status::TooLarge;
  }
  if (col.len == 0) return jjwxc::Status::EmptyResult;
  pageSlice[col.len] = '\0';

  size_t pageLen = col.len;
  const bool wasGbk = txt_encoding::detect(pageSlice, col.len, true) == txt_encoding::Encoding::Gbk;
  if (wasGbk) {
    // In place, so the slice has to hold the raw page and its UTF-8 form at once --
    // which is what kWapPageSlice is sized for and why the collection cap is far below it.
    const auto conv = txt_encoding::transcodeGbkInPlace(pageSlice, col.len, kWapPageSlice, true);
    if (conv.rawLength == 0 || conv.utf8Length == 0) {
      LOG_ERR(kTag, "VIP chapter %lu would not transcode (%u raw bytes)", (unsigned long)chapterId, (unsigned)col.len);
      return jjwxc::Status::Protocol;
    }
    pageLen = conv.utf8Length;
    pageSlice[pageLen] = '\0';
  }

  jjwxc::WapVars vars;
  if (!jjwxc::parseWapVars(reinterpret_cast<const char*>(pageSlice), pageLen, vars)) {
    // No contentvars means there is no body to decrypt. Two causes, and telling them
    // apart matters: one is recoverable by signing in again, the other is not.
    //
    // Measured anonymously (so nothing could be charged): GET /vip/<nid>/<cid> with no
    // cookie answers HTTP 200 -- NOT a redirect -- with a 10,240-byte login page whose
    // one stable ASCII marker is a login link carrying the requested URL back as its
    // referer. Everything else with no contentvars is treated as "not readable".
    if (findBytes(pageSlice, pageLen, "/my/login?referer=") != nullptr) {
      LOG_ERR(kTag, "VIP chapter %lu: the service answered with a login page (%u bytes)", (unsigned long)chapterId,
              (unsigned)col.len);
      return jjwxc::Status::NeedLogin;
    }
    // NOT probed against a live unpurchased chapter: requesting one through the App API
    // was measured to trigger the account's own server-side auto-purchase (code 1013,
    // "余额不足"), and whether WAP does the same is unknown. Spending the user's money
    // to learn the shape of an error page is not a trade worth making, so this branch is
    // reasoned from "there is no body here" rather than matched against observed text.
    LOG_INF(kTag, "VIP chapter %lu has no contentvars (%u bytes, gbk=%d) -- treating as not readable",
            (unsigned long)chapterId, (unsigned)col.len, (int)wasGbk);
    return jjwxc::Status::PurchaseRequired;
  }

  char fontName[24] = {};
  if (!findWapFontName(reinterpret_cast<const char*>(pageSlice), pageLen, fontName, sizeof(fontName))) {
    // A VIP page always names its watermark font. Without one there is no way to
    // resolve the PUA code points, and emitting them raw would put boxes in the book.
    LOG_ERR(kTag, "VIP chapter %lu names no watermark font", (unsigned long)chapterId);
    return jjwxc::Status::Protocol;
  }

  char fontUrl[160];
  const int fn = snprintf(fontUrl, sizeof(fontUrl), "https://static.jjwxc.net/tmp/fonts/%s.ttf?h=m.jjwxc.net", fontName);
  if (fn <= 0 || static_cast<size_t>(fn) >= sizeof(fontUrl)) return jjwxc::Status::Protocol;

  BufferCollector fontCol{reinterpret_cast<char*>(fontSlice), kWapFontSlice - 1, 0, false};
  jjwxc::WapOptions fontOpt;
  jjwxc::WapResponse fontRes;
  const uint32_t tFont = millis();
  const int fontHttp = wap_->get(fontUrl, fontOpt, &collectBuffer, &fontCol, fontRes);
  if (fontHttp < 0 || fontHttp != 200 || fontCol.len == 0 || fontCol.overflow) {
    // This is a SECOND host (static.jjwxc.net), so it costs a fresh TLS handshake and a
    // host switch on the shared session. Naming the stage matters: a timeout here looks
    // identical to one on the page request unless the log says which.
    LOG_ERR(kTag, "VIP ch %lu font %s failed: http=%d bytes=%u overflow=%d after %lums (total %lums) url=%.100s",
            (unsigned long)chapterId, fontName, fontHttp, (unsigned)fontCol.len, (int)fontCol.overflow,
            (unsigned long)(millis() - tFont), (unsigned long)(millis() - t0), fontRes.finalUrl);
    return fontHttp < 0 ? jjwxc::Status::Network : jjwxc::Status::Protocol;
  }

  new (mapSlice) jjwxc::PuaMap();
  jjwxc::FontMapResult fm;
  if (!jjwxc::buildPuaMap(fontSlice, fontCol.len, *mapSlice, fm)) {
    // Reported, never papered over: this means the site changed the glyph set and the
    // shipped 200-row outline table no longer covers it, which needs a firmware update
    // rather than a retry. A partial map would put wrong characters in the book.
    LOG_ERR(kTag, "font %s: status=%d pua=%u resolved=%u unresolved=%u tableRows=%u", fontName, (int)fm.status,
            (unsigned)fm.puaCount, (unsigned)fm.resolved, (unsigned)fm.unresolved,
            (unsigned)jjwxc::glyphTableSize());
    return jjwxc::Status::Decrypt;
  }

  jjwxc::WapBuffers bufs;
  bufs.work = reinterpret_cast<char*>(workSlice);
  bufs.workCap = kWapWorkSlice;
  bufs.body = reinterpret_cast<char*>(bodySlice);
  // The CSS displacement step INSERTS text, so the fragment buffer needs slack beyond
  // the decrypted length -- measured at 36 bytes for one span, and a few hundred bytes
  // covers a whole chapter. The slice is far larger than the fragment, so it has it.
  bufs.bodyCap = kWapBodySlice;
  bufs.text = reinterpret_cast<char*>(textSlice);
  bufs.textCap = kWapTextSlice;

  const jjwxc::WapResult wr = jjwxc::wapPageToText(reinterpret_cast<const char*>(pageSlice), pageLen,
                                                  &puaLookupFromMap, mapSlice, bufs);
  if (wr.status != jjwxc::WapStatus::Ok) {
    // JsVerMismatch is the one worth distinguishing: it means the service changed the
    // algorithm and no amount of retrying will help, so the user should be told to
    // upgrade rather than to try again.
    LOG_ERR(kTag, "VIP chapter %lu decode failed: %s (pageJsVer='%s', pua=%u unresolved=%u)",
            (unsigned long)chapterId, jjwxc::wapStatusText(wr.status), wr.pageJsVer, (unsigned)wr.puaTotal,
            (unsigned)wr.puaUnresolved);
    if (wr.status == jjwxc::WapStatus::JsVerMismatch) {
      snprintf(jobServerMessage_, sizeof(jobServerMessage_), "jsver=%s", wr.pageJsVer);
      return jjwxc::Status::BadVersion;
    }
    if (wr.status == jjwxc::WapStatus::Buffer) return jjwxc::Status::TooLarge;
    return wr.status == jjwxc::WapStatus::MissingVars ? jjwxc::Status::PurchaseRequired : jjwxc::Status::Decrypt;
  }
  if (wr.puaUnresolved != 0) {
    // The chain reports Ok with unresolved code points counted; emitting them would put
    // characters in the book that no one can verify. Refuse instead.
    LOG_ERR(kTag, "VIP chapter %lu left %u of %u watermark code points unresolved", (unsigned long)chapterId,
            (unsigned)wr.puaUnresolved, (unsigned)wr.puaTotal);
    return jjwxc::Status::Decrypt;
  }
  if (wr.textLen == 0) return jjwxc::Status::EmptyResult;

  // Emitted only once the whole chain has succeeded, so a rejected chapter can never
  // leak partial bytes into the book. That is a stronger guarantee than the App API
  // path gives, where `content` can arrive before the reply's own `code` does.
  if (!onText(textCtx, reinterpret_cast<const char*>(textSlice), wr.textLen)) {
    return jjwxc::Status::Cancelled;
  }
  meta.textBytes = wr.textLen;
  meta.isVip = true;
  // One line per chapter is too chatty for a 200-chapter download, but the FIRST
  // success is worth seeing in full: it is the only place the whole chain's sizes and
  // cost are visible together, and it is what distinguishes "the chain works and
  // chapter 40 is different" from "the chain has never worked".
  if (!vipChainProven_) {
    vipChainProven_ = true;
    LOG_INF(kTag, "VIP chain ok: ch %lu page=%uB gbk=%d font=%s(%uB) text=%uB pua=%u/%u in %lums",
            (unsigned long)chapterId, (unsigned)col.len, (int)wasGbk, fontName, (unsigned)fontCol.len,
            (unsigned)wr.textLen, (unsigned)wr.puaTotal - (unsigned)wr.puaUnresolved, (unsigned)wr.puaTotal,
            (unsigned long)(millis() - t0));
  }
  // The page's own contentvars carry a chapterid, so this is the SERVER's answer to
  // "which chapter did I just give you", not an echo of what we asked for -- which is
  // what makes the caller's mismatch gate meaningful on this path rather than vacuous.
  meta.chapterId = vars.chapterId;
  // meta.size stays 0 on purpose: the WAP page carries no chapter size, and the
  // catalogue already supplied one. A 0 here must not overwrite it -- the caller only
  // copies non-zero values, and that rule is what keeps cache invalidation working.
  return jjwxc::Status::Ok;
}

void JjwxcActivity::loadShelf() {
  if (!haveSession()) {
    showMessage(tr(STR_JJWXC_NEED_LOGIN), State::Menu);
    return;
  }
  withNetwork([this] {
    jobWhat_ = tr(STR_JJWXC_SHELF);
    jobNextState_ = State::Shelf;
    // A failed request must not cost the user the shelf they already had, so the
    // vector is only cleared once the first entry of the new response arrives
    // (onShelfEntry). WeRead follows the same rule: it swaps in a result only
    // when the fetch completed.
    returnState_ = shelf_.empty() ? State::Menu : State::Shelf;
    launchJob(
        [this] {
          jobStatus_ = fetchWapShelf();
        },
        tr(STR_JJWXC_LOADING));
  });
}

bool JjwxcActivity::onShelfEntry(void* ctx, const jjwxc::ShelfEntry& e, size_t) {
  auto* self = static_cast<JjwxcActivity*>(ctx);
  if (self->jobCancel_.load()) return false;
  // Only the worker task touches shelf_ while a job runs: loop() returns early on
  // busyScreen_ and rebuildRows() never sees State::Shelf until pollJob() enters
  // it, so this needs no lock. jobReplacedTarget_ is written here and reset by
  // startJob() on the UI task before the task is created.
  if (!self->jobReplacedTarget_) {
    self->shelf_.clear();
    self->jobReplacedTarget_ = true;
  }
  if (self->shelf_.size() < kMaxRows) self->shelf_.push_back(e);
  return true;
}

void JjwxcActivity::promptSearchKeyword() {
  // Anonymous: /search needs no sid and no token, so unlike the shelf this must NOT be
  // gated on haveSession(). Gating it would send a signed-out user to a login page for a
  // request that never carried a credential in the first place.
  const auto handler = [this](const ActivityResult& result) {
    waitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
    if (result.isCancelled) {
      enter(State::Menu);
      return;
    }
    const auto& kb = std::get<KeyboardResult>(result.data);
    keyword_ = kb.text;
    if (keyword_.empty()) {
      enter(State::Menu);
      return;
    }
    runSearch();
  };
  startActivityForResultWith<KeyboardEntryActivity>(handler, tr(STR_JJWXC_SEARCH_HINT), keyword_, 24,
                                                      InputType::Text);
}

void JjwxcActivity::runSearch() {
  withNetwork([this] {
    jobWhat_ = tr(STR_JJWXC_SEARCH);
    jobNextState_ = State::SearchResults;
    // Same rule as the shelf: a failed search must not discard the previous results.
    returnState_ = search_.empty() ? State::Menu : State::SearchResults;
    launchJob(
        [this] {
          jobStatus_ = fetchWapSearch();
        },
        tr(STR_JJWXC_LOADING));
  });
}

// parseWapSearch emits WapShelfEntry because the search row is a subset of the shelf row;
// the results list holds SearchItem. Three fields exist on both, and the other three
// SearchItem members (sizeText, introShort, isVipMonth) are not on this page at all, so
// they stay empty rather than being invented.
bool JjwxcActivity::onSearchEntryAdapter(void* ctx, const jjwxc::WapShelfEntry& e, size_t index) {
  jjwxc::SearchItem item;
  snprintf(item.novelId, sizeof(item.novelId), "%s", e.novelId);
  snprintf(item.novelName, sizeof(item.novelName), "%s", e.novelName);
  snprintf(item.authorName, sizeof(item.authorName), "%s", e.authorName);
  return onSearchEntry(ctx, item, index);
}

jjwxc::Status JjwxcActivity::fetchWapSearch() {
  if (!ensureWapSession()) {
    jobFailKind_ = FailKind::OutOfMemory;
    return jjwxc::Status::TooLarge;
  }
  if (scratch_ == nullptr || scratchCap_ < kWapPageRawCap + 32 * 1024) {
    LOG_ERR(kTag, "scratch too small for a WAP search page (%u bytes)", (unsigned)scratchCap_);
    jobFailKind_ = FailKind::OutOfMemory;
    return jjwxc::Status::TooLarge;
  }
  wap_->setNowUnix(cookieClock());

  char encoded[96];
  if (jjwxc::wapUrlEncode(keyword_.c_str(), keyword_.size(), encoded, sizeof(encoded)) == 0) {
    LOG_ERR(kTag, "search keyword would not fit the encoded cap (%u bytes)", (unsigned)keyword_.size());
    return jjwxc::Status::Protocol;
  }

  auto* page = reinterpret_cast<char*>(scratch_);
  size_t collected = 0;
  uint32_t requested = 1;

  for (int hop = 0; hop < kMaxShelfPages; ++hop) {
    if (jobCancel_.load()) return jjwxc::Status::Cancelled;

    char url[160];
    const int n = (requested == 1)
                      ? snprintf(url, sizeof(url), "%s/search?kw=%s", jjwxc::kWapHost, encoded)
                      : snprintf(url, sizeof(url), "%s/search/index/page/%u?kw=%s", jjwxc::kWapHost,
                                 (unsigned)requested, encoded);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(url)) return jjwxc::Status::Protocol;

    BufferCollector col{page, kWapPageRawCap, 0, false};
    jjwxc::WapOptions opt;
    jjwxc::WapResponse res;
    const int http = wap_->get(url, opt, &collectBuffer, &col, res);
    if (http < 0) {
      jobDetailCode_ = http;
      LOG_ERR(kTag, "search request failed (%d) url=%.60s", http, url);
      return jjwxc::Status::Network;
    }
    if (res.sawRedirect) {
      // Anonymous endpoint, so a redirect here is not a dead session; it is a shape this
      // code has never seen. Say so instead of pretending it is an empty result.
      LOG_ERR(kTag, "search redirected to %.80s -- unexpected for an anonymous endpoint", res.location);
      return jjwxc::Status::Protocol;
    }
    if (http != 200) {
      jobDetailCode_ = http;
      LOG_ERR(kTag, "search page %u returned %d", (unsigned)requested, http);
      return jjwxc::Status::Server;
    }
    if (col.overflow) {
      LOG_ERR(kTag, "search page %u exceeded %u bytes", (unsigned)requested, (unsigned)kWapPageRawCap);
      return jjwxc::Status::TooLarge;
    }
    if (col.len == 0) return jjwxc::Status::EmptyResult;
    page[col.len] = '\0';

    size_t textLen = col.len;
    const auto enc = txt_encoding::detect(reinterpret_cast<const uint8_t*>(page), col.len, true);
    if (enc == txt_encoding::Encoding::Gbk) {
      const auto conv =
          txt_encoding::transcodeGbkInPlace(reinterpret_cast<uint8_t*>(page), col.len, scratchCap_, true);
      if (conv.rawLength == 0 || conv.utf8Length == 0) {
        LOG_ERR(kTag, "search page %u would not transcode (%u raw bytes)", (unsigned)requested, (unsigned)col.len);
        return jjwxc::Status::Protocol;
      }
      textLen = conv.utf8Length;
      page[textLen] = '\0';
    }

    jjwxc::WapShelfPage pager;
    const size_t got = jjwxc::parseWapSearch(page, textLen, &onSearchEntryAdapter, this, &pager, requested);
    collected += got;
    LOG_INF(kTag, "search page %u: %u books, pager current=%u next=%u max=%u (%u bytes, gbk=%d)", (unsigned)requested,
            (unsigned)got, (unsigned)pager.current, (unsigned)pager.next, (unsigned)pager.max, (unsigned)col.len,
            (int)(enc == txt_encoding::Encoding::Gbk));
    if (pager.next == 0 || pager.next <= requested) break;
    requested = pager.next;
  }

  if (collected == 0) return jjwxc::Status::EmptyResult;
  searchTotal_ = static_cast<uint32_t>(collected);
  return jjwxc::Status::Ok;
}

// Nothing calls this since the App API search was removed: WAP login yields a cookie
// jar, not a token, and fetchSearch() refuses without one. It is kept as the receiving
// end for the WAP search parser (see promptSearchKeyword for the page shape), together
// with search_/searchTotal_/keyword_ and the State::SearchResults renderer, so wiring
// search back up is a fetch function and not a feature rebuild.
bool JjwxcActivity::onSearchEntry(void* ctx, const jjwxc::SearchItem& item, size_t) {
  auto* self = static_cast<JjwxcActivity*>(ctx);
  if (self->jobCancel_.load()) return false;
  if (!self->jobReplacedTarget_) {
    self->search_.clear();
    self->jobReplacedTarget_ = true;
  }
  if (self->search_.size() < kMaxRows) self->search_.push_back(item);
  return true;
}

void JjwxcActivity::openBook(const std::string& novelId) {
  // Copied out before the network step: `novelId` usually aliases an element of
  // rowIds_, which a rebuild can invalidate while the Wi-Fi activity is up.
  novelId_ = novelId;
  // Where Back and a failed fetch return to. Captured before any state change so
  // it names the list the user actually tapped, whether that was the online shelf
  // or the search results.
  bookDetailOrigin_ = (state_ == State::SearchResults) ? State::SearchResults : State::Shelf;
  info_ = jjwxc::NovelInfo{};
  // Cleared with info_, not after the fetch: a book whose metadata request fails must
  // show no blurb rather than the previous book's.
  intro_.clear();
  novel_ = JjwxcStore::NovelRecord{};
  snprintf(novel_.novelId, sizeof(novel_.novelId), "%s", novelId.c_str());
  // Read the persisted record first: it is what makes the cached-chapter count and
  // the "open local copy" row correct before any network step, and what
  // finalBookPath() is derived from.
  JjwxcStore::loadNovel(novelId.c_str(), novel_);
  snprintf(novel_.novelId, sizeof(novel_.novelId), "%s", novelId.c_str());
  tocSummary_ = JjwxcStore::TocSummary{};
  chapters_.clear();
  chapterStates_.clear();
  rangeFrom_ = -1;
  rangeTo_ = -1;
  infoLineCount_ = -1;
  detailLayoutValid_ = false;
  // Offline with this novel already on the card, the detail page still has a title,
  // an author and every cached chapter to offer. The fallback buried in the job below
  // cannot deliver that: withNetwork() stops at the Wi-Fi page and never launches the
  // job, so a downloaded book was unreachable without a network. Same fast path
  // loadChapters() uses, and a job for the same reason -- walking toc.bin must not
  // happen inside an input handler.
  if (!transport_.networkReady() && Storage.exists(JjwxcStore::tocPath(novelId.c_str()).c_str())) {
    jobWhat_ = tr(STR_JJWXC_BOOK_INFO);
    jobNextState_ = State::BookDetail;
    returnState_ = bookDetailOrigin_;
    launchJob(
        [this] {
          if (!loadTocIntoMemory()) jobStatus_ = jjwxc::Status::EmptyResult;
        },
        tr(STR_JJWXC_LOADING));
    return;
  }
  withNetwork(
      [this] {
        jobWhat_ = tr(STR_JJWXC_BOOK_INFO);
        jobNextState_ = State::BookDetail;
        returnState_ = bookDetailOrigin_;
        launchJob(
            [this] {
              jjwxc::Scratch scratch{scratch_, scratchCap_};
              // Anonymous and free-hosted: novelbasicinfo needs no credential, which is
              // why a book reached from the search results gets exactly the metadata a
              // shelf book does -- the same call, the same host, no sid.
              jobStatus_ = jjwxc::fetchNovelInfo(transport_, cred_, novelId_.c_str(), scratch, info_,
                                                 &JjwxcActivity::onNovelIntro, this);
              if (jobStatus_ == jjwxc::Status::Ok) {
                // The tagline leads the blurb when the service sent both. They are
                // independent fields, not long and short forms of one another (measured:
                // 13 characters vs 928 for the same book), and the tagline is the
                // sentence the site itself puts above the fold.
                if (!intro_.empty() && info_.introShort[0] != '\0') {
                  const size_t tagLen = strlen(info_.introShort);
                  jjwxc::PsramString lead;
                  lead.reserve(tagLen + 2 + intro_.size());
                  lead.append(info_.introShort, tagLen);
                  lead.append("\n\n", 2);
                  lead.append(intro_);
                  intro_.swap(lead);
                }
                // The detail page draws a cover, so make sure one exists before the page
                // is entered rather than on the frame that wants it. Best effort: it is
                // after the status check and never changes jobStatus_, because a book
                // with no picture is a book, not an error.
                if (!jobCancel_.load()) {
                  if (info_.coverUrl[0] != '\0') {
                    snprintf(novel_.coverUrl, sizeof(novel_.coverUrl), "%s", info_.coverUrl);
                  }
                  if (!ensureCoverThumb()) LOG_INF(kTag, "no cover thumbnail for %s", novelId_.c_str());
                }
              }
              // A card that already holds this novel stays usable without a network:
              // the detail page loses the fields only novelbasicinfo provides, but the
              // catalogue, the chapter states and the cached chapters are all local, so
              // browsing and repackaging still work. Without this the "Downloaded" list
              // would be a dead end offline.
              if (jobStatus_ != jjwxc::Status::Ok && loadTocIntoMemory()) {
                LOG_INF(kTag, "novelbasicinfo unavailable; using the cached catalogue");
                jobStatus_ = jjwxc::Status::Ok;
              }
            },
            tr(STR_JJWXC_LOADING));
      },
      bookDetailOrigin_);
}

bool JjwxcActivity::loadTocIntoMemory() {
  JjwxcStore::TocReader toc;
  if (!toc.open(novelId_.c_str())) return false;
  chapters_.clear();
  chapterStates_.clear();
  const size_t cap = std::min<size_t>(toc.count(), kMaxChapters);
  chapters_.reserve(cap);
  chapterStates_.reserve(cap);
  JjwxcStore::TocRecord rec;
  for (size_t i = 0; i < cap; ++i) {
    if (!toc.read(static_cast<uint32_t>(i), rec)) break;
    jjwxc::ChapterEntry entry{};
    entry.chapterId = rec.chapterId;
    snprintf(entry.name, sizeof(entry.name), "%s", rec.title);
    entry.size = rec.remoteSize;
    entry.isVip = rec.isVip;
    chapters_.push_back(entry);
    chapterStates_.push_back(rec.state);
  }
  toc.close();
  uint32_t highest = 0;
  if (!JjwxcStore::readTocSummary(novelId_.c_str(), tocSummary_, highest)) tocSummary_.count = 0;
  return !chapters_.empty();
}

// Fetches the catalogue and rewrites toc.bin in the same pass, merging the cache
// state of the previous index in. `after` is the screen the user asked for: the
// range presets or the annotated chapter list.
void JjwxcActivity::loadChapters(const State after) {
  jobWhat_ = tr(STR_JJWXC_CHAPTERS);
  jobNextState_ = after;
  returnState_ = State::BookDetail;
  // Offline with a catalogue already on the card: browse it and repackage from the
  // cached chapters instead of demanding a network the user does not have. Runs as
  // a job because walking toc.bin must not happen inside an input handler.
  if (!transport_.networkReady() && Storage.exists(JjwxcStore::tocPath(novelId_.c_str()).c_str())) {
    launchJob(
        [this] {
          if (!loadTocIntoMemory()) jobStatus_ = jjwxc::Status::EmptyResult;
        },
        tr(STR_JJWXC_LOADING));
    return;
  }
  withNetwork([this, after] {
    chapters_.clear();
    chapterStates_.clear();
    chapters_.reserve(std::min<size_t>(kMaxChapters, info_.chapterCount ? info_.chapterCount : 64));
    chapterStates_.reserve(std::min<size_t>(kMaxChapters, info_.chapterCount ? info_.chapterCount : 64));
    chapterTotal_ = 0;
    chapterVipStart_ = 0;
    launchJob(
        [this, after] {
          jjwxc::Scratch scratch{scratch_, scratchCap_};
          JjwxcStore::TocMerger merger;
          if (!merger.begin(novelId_.c_str())) {
            jobStatus_ = jjwxc::Status::Protocol;
            jobFailKind_ = FailKind::StorageWrite;
            return;
          }
          ChapterListCtx ctx{this, &merger};
          // kMaxTocEntries, not kMaxChapters: the merger writes each record straight
          // to SD and keeps none of them, so the on-card index can and should cover
          // the whole catalogue. Capping the stream at kMaxChapters used to truncate
          // toc.bin silently -- CapSink reports a hit cap as a normal end of stream,
          // so a 4000-chapter novel came back Ok with 1500 records and "whole book"
          // quietly meant "first 1500". onChapterEntry still bounds the in-memory
          // mirror at kMaxChapters, which is the constraint that actually costs RAM.
          jobStatus_ = jjwxc::fetchChapterList(transport_, cred_, novelId_.c_str(), &JjwxcActivity::onChapterEntry,
                                               &ctx, kMaxTocEntries, scratch, chapterTotal_, chapterVipStart_);
          const bool cancelled = jobCancel_.load();
          if (jobStatus_ != jjwxc::Status::Ok || cancelled || chapters_.empty()) {
            // Never replace a good index with a partial one: abort() drops
            // toc.bin.part and leaves the previous toc.bin untouched.
            merger.abort();
            if (jobStatus_ == jjwxc::Status::Ok) jobStatus_ = jjwxc::Status::EmptyResult;
            loadTocIntoMemory();
            return;
          }
          JjwxcStore::TocSummary summary;
          if (!merger.finish(summary)) {
            jobStatus_ = jjwxc::Status::Protocol;
            jobFailKind_ = FailKind::StorageWrite;
            return;
          }
          tocSummary_ = summary;
          // Persist the metadata the packager and the "Downloaded" list need while
          // offline. A failure here does not invalidate the catalogue that was
          // just written, so it is logged rather than surfaced.
          novel_ = buildNovelRecord(summary, summary.count);
          if (!JjwxcStore::saveNovel(novel_)) {
            LOG_ERR(kTag, "saveNovel failed for %s", novelId_.c_str());
          }
          if (rangeFrom_ < 0 || rangeTo_ < 0) {
            // Default the custom range to the next 20 chapters, which is what a
            // reader usually wants; the presets do not use it.
            rangeFrom_ = 0;
            rangeTo_ = static_cast<int>(std::min<uint32_t>(summary.count, 20)) - 1;
          }
        },
        tr(STR_JJWXC_LOADING));
  },
      State::BookDetail);
}

bool JjwxcActivity::onChapterEntry(void* ctx, const jjwxc::ChapterEntry& e, size_t) {
  auto* c = static_cast<ChapterListCtx*>(ctx);
  JjwxcActivity* self = c->self;
  if (self->jobCancel_.load()) return false;

  JjwxcStore::TocRecord record;
  if (!c->merger->add(e, record)) return false;

  // The in-memory mirrors are capped, toc.bin is not: a 4000-chapter novel gets a
  // complete index on the card and a truncated but still usable list on screen.
  if (self->chapters_.size() < kMaxChapters) {
    self->chapters_.push_back(e);
    self->chapterStates_.push_back(record.state);
  }
  return true;
}

bool JjwxcActivity::onChapterText(void* ctx, const char* utf8, size_t len) {
  auto* c = static_cast<ChapterSinkCtx*>(ctx);
  if (!c->writer->feed(utf8, len)) {
    c->failed = true;
    return false;
  }
  return true;
}

bool JjwxcActivity::onNovelEntry(void* ctx, const JjwxcStore::NovelRecord& rec, size_t) {
  auto* self = static_cast<JjwxcActivity*>(ctx);
  if (self->books_.size() < kMaxLocalBooks) self->books_.push_back(rec);
  return true;
}

// Receives `novelIntro` from the SAX parser and turns it into the prose the detail
// page draws. Runs on the worker task; the UI thread reads intro_ only after
// jobDone_, which is the same ordering info_ itself relies on.
bool JjwxcActivity::onNovelIntro(void* ctx, const char* value, const size_t len) {
  auto* self = static_cast<JjwxcActivity*>(ctx);
  if (self->jobCancel_.load()) return false;
  self->intro_.clear();
  if (value == nullptr || len == 0) return true;

  // Bounded, and cut on a code-point boundary: the cap is what stops a pathological
  // reply from asking PSRAM for megabytes, and a blurb that ends in half a character
  // would render as a box.
  //
  // The allocation itself is PSRAM (jjwxc::PsramString) and cannot be null-checked --
  // under -fno-exceptions a failed std::string allocation aborts rather than reporting
  // -- so the cap is the only defence and 8 KB against ~3.6 MB of free PSRAM is a wide
  // margin. This is the same exposure every row string in this app already has.
  size_t n = len < kMaxIntroBytes ? len : kMaxIntroBytes;
  while (n > 0 && n < len && (static_cast<unsigned char>(value[n]) & 0xC0) == 0x80) --n;
  self->intro_.assign(value, n);

  // The service escapes the blurb's markup: the line breaks are the literal seven
  // characters `&lt;br/&gt;` (measured: 40 of them in a 928-character intro, and no
  // newline anywhere in it). Both repairs run in place and never grow the buffer,
  // and both are already in the image for the WAP chapter path, so unescaping the
  // blurb costs no Flash:
  //   wapDecodeEntities  &lt;br/&gt; -> <br/>, &amp;/&nbsp;/&#NN; -> themselves
  //   wapHtmlToText      <br/> -> '\n', every other tag dropped, 3+ newlines folded
  //                      to 2, trailing space before a break dropped, ends trimmed
  char* buf = &self->intro_[0];
  size_t out = jjwxc::wapDecodeEntities(buf, self->intro_.size());
  out = jjwxc::wapHtmlToText(buf, out);
  self->intro_.resize(out);  // never grows, so this cannot allocate
  LOG_INF(kTag, "blurb: %u raw -> %u bytes of prose", (unsigned)n, (unsigned)out);
  return true;
}

bool JjwxcActivity::onPackageCancelled(void* ctx) { return static_cast<JjwxcActivity*>(ctx)->jobCancel_.load(); }

void JjwxcActivity::onPackageProgress(void* ctx) {
  auto* self = static_cast<JjwxcActivity*>(ctx);
  self->dlDone_ = self->dlDone_.load() + 1;
}

// ---------------------------------------------------------------------------
// Caching
// ---------------------------------------------------------------------------

JjwxcStore::NovelRecord JjwxcActivity::buildNovelRecord(const JjwxcStore::TocSummary& sum,
                                                        const uint32_t remoteCount) const {
  JjwxcStore::NovelRecord rec = novel_;
  snprintf(rec.novelId, sizeof(rec.novelId), "%s", novelId_.c_str());
  // The server's own fields win, but an offline run keeps whatever was persisted
  // last time rather than blanking the title out of the finished EPUB's name.
  if (info_.novelName[0]) snprintf(rec.title, sizeof(rec.title), "%s", info_.novelName);
  if (info_.authorName[0]) snprintf(rec.author, sizeof(rec.author), "%s", info_.authorName);
  if (info_.coverUrl[0]) snprintf(rec.coverUrl, sizeof(rec.coverUrl), "%s", info_.coverUrl);
  if (rec.title[0] == '\0') snprintf(rec.title, sizeof(rec.title), "%s", novelId_.c_str());
  rec.remoteChapterCount = remoteCount ? remoteCount : chapterTotal_;
  rec.cachedChapterCount = sum.readable;
  rec.packagedChapterCount = sum.packaged;
  rec.savedAt = static_cast<uint32_t>(time(nullptr));
  return rec;
}

bool JjwxcActivity::writeChapterStub(const std::string& path, const JjwxcStore::TocRecord& rec, const bool locked) {
  // The stub is composed from THIS record's own title plus a fixed localised
  // note. There is no code path that copies a fetched body into it, which is the
  // structural guarantee against one chapter's text appearing in another: the
  // writer that received the rejected response was aborted and its part file
  // removed before this is called.
  return JjwxcEpub::writePlaceholder(path, rec.title,
                                     locked ? tr(STR_JJWXC_CHAPTER_LOCKED) : tr(STR_JJWXC_CHAPTER_UNPURCHASED));
}

// Downloads NovelInfo::coverUrl into cover.source.jpg. Best effort: a book
// without a cover still packages, still opens and still reaches the shelf, it
// just has no thumbnail.
bool JjwxcActivity::downloadCover() {
  if (novel_.coverUrl[0] == '\0') return false;
  const std::string finalPath = JjwxcStore::coverSourcePath(novelId_.c_str());
  const std::string partPath = finalPath + ".part";

  char url[256];
  // The firmware's HTTP client is wolfSSL-backed and cannot speak plain HTTP
  // (JjwxcProtocol.h:22-24), so an http:// cover URL is upgraded rather than
  // failing outright. A host with no TLS listener simply fails here and the book
  // ships without a cover.
  if (strncmp(novel_.coverUrl, "http://", 7) == 0) {
    snprintf(url, sizeof(url), "https://%s", novel_.coverUrl + 7);
  } else {
    snprintf(url, sizeof(url), "%s", novel_.coverUrl);
  }

  // No Referer here. The image CDN allow-lists jjwxc.net referers but rejects any
  // that carry a query string, and kReferer is exactly that
  // (`http://android.jjwxc.net?v=381`), which made every cover a 403. Measured
  // against i5-static.jjwxc.net: no Referer 200, `http://android.jjwxc.net` 200,
  // `http://android.jjwxc.net?v=381` 403. The API hosts want kReferer, so this is
  // deliberately narrower than the rest of the app.
  const jjwxc::RequestHeader headers[] = {{"User-Agent", jjwxc::kUserAgent}};
  for (int redirect = 0; redirect < 3; ++redirect) {
    if (jobCancel_.load()) return false;
    if (Storage.exists(partPath.c_str())) Storage.remove(partPath.c_str());
    HalFile file;
    if (!Storage.openFileForWrite(kTag, partPath, file)) {
      LOG_ERR(kTag, "cannot open %s", partPath.c_str());
      return false;
    }
    CoverSinkCtx body{&file, 0, false};
    CoverHeaderCtx headerCtx;
    const int status = transport_.request("GET", url, headers, 1, nullptr, 0, &JjwxcActivity::onCoverBody, &body,
                                          &JjwxcActivity::onCoverHeader, &headerCtx);
    file.flush();
    // Explicit close before the remove/rename below (rule #5).
    file.close();

    if (status == 200 && !body.failed && body.bytes > 0) {
      // The decoder is chosen from the entry's extension (lib/Epub/Epub.cpp:62),
      // so a payload that is not an image must not be packaged under one.
      HalFile check;
      uint8_t magic[3] = {};
      const bool isImage = Storage.openFileForRead(kTag, partPath, check) &&
                           check.read(magic, sizeof(magic)) == static_cast<int>(sizeof(magic)) &&
                           ((magic[0] == 0xFF && magic[1] == 0xD8 && magic[2] == 0xFF) ||
                            (magic[0] == 0x89 && magic[1] == 'P' && magic[2] == 'N'));
      if (isImage) {
        if (WeReadStore::atomicReplace(partPath, finalPath)) {
          LOG_INF(kTag, "cover saved: %u bytes", (unsigned)body.bytes);
          return true;
        }
      } else {
        LOG_ERR(kTag, "cover payload is not an image (%u bytes)", (unsigned)body.bytes);
      }
      Storage.remove(partPath.c_str());
      return false;
    }
    const bool redirectStatus = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
    Storage.remove(partPath.c_str());
    if (!redirectStatus || strncmp(headerCtx.location, "http", 4) != 0) {
      LOG_ERR(kTag, "cover download failed: status=%d url=%.80s", status, url);
      return false;
    }
    snprintf(url, sizeof(url), "%s", headerCtx.location);
  }
  LOG_ERR(kTag, "cover download gave up after redirects");
  return false;
}

bool JjwxcActivity::onCoverBody(void* ctx, const uint8_t* data, size_t len) {
  auto* c = static_cast<CoverSinkCtx*>(ctx);
  if (c->bytes + len > kMaxCoverBytes) {
    LOG_ERR(kTag, "cover exceeds %u bytes", (unsigned)kMaxCoverBytes);
    c->failed = true;
    return false;
  }
  if (c->file->write(data, len) != len) {
    c->failed = true;
    return false;
  }
  c->bytes += len;
  return true;
}

void JjwxcActivity::onCoverHeader(void* ctx, const char* name, size_t nameLen, const char* value, size_t) {
  auto* c = static_cast<CoverHeaderCtx*>(ctx);
  // Header names are not case-normalised by the transport (JjwxcTransport.h:26).
  if (nameLen == 8 && strncasecmp(name, "location", 8) == 0 && value) {
    snprintf(c->location, sizeof(c->location), "%s", value);
  }
}

// cover.source.jpg -> cover.thumb.bmp, at the size the detail page lays out.
//
// This is WeRead's cover pipeline, not a new one: the same converter pair its
// Operation::convertCoverSource() uses (WeReadClient.cpp:3427-3430), the same
// `.part` + atomicReplace write, and the same `Bitmap` + GfxRenderer::drawBitmap the
// themes and both reading apps already draw cached covers with. Both converters are
// linked into the image for the EPUB thumbnail path regardless, so the Flash cost is
// the few dozen instructions below.
//
// It runs on the worker task: JPEGDEC decodes a 300x420 source in MCU rows and the
// write is a stream, but neither belongs in an input handler.
bool JjwxcActivity::buildCoverThumb() {
  const std::string source = JjwxcStore::coverSourcePath(novelId_.c_str());
  const std::string thumb = JjwxcStore::coverThumbPath(novelId_.c_str());
  const std::string part = thumb + ".part";
  if (Storage.exists(part.c_str())) Storage.remove(part.c_str());

  HalFile magicProbe;
  if (!Storage.openFileForRead(kTag, source, magicProbe)) {
    LOG_ERR(kTag, "cannot open the cover source %s", source.c_str());
    return false;
  }
  // Chosen on the bytes, not the extension: downloadCover() accepts either magic and
  // names the file .jpg whichever it got. Epub's converter picks the same way.
  uint8_t magic[3] = {};
  const bool read = magicProbe.read(magic, sizeof(magic)) == static_cast<int>(sizeof(magic));
  magicProbe.close();
  const bool isJpeg = read && magic[0] == 0xFF && magic[1] == 0xD8 && magic[2] == 0xFF;
  const bool isPng = read && magic[0] == 0x89 && magic[1] == 'P' && magic[2] == 'N';
  if (!isJpeg && !isPng) {
    LOG_ERR(kTag, "cover source is neither JPEG nor PNG");
    return false;
  }

  HalFile input;
  HalFile output;
  if (!Storage.openFileForRead(kTag, source, input) || !Storage.openFileForWrite(kTag, part, output)) {
    if (input.isOpen()) input.close();
    if (output.isOpen()) output.close();
    Storage.remove(part.c_str());
    LOG_ERR(kTag, "cannot open the cover thumbnail for writing");
    return false;
  }
  const bool converted = isPng ? PngToBmpConverter::pngFileToBmpStreamWithSize(input, output, kCoverThumbWidth,
                                                                               kCoverThumbHeight)
                               : JpegToBmpConverter::jpegFileToBmpStreamWithSize(input, output, kCoverThumbWidth,
                                                                                 kCoverThumbHeight);
  // Explicit close before the rename (AGENTS.md rule #5).
  input.close();
  output.flush();
  output.close();
  if (!converted) {
    Storage.remove(part.c_str());
    LOG_ERR(kTag, "cover thumbnail conversion failed (%s)", isPng ? "png" : "jpeg");
    return false;
  }
  if (!WeReadStore::atomicReplace(part, thumb)) {
    Storage.remove(part.c_str());
    LOG_ERR(kTag, "cannot put the cover thumbnail in place");
    return false;
  }
  LOG_INF(kTag, "cover thumbnail built: %dx%d", kCoverThumbWidth, kCoverThumbHeight);
  return true;
}

bool JjwxcActivity::ensureCoverThumb() {
  const std::string thumb = JjwxcStore::coverThumbPath(novelId_.c_str());
  const std::string source = JjwxcStore::coverSourcePath(novelId_.c_str());
  if (jobCancel_.load()) return false;

  bool freshSource = false;
  if (!Storage.exists(source.c_str())) {
    if (novel_.coverUrl[0] == '\0') return false;  // nothing to fetch it from
    if (!JjwxcStore::ensureNovelRoot(novelId_.c_str())) return false;
    if (!downloadCover()) {
      // Keep a thumbnail built from an earlier source if there is one: a stale
      // picture beats no picture only when nothing fresher is available, and here
      // nothing is.
      return Storage.exists(thumb.c_str());
    }
    freshSource = true;
  }
  if (!freshSource && Storage.exists(thumb.c_str())) return true;
  // A new source invalidates the thumbnail built from the old one. Covers do change
  // (the author replaces the art), and the wrong cover is worse than none.
  if (Storage.exists(thumb.c_str()) && !Storage.remove(thumb.c_str())) {
    LOG_ERR(kTag, "cannot remove the stale cover thumbnail");
    return false;
  }
  return buildCoverThumb();
}

void JjwxcActivity::loadCoverThumb() {
  releaseCover();
  const std::string thumb = JjwxcStore::coverThumbPath(novelId_.c_str());
  if (!Storage.exists(thumb.c_str())) return;
  if (!Storage.openFileForRead(kTag, thumb, coverFile_)) {
    LOG_ERR(kTag, "cannot open %s", thumb.c_str());
    return;
  }
  auto bitmap = makeUniqueNoThrow<Bitmap>(coverFile_);
  if (!bitmap) {
    LOG_ERR(kTag, "OOM: cover bitmap");
    coverFile_.close();
    return;
  }
  // parseHeaders() is what validates the file; a thumbnail left half-written by an
  // interrupted run is rejected here and the page simply draws no picture.
  if (bitmap->parseHeaders() != BmpReaderError::Ok || bitmap->getWidth() <= 0 || bitmap->getHeight() <= 0) {
    LOG_ERR(kTag, "cover thumbnail is not a readable BMP");
    bitmap.reset();
    coverFile_.close();
    return;
  }
  coverBitmap_ = std::move(bitmap);
}

void JjwxcActivity::releaseCover() {
  // The bitmap holds a pointer to the file, so it goes first.
  coverBitmap_.reset();
  if (coverFile_.isOpen()) coverFile_.close();
}

void JjwxcActivity::invalidateReaderCache(const std::string& path) {
  // book.bin and section.bin are keyed on the path alone and carry no source size
  // or modification time (docs/file-formats.md#book-bin), so a repackaged EPUB at
  // the same path would otherwise be served from the previous pagination.
  const std::string cacheDir = bookCachePath(path);
  uint8_t saved[16] = {};
  int savedLen = 0;
  // progress.bin is [spineIndex, pageNumber, chapterTotalPageCount,
  // visibleTextOffset] (EpubReaderActivity.cpp:393-414). An append-only run
  // changes none of those for the spine entries that already existed, so the
  // position can be carried across; anything else shifts pages and starts fresh.
  if (appendOnlyRun_ && !cacheDir.empty()) {
    HalFile progress;
    if (Storage.openFileForRead(kTag, cacheDir + "/progress.bin", progress)) {
      const int got = progress.read(saved, sizeof(saved));
      if (got == 4 || got == 6 || got == 10) savedLen = got;
    }
  }
  if (!clearBookCache(path)) LOG_ERR(kTag, "cannot clear the reader cache for %s", path.c_str());
  if (savedLen <= 0 || !Storage.ensureDirectoryExists(cacheDir.c_str())) return;
  HalFile restored;
  if (!Storage.openFileForWrite(kTag, cacheDir + "/progress.bin", restored)) {
    LOG_ERR(kTag, "cannot restore reading progress for %s", path.c_str());
    return;
  }
  restored.write(saved, static_cast<size_t>(savedLen));
  restored.flush();
  LOG_INF(kTag, "carried %d bytes of reading progress across the repackage", savedLen);
}

// Points the reader at one chapter. progress.bin is
// [spineIndex lo, spineIndex hi, pageNumber lo, pageNumber hi] and a 4-byte file is
// accepted as-is (EpubReaderActivity.cpp:393-405), so writing page 0 of the target
// spine entry is enough. Written after invalidateReaderCache(), which would
// otherwise delete it along with the rest of the cache.
void JjwxcActivity::writeReaderSpineTarget(const std::string& path, const uint32_t spineIndex) {
  const std::string cacheDir = bookCachePath(path);
  if (cacheDir.empty()) {
    LOG_ERR(kTag, "no cache directory for %s; cannot target a chapter", path.c_str());
    return;
  }
  if (!Storage.ensureDirectoryExists(cacheDir.c_str())) {
    LOG_ERR(kTag, "cannot create %s", cacheDir.c_str());
    return;
  }
  const uint16_t clamped = static_cast<uint16_t>(std::min<uint32_t>(spineIndex, 0xFFFFu));
  const uint8_t data[4] = {static_cast<uint8_t>(clamped & 0xFF), static_cast<uint8_t>(clamped >> 8), 0, 0};
  HalFile file;
  if (!Storage.openFileForWrite(kTag, cacheDir + "/progress.bin", file)) {
    LOG_ERR(kTag, "cannot write the reading target for %s", path.c_str());
    return;
  }
  file.write(data, sizeof(data));
  file.flush();
  LOG_INF(kTag, "reader will open %s at spine %u", path.c_str(), (unsigned)clamped);
}

std::string JjwxcActivity::cacheSummary() const {
  char buf[kInfoLineBytes];
  const unsigned long readable = tocSummary_.readable;
  const unsigned long total = tocSummary_.count;
  const unsigned long blocked = tocSummary_.unpurchased + tocSummary_.locked;
  const unsigned long added = jobNewlyCached_.load();
  const unsigned long skipped = dlSkipped_.load();
  // renderMessage() wraps greedily and has no notion of a newline, so the parts are
  // joined into one sentence rather than laid out on separate lines.
  int n = snprintf(buf, sizeof(buf), "%s %lu/%lu", tr(STR_JJWXC_SUM_CACHED), readable, total);
  // Built first: the buffer it lands in is not `buf`, so the append below cannot
  // overwrite a source it is still reading.
  char stopped[64];
  snprintf(stopped, sizeof(stopped), tr(STR_JJWXC_SUM_STOPPED_FMT), static_cast<unsigned long>(jobStoppedOrdinal_ + 1));
  const auto append = [&buf, &n](const char* label, unsigned long value) {
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf)) return;
    n += snprintf(buf + n, sizeof(buf) - static_cast<size_t>(n), " · %s %lu", label, value);
  };
  if (blocked > 0) append(tr(STR_JJWXC_SUM_UNPURCHASED), blocked);
  if (added > 0) append(tr(STR_JJWXC_SUM_ADDED), added);
  if (skipped > 0) append(tr(STR_JJWXC_SUM_SKIPPED), skipped);
  if (jobStoppedAtPurchase_ && n > 0 && static_cast<size_t>(n) < sizeof(buf)) {
    // Its own sentence rather than a "label value" pair, because the ordinal belongs
    // inside the phrase in every language this ships in.
    n += snprintf(buf + n, sizeof(buf) - static_cast<size_t>(n), " · %s", stopped);
  }
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf)) {
    // Truncated by the buffer rather than by the renderer: say the one number that
    // matters instead of showing a half sentence.
    snprintf(buf, sizeof(buf), "%s %lu/%lu", tr(STR_JJWXC_SUM_CACHED), readable, total);
  }
  return std::string(buf);
}

bool JjwxcActivity::chapterLooksVip(const JjwxcStore::TocRecord& rec) const {
  if (rec.isVip != 0) return true;
  // Fallback for a catalogue that omits the per-chapter flag. `vipChapterId` is
  // the novel's first VIP chapter (JjwxcProtocol.h:106), so every chapter at or
  // above it is paid and every one below it is free: this cannot turn a free
  // chapter into a paid one. Two sources because only one of them is populated on
  // an offline run.
  const uint32_t vipStart = info_.vipChapterId != 0 ? info_.vipChapterId : chapterVipStart_;
  return vipStart != 0 && rec.chapterId >= vipStart;
}

jjwxc::TokenLiveness JjwxcActivity::tokenLiveness() {
  if (tokenProbed_) return tokenLiveness_;
  tokenProbed_ = true;
  probeStatus_ = jjwxc::Status::Ok;
  if (!haveSession()) {
    tokenLiveness_ = jjwxc::TokenLiveness::Dead;
    probeStatus_ = jjwxc::Status::NeedLogin;
    LOG_ERR(kTag, "token liveness: no credential held");
    return tokenLiveness_;
  }
  const jjwxc::Scratch scratch{scratch_, scratchCap_};
  const jjwxc::Status s = jjwxc::probeTokenAlive(transport_, cred_, scratch);
  if (s == jjwxc::Status::Ok) {
    tokenLiveness_ = jjwxc::TokenLiveness::Alive;
    LOG_INF(kTag, "token liveness probe: session accepted");
    return tokenLiveness_;
  }
  if (s == jjwxc::Status::NeedLogin) {
    tokenLiveness_ = jjwxc::TokenLiveness::Dead;
    probeStatus_ = jjwxc::Status::NeedLogin;
    LOG_ERR(kTag, "token liveness probe: session rejected");
    return tokenLiveness_;
  }
  // No verdict. Neither guess is safe: "not purchased" would stamp a wrong
  // placeholder that TocMerger then remembers until an explicit refresh, and
  // "session over" would send the user to re-login with a token that works.
  tokenLiveness_ = jjwxc::TokenLiveness::Inconclusive;
  probeStatus_ = s;
  LOG_ERR(kTag, "token liveness probe inconclusive: %s", jjwxc::statusText(s));
  return tokenLiveness_;
}

// The cache job. Fetches only what is missing, then rebuilds the single EPUB from
// everything on the card.
void JjwxcActivity::cacheChapterRange(uint32_t fromOrdinal, uint32_t toOrdinal) {
  jobStatus_ = jjwxc::Status::Ok;
  jobPackageFailed_ = false;
  jobRangeUnreadable_ = false;
  jobDetailCode_ = 0;
  // One probe per job, never one per chapter.
  tokenProbed_ = false;
  tokenLiveness_ = jjwxc::TokenLiveness::Alive;
  probeStatus_ = jjwxc::Status::Ok;
  dlPath_.clear();

  const auto storageFail = [this] {
    jobStatus_ = jjwxc::Status::Protocol;
    jobFailKind_ = FailKind::StorageWrite;
  };

  if (!JjwxcStore::ensureNovelRoot(novelId_.c_str())) {
    storageFail();
    return;
  }
  if (!JjwxcStore::reclaimNovelTempFiles(novelId_.c_str())) {
    LOG_ERR(kTag, "temp file reclamation incomplete before caching");
  }

  JjwxcStore::TocSummary before;
  uint32_t highestPackaged = 0;
  if (!JjwxcStore::readTocSummary(novelId_.c_str(), before, highestPackaged) || before.count == 0) {
    jobStatus_ = jjwxc::Status::EmptyResult;
    return;
  }
  if (fromOrdinal >= before.count) {
    jobStatus_ = jjwxc::Status::EmptyResult;
    return;
  }
  if (toOrdinal >= before.count) toOrdinal = before.count - 1;
  // Appending after the last chapter already in the book leaves every existing
  // spine index and page count untouched, so the reader's position survives the
  // cache invalidation a repackage needs. A refresh, or filling a gap in the
  // middle, moves pages and therefore does not.
  //
  // `before.packaged == 0` is deliberately NOT treated as append-only. There is no
  // existing book to append to in that case, so the only progress.bin that could be
  // carried over is a stale one left behind by a deleted or renamed artefact -- and
  // restoring it would drop the reader at a spine index this newly built book does
  // not have. Requiring a real predecessor makes the judgement strictly safer and
  // costs nothing: a genuine first package has no progress.bin to save anyway.
  appendOnlyRun_ = cacheMode_ == CacheMode::Incremental && before.packaged > 0 && fromOrdinal > highestPackaged;

  JjwxcStore::TocReader toc;
  if (!toc.openForUpdate(novelId_.c_str())) {
    storageFail();
    return;
  }

  jjwxc::Scratch scratch{scratch_, scratchCap_};
  const uint32_t now = static_cast<uint32_t>(time(nullptr));
  uint32_t written = 0;
  uint32_t stubs = 0;
  uint32_t skipped = 0;
  // Spine index the reader must open at when this run was asked to hand over one
  // particular chapter: the number of packaged records ahead of it, which is the
  // same predicate JjwxcEpub uses to build the spine. -1 while the target is not
  // in the range or has turned out to be unreadable.
  int targetSpine = -1;
  uint32_t packagedBefore = 0;
  // Spine indices are absolute over the whole book, so the running count has to
  // start at the packaged records *ahead of* the range, not at zero. Only paid for
  // when this run actually aims the reader at one chapter.
  if (jobTargetOrdinal_ >= 0) {
    JjwxcStore::TocRecord ahead;
    for (uint32_t i = 0; i < fromOrdinal; ++i) {
      if (!toc.read(i, ahead)) break;
      if (JjwxcStore::isPackaged(ahead.state) &&
          Storage.exists(JjwxcStore::chapterPath(novelId_.c_str(), ahead.chapterId).c_str())) {
        ++packagedBefore;
      }
    }
  }
  // Chapters in the requested range that ended up with a real body, whether
  // fetched now or already on the card. Zero of them means the range produced
  // nothing but placeholders, which is what stops a "cache and read this chapter"
  // tap from opening a book that does not contain it.
  uint32_t readableInRange = 0;
  // Consecutive refusals carrying a code this library does not know. Bounded by
  // kUnknownRefusalLimit; a known refusal or a success resets it.
  uint32_t unknownRefusalStreak = 0;

  for (uint32_t i = fromOrdinal; i <= toOrdinal; ++i) {
    if (jobCancel_.load()) {
      jobStatus_ = jjwxc::Status::Cancelled;
      break;
    }
    JjwxcStore::TocRecord rec;
    if (!toc.read(i, rec)) {
      toc.close();
      storageFail();
      return;
    }
    const std::string path = JjwxcStore::chapterPath(novelId_.c_str(), rec.chapterId);
    const bool haveFile = Storage.exists(path.c_str());
    const auto state = static_cast<JjwxcStore::ChapterState>(rec.state);
    const bool wantsTarget = (i == fromOrdinal) && jobTargetOrdinal_ >= 0 && i == static_cast<uint32_t>(jobTargetOrdinal_);

    // Incremental: a chapter whose file is on the card and whose remote size has
    // not changed is never refetched. This is the whole point of the chapter-level
    // cache, and the reason there is no "the artefact exists, so pull everything
    // again" path.
    if (cacheMode_ != CacheMode::Refresh && state == JjwxcStore::ChapterState::Cached && haveFile) {
      ++readableInRange;
      unknownRefusalStreak = 0;
      if (wantsTarget) targetSpine = static_cast<int>(packagedBefore);
      ++packagedBefore;
      dlDone_ = i - fromOrdinal + 1;
      continue;
    }
    if (cacheMode_ == CacheMode::RetryBlocked && state != JjwxcStore::ChapterState::Unpurchased &&
        state != JjwxcStore::ChapterState::Locked) {
      // "Retry the chapters that were refused" must not re-download the ones that
      // were not, and must not touch a chapter that has never been attempted: that
      // is what the other two modes are for.
      ++skipped;
      if (JjwxcStore::isPackaged(rec.state)) ++packagedBefore;
      dlSkipped_ = skipped;
      dlDone_ = i - fromOrdinal + 1;
      continue;
    }
    if (state == JjwxcStore::ChapterState::Unpurchased || state == JjwxcStore::ChapterState::Locked) {
      // Already known to be unreadable: keep the stub, do not ask the server
      // again. Only a refresh or an explicit retry re-requests these.
      if (cacheMode_ == CacheMode::Incremental) {
        if (!haveFile) {
          const bool locked = state == JjwxcStore::ChapterState::Locked;
          if (!writeChapterStub(path, rec, locked)) {
            toc.close();
            storageFail();
            return;
          }
          ++stubs;
        }
        // A stub is packaged but not readable, so it still occupies a spine slot.
        ++packagedBefore;
        ++skipped;
        dlSkipped_ = skipped;
        dlDone_ = i - fromOrdinal + 1;
        continue;
      }
    }

    // One writer per chapter, on its own part file. fetchChapter streams the body
    // while the response is still being parsed, so a rejected chapter can emit
    // bytes before its `code` is known (JjwxcProtocol.h:373-378); aborting the
    // writer discards all of them and the stub below is composed from this
    // record alone. Nothing is ever rolled back into a shared file.
    JjwxcEpub::ChapterWriter writer;
    if (!writer.begin(path, rec.title)) {
      toc.close();
      storageFail();
      return;
    }
    ChapterSinkCtx sink{&writer, false};
    jjwxc::ChapterMeta meta;
    // Two sources, chosen by the catalogue's own isVip flag. Free chapters stay on
    // app-cdn's chapterContent, which serves them anonymously as plaintext JSON with no
    // watermark at all (verified: PUA=0, zero-width=0, no `code` key) -- so cred_ being
    // empty is not a problem there, it is what selects the plaintext branch. Only VIP
    // bodies need the sid, and only they carry the AES envelope, the CSS displacement
    // and the per-session font watermark.
    //
    // This flag is also the refusal branch's answer to "could that request have spent
    // money", so it is named for the path it selects rather than for the chapter.
    const bool servedFromWap = rec.isVip != 0;
    const jjwxc::Status s = servedFromWap
                                ? fetchWapVipChapter(novelId_.c_str(), rec.chapterId, meta,
                                                     &JjwxcActivity::onChapterText, &sink)
                                : jjwxc::fetchChapter(transport_, cred_, novelId_.c_str(), rec.chapterId, scratch, meta,
                                                      &JjwxcActivity::onChapterText, &sink, nullptr, nullptr);
    if (s == jjwxc::Status::Ok && !sink.failed && meta.chapterId != 0 && meta.chapterId != rec.chapterId) {
      // The reply says it served a different chapter than the one asked for. Discard the
      // body rather than write it: this is the check that would have caught the
      // scrolled-tap routing bug, which otherwise wrote an early free chapter's prose
      // into the book under a VIP chapter's title with no error anywhere.
      //
      // A run-level failure, not a per-chapter skip: a mismatch means our own selection
      // logic is wrong, so every remaining chapter would be wrong the same way, and
      // stubbing them would hide that behind a book full of placeholders.
      writer.abort();
      LOG_ERR(kTag, "chapter id mismatch: requested %lu, the reply served %lu",
              static_cast<unsigned long>(rec.chapterId), static_cast<unsigned long>(meta.chapterId));
      jobStatus_ = jjwxc::Status::Protocol;
      jobFailKind_ = FailKind::Protocol;
      toc.close();
      return;
    }
    if (s == jjwxc::Status::Ok && !sink.failed) {
      // Cross-check that costs nothing and makes a routing regression visible in
      // the log instead of in the book: the body's own chapter name must match the
      // catalogue entry it was requested for. Deliberately NOT a gate: an author
      // renaming a chapter after the catalogue was cached is legitimate, and refusing
      // the body would make that chapter permanently uncachable.
      if (meta.name[0] != '\0' && strcmp(meta.name, rec.title) != 0) {
        LOG_ERR(kTag, "chapter %lu body reports a different title: list='%s' body='%s'",
                static_cast<unsigned long>(rec.chapterId), rec.title, meta.name);
      }
      uint32_t bytes = 0;
      if (!writer.finish(bytes)) {
        toc.close();
        storageFail();
        return;
      }
      rec.state = static_cast<uint8_t>(JjwxcStore::ChapterState::Cached);
      rec.localBytes = bytes;
      rec.savedAt = now;
      if (meta.size != 0) rec.remoteSize = meta.size;
      if (!toc.update(i, rec)) {
        toc.close();
        storageFail();
        return;
      }
      if (i < chapterStates_.size()) chapterStates_[i] = rec.state;
      ++written;
      ++readableInRange;
      unknownRefusalStreak = 0;
      if (wantsTarget) targetSpine = static_cast<int>(packagedBefore);
      ++packagedBefore;
      dlBytes_ = dlBytes_.load() + bytes;
      // Polite pacing. JJWXC publishes no rate limit, but sustained machine-speed
      // fetching is exactly what its risk control looks for. Skipped chapters are
      // not requests and are not paced.
      if (i != toOrdinal) vTaskDelay(pdMS_TO_TICKS(kChapterDelayMs));
    } else {
      writer.abort();

      // Decide between "this chapter is not readable by this account" (skip it,
      // leave a placeholder, carry on) and "this run cannot continue" (stop now and
      // say why). Getting it wrong in the first direction costs the user a book
      // full of lies; in the second, it costs them the whole download.
      //
      // The bug this replaces: a chapter the account cannot read was only skipped
      // when the status was PurchaseRequired, i.e. code 70200 -- which belongs to
      // the `buy` endpoint and has never been seen from chapterContent. Every
      // refusal the service actually sends took the abort path instead, so a
      // whole-book cache died at the first unreadable chapter. Measured live on
      // novelId=4465668 with a valid token, the refusals were 1013 (auto-
      // subscription failed, balance too low) and the STRING "1010" (already
      // subscribed / order in flight); statusFromCode() knew neither, so both fell
      // into its `default` arm and reached the screen as "晋江服务端错误". On
      // novelId=3157187 the same situation arrives as 1004, which chapterContent
      // also uses for a dead token -- hence the probe.
      //
      // The rule itself is a pure function in the library so the host tests can pin
      // it; only the probe and the unknown-code streak are stateful.
      const bool vip = chapterLooksVip(rec);
      const jjwxc::TokenLiveness liveness =
          (meta.businessCode == 1004 && vip) ? tokenLiveness() : jjwxc::TokenLiveness::Alive;
      const jjwxc::RefusalVerdict verdict =
          jjwxc::classifyChapterRefusal(s, meta.businessCode, vip, liveness);
      jobDetailCode_ = meta.businessCode;

      const bool skipChapter = (verdict == jjwxc::RefusalVerdict::Unpurchased ||
                                verdict == jjwxc::RefusalVerdict::UnknownRefusal);
      if (verdict == jjwxc::RefusalVerdict::UnknownRefusal) {
        // An unknown code is treated as per-chapter because the last two surprises
        // (1013, 1010) were exactly that -- but bounded, so a rate limit or a
        // client rejection that happens to wear an unknown number cannot be stamped
        // into every remaining chapter of the book.
        if (++unknownRefusalStreak >= kUnknownRefusalLimit) {
          LOG_ERR(kTag, "%d consecutive chapters refused with unknown code %ld; treating it as a run-level failure",
                  (int)unknownRefusalStreak, meta.businessCode);
          jobStatus_ = s;
          break;
        }
      } else {
        unknownRefusalStreak = 0;
      }

      if (skipChapter) {
        // A chapter the catalogue already called author-locked keeps that state:
        // only a refresh re-asks the server about one, and the answer must not
        // silently reclassify it as a purchase problem.
        const bool locked = (state == JjwxcStore::ChapterState::Locked);
        if (!writeChapterStub(path, rec, locked)) {
          toc.close();
          storageFail();
          return;
        }
        rec.state = static_cast<uint8_t>(locked ? JjwxcStore::ChapterState::Locked
                                                : JjwxcStore::ChapterState::Unpurchased);
        rec.savedAt = now;
        rec.localBytes = 0;
        if (!toc.update(i, rec)) {
          toc.close();
          storageFail();
          return;
        }
        if (i < chapterStates_.size()) chapterStates_[i] = rec.state;
        // A stub is packaged but NOT readable: counting it as written is what made
        // a book of 114 real chapters and 72 stubs announce itself as fully cached.
        ++stubs;
        ++skipped;
        ++packagedBefore;
        dlSkipped_ = skipped;
        LOG_INF(kTag, "chapter %lu refused (code=%ld, %s); placeholder written, continuing",
                static_cast<unsigned long>(rec.chapterId), meta.businessCode, jjwxc::statusText(s));
        // Whether this refusal ends the run is a property of the PATH the chapter was
        // requested from, not of any user preference:
        //
        //   * WAP (/vip/<nid>/<cid>) answers an unpurchased VIP chapter with
        //     302 -> /buy/<nid>/<cid>. It declines to serve it and points at the
        //     purchase page; it cannot buy anything. So the placeholder written above
        //     is the whole story and the run carries on. Ending the run here instead
        //     made a selectively purchased book uncachable -- measured on a
        //     197-chapter book:
        //
        //       VIP chapter 20 is not purchased (https://m.jjwxc.net/buy/2169869/20)
        //       chapter 20 refused (code=0, 需要购买); placeholder written, continuing
        //       cached 0 new (20 readable, 1 stubs, 176 skipped), 21 in book
        //
        //     Twenty free chapters in, one stub, and 176 chapters never asked about --
        //     including the ones the account HAD bought -- which also made "重试未购买章"
        //     useless past the first gap, since it hit the same break.
        //   * chapterContent (the App API) runs the account's own server-side auto-
        //     subscription: requesting the chapter IS the purchase attempt (measured:
        //     code 1013 "余额不足，自动购买失败" and the string "1010" already
        //     subscribed). A purchase refusal on that path means the service just
        //     tried to charge the account, so the run stops rather than fire the same
        //     attempt at every remaining chapter. It is only reached for a chapter the
        //     catalogue called free, i.e. when that catalogue's isVip flag is stale.
        //
        // refusalEndsRun() is a pure function in the library so the host tests pin this
        // rule instead of a copy of it. The run still ends Ok: the stub above stands,
        // the book is packaged with everything already on the card, and the completion
        // summary says which chapter it stopped at.
        if (jjwxc::refusalEndsRun(verdict, servedFromWap)) {
          jobStoppedAtPurchase_ = true;
          jobStoppedOrdinal_ = i;
          skipped += toOrdinal - i;
          dlSkipped_ = skipped;
          dlDone_ = i - fromOrdinal + 1;
          LOG_INF(kTag, "purchase refusal on the App API path (code=%ld); ending the run at ordinal %lu",
                  meta.businessCode, static_cast<unsigned long>(i));
          break;
        }
      } else {
        // A dead session, an inconclusive probe, a client-level code, or a
        // transport/decrypt failure: not a property of this chapter. Stop here, keep
        // everything already cached, and let the user act on the real cause.
        const jjwxc::Status cause = (verdict == jjwxc::RefusalVerdict::Inconclusive) ? probeStatus_
                                    : (verdict == jjwxc::RefusalVerdict::NeedLogin)   ? jjwxc::Status::NeedLogin
                                                                                      : s;
        LOG_ERR(kTag, "chapter %lu failed: code=%ld %s (verdict=%d textBytes=%u)",
                static_cast<unsigned long>(rec.chapterId), meta.businessCode, jjwxc::statusText(cause),
                static_cast<int>(verdict), (unsigned)meta.textBytes);
        jobStatus_ = cause;
        break;
      }
    }
    dlDone_ = i - fromOrdinal + 1;
  }
  toc.close();

  // Nothing readable came out of the range. Recorded rather than acted on here:
  // the run may still be worth packaging (other chapters are already on the card),
  // but pollJob() must not then hand the reader a book that lacks the chapter the
  // user asked to read.
  jobRangeUnreadable_ = (readableInRange == 0);
  jobNewlyCached_ = written;
  jobTargetSpine_ = targetSpine;

  // The cover comes from a different host than the API, so it is fetched after
  // the last chapter rather than interleaved with them: one host switch instead of
  // two per chapter. Failure is not fatal -- a book without a cover still
  // packages, opens and reaches the shelf.
  bool coverChanged = false;
  if (!jobCancel_.load() && !Storage.exists(JjwxcStore::coverSourcePath(novelId_.c_str()).c_str())) {
    coverChanged = downloadCover();
    // The detail page draws a thumbnail, not the source JPEG, and this is the run that
    // just produced the source. Building it here costs one decode on a task that is
    // already off the UI thread, and saves the next visit to the page from having to.
    if (coverChanged) buildCoverThumb();
  }
  // The remaining phases are SD-only; holding a socket across them fragments the
  // heap (the same rule WeRead follows at Phase::PackageBook).
  transport_.resetSession();

  JjwxcStore::TocSummary after;
  uint32_t highest = 0;
  if (!JjwxcStore::readTocSummary(novelId_.c_str(), after, highest)) {
    after = before;
  }
  tocSummary_ = after;
  const JjwxcStore::NovelRecord rec = buildNovelRecord(after, after.count);
  dlPath_ = JjwxcStore::finalBookPath(rec);

  if (jobStatus_ != jjwxc::Status::Ok) {
    // Cancelled or failed: the chapters that reached the card stay cached and the
    // next run picks up from them. The metadata is still worth persisting so the
    // "Downloaded" list reports the right count.
    if (!JjwxcStore::saveNovel(rec)) LOG_ERR(kTag, "saveNovel failed for %s", rec.novelId);
    dlPath_.clear();
    return;
  }

  if (written == 0 && stubs == 0 && !coverChanged && Storage.exists(dlPath_.c_str())) {
    // Nothing changed and the artefact is already there: repackaging would only
    // cost SD bandwidth and throw away the reader's pagination for no gain. A new
    // stub counts as a change even though it added no readable chapter, because it
    // adds a spine entry.
    LOG_INF(kTag, "cache unchanged; keeping %s", dlPath_.c_str());
    if (!JjwxcStore::saveNovel(rec)) LOG_ERR(kTag, "saveNovel failed for %s", rec.novelId);
    return;
  }

  if (after.readable == 0) {
    // A book whose every entry would be a "[本章未购买]" stub is not a book: it
    // would take a shelf slot, a Recent entry and a thumbnail, and paging through
    // it would show nothing but refusals. Not an error status -- the summary the
    // message page is about to show explains it far better than "no content".
    LOG_ERR(kTag, "nothing readable to package: %lu packaged, %lu readable, %lu unpurchased",
            static_cast<unsigned long>(after.packaged), static_cast<unsigned long>(after.readable),
            static_cast<unsigned long>(after.unpurchased));
    dlPath_.clear();
    return;
  }

  dlPhase_ = static_cast<uint8_t>(JobPhase::Packaging);
  dlTotal_ = after.packaged;
  dlDone_ = 0;
  // The 4 KB copy buffer is a slice of the PSRAM scratch that held the last
  // response: packaging runs after the final fetchChapter, so the two never
  // overlap and no second buffer is allocated.
  const JjwxcEpub::Result packaged = JjwxcEpub::packageBook(rec, scratch_, kZipBufferBytes, &onPackageCancelled, this,
                                                            &onPackageProgress, this);
  switch (packaged) {
    case JjwxcEpub::Result::Ok:
      break;
    case JjwxcEpub::Result::Cancelled:
      jobStatus_ = jjwxc::Status::Cancelled;
      dlPath_.clear();
      return;
    case JjwxcEpub::Result::Empty:
      jobStatus_ = jjwxc::Status::EmptyResult;
      dlPath_.clear();
      return;
    case JjwxcEpub::Result::Integrity:
    case JjwxcEpub::Result::StorageWrite:
      jobPackageFailed_ = true;
      jobStatus_ = jjwxc::Status::Protocol;
      jobFailKind_ = FailKind::StorageWrite;
      dlPath_.clear();
      return;
  }

  if (!JjwxcStore::saveNovel(rec)) {
    LOG_ERR(kTag, "saveNovel failed for %s", rec.novelId);
    storageFail();
    return;
  }
  invalidateReaderCache(dlPath_);
  // A new or changed book has to reach the shelf: LibraryBuilder only re-walks
  // the card when the dirty marker is set (LibraryBuilder.cpp:1046-1062). WeRead
  // never marked it, which is why its EPUBs only showed up once something else
  // happened to dirty the index.
  if (!library::markLibraryIndexDirty()) LOG_ERR(kTag, "cannot mark the library index dirty");
  LOG_INF(kTag, "cached %lu new (%lu readable, %lu stubs, %lu skipped), %lu in book: %s",
          static_cast<unsigned long>(written), static_cast<unsigned long>(after.readable),
          static_cast<unsigned long>(stubs), static_cast<unsigned long>(skipped),
          static_cast<unsigned long>(after.packaged), dlPath_.c_str());
}

// Launches a cache job for a closed range of 0-based toc ordinals.
void JjwxcActivity::startCaching(uint32_t fromOrdinal, uint32_t toOrdinal, const bool openAfter,
                                 const CacheMode mode) {
  if (tocSummary_.count == 0) {
    showMessage(tr(STR_JJWXC_NO_CATALOGUE), State::BookDetail);
    return;
  }
  if (fromOrdinal > toOrdinal) std::swap(fromOrdinal, toOrdinal);
  if (toOrdinal >= tocSummary_.count) toOrdinal = tocSummary_.count - 1;
  if (fromOrdinal > toOrdinal) {
    showMessage(tr(STR_JJWXC_RANGE_INVALID), State::DownloadRange);
    return;
  }
  // Consumed here rather than on leaving the range page. enter() only drops it when
  // the next state is not DownloadRange, so a confirmed refresh survived its own run:
  // the page title stayed "刷新缓存" afterwards and every later preset became an
  // unconfirmed full re-download, re-requesting every chapter the account had been
  // refused.
  refreshPending_ = false;
  // No token check here on purpose: scanning the range for a VIP chapter would
  // mean up to N SD reads inside an input handler. The job decides per chapter
  // instead -- an unpurchased VIP chapter becomes a placeholder and the run
  // continues, while a session the server rejects stops it with "sign in first"
  // (cacheChapterRange's refusal branch and jjwxc::probeTokenAlive).

  const State origin = state_ == State::ChapterList ? State::ChapterList : State::DownloadRange;
  withNetwork([this, fromOrdinal, toOrdinal, openAfter, mode, origin] {
    launchCacheJob(fromOrdinal, toOrdinal, openAfter, mode, origin);
  },
              origin);
}

void JjwxcActivity::launchCacheJob(const uint32_t fromOrdinal, const uint32_t toOrdinal, const bool openAfter,
                                   const CacheMode mode, const State origin) {
  dlTotal_ = toOrdinal - fromOrdinal + 1;
  dlDone_ = 0;
  dlBytes_ = 0;
  dlSkipped_ = 0;
  jobNewlyCached_ = 0;
  dlPhase_ = 0;
  lastProgressBucket_ = 0;
  lastProgressPhase_ = 0;
  dlTitle_ = novel_.title[0] ? novel_.title : (info_.novelName[0] ? info_.novelName : novelId_);
  jobWhat_ = tr(STR_JJWXC_DOWNLOAD);
  jobNextState_ = origin;
  returnState_ = origin;
  busyText_ = tr(STR_JJWXC_DOWNLOADING);
  cacheMode_ = mode;
  jobWasCache_ = true;
  jobStoppedAtPurchase_ = false;
  jobStoppedOrdinal_ = 0;
  jobTargetSpine_ = -1;
  // Only a single-chapter run aims the reader at one place. A range opens wherever
  // the last session left off, which is what progress.bin is for.
  jobTargetOrdinal_ = (openAfter && fromOrdinal == toOrdinal) ? static_cast<int>(fromOrdinal) : -1;
  state_ = State::Downloading;
  infoLineCount_ = -1;
  detailLayoutValid_ = false;
  fullRefreshPending_ = true;
  requestUpdate();

  launchJob([this, fromOrdinal, toOrdinal] { cacheChapterRange(fromOrdinal, toOrdinal); },
            tr(STR_JJWXC_DOWNLOADING), openAfter);
}

void JjwxcActivity::cacheSingleChapter(const uint32_t ordinal, const bool openAfter) {
  startCaching(ordinal, ordinal, openAfter, CacheMode::Incremental);
}

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

int JjwxcActivity::listTop() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  return safe.y + metrics.headerHeight + metrics.verticalSpacing;
}

int JjwxcActivity::infoBlockHeight() const {
  // BookDetail's block is not a stack of equal lines any more -- it has a picture in
  // it -- so its height comes from the same cached layout the drawing uses.
  if (state_ == State::BookDetail) return detailLayout().height;
  if (state_ == State::Account && UITheme::getInstance().usesCpyLayout()) {
    // Frame 13's header half: the status card (2px ring + 24px padding + a
    // 56px mascot slot), the 账号 group label, and the double rule. This is
    // the sum of the constants renderCpyAccountHeader() draws with.
    constexpr int kCardH = 108;
    return 6 + kCardH + 14 + renderer.getLineHeight(UI_12_FONT_ID) + 6 + 5 + 6;
  }
  const int lines = infoLineCount();
  if (lines <= 0) return 0;
  return lines * renderer.getLineHeight(kSmallFont) + kInfoBlockGap;
}

int JjwxcActivity::infoLineCount() const {
  if (infoLineCount_ < 0) {
    // Walks infoLine() once per state change instead of once per row per frame.
    // The probe buffer is deliberately tiny: infoLine() decides whether a line
    // exists from the source field, not from how much of it fitted.
    char probe[8];
    int count = 0;
    while (infoLine(count, probe, sizeof(probe))) ++count;
    infoLineCount_ = count;
  }
  return infoLineCount_;
}

bool JjwxcActivity::infoLine(const int index, char* buf, const size_t bufSize) const {
  if (buf != nullptr && bufSize > 0) buf[0] = '\0';
  if (index < 0) return false;

  char line[kInfoLineBytes];
  // Only ever holds a formatted integer; the text fields are passed straight to
  // compose() from NovelInfo's own fixed buffers.
  char value[24];
  line[0] = '\0';
  int n = 0;

  // "label  value", or an empty line when the field is absent, so a
  // novelbasicinfo response that omits a field never shows a dangling label.
  // Two spaces rather than punctuation: the separator has to read the same in
  // every language and cannot itself be a translated string.
  const auto compose = [&line](const StrId label, const char* text) {
    if (text == nullptr || text[0] == '\0') {
      line[0] = '\0';
      return;
    }
    snprintf(line, sizeof(line), "%s  %s", I18N.get(label), text);
  };
  // One walk answers both "how many lines are there" (infoLineCount, and so the
  // block height, and so rowTop()/visibleRows()) and "what is line i"
  // (renderInfoBlock). Drawing and layout therefore cannot drift apart, which is
  // what AGENTS.md rule #14 requires of anything the rows below are measured
  // against.
  const auto emit = [&n, &line, index, buf, bufSize]() {
    if (line[0] == '\0') return false;
    if (n++ != index) return false;
    if (buf != nullptr && bufSize > 0) snprintf(buf, bufSize, "%s", line);
    return true;
  };

  switch (state_) {
    case State::BookDetail:
      // Not here any more. The detail block's facts wrap (a ten-tag list is unreadable
      // clipped to one line), and a wrapped fact is not one line, so this state composes
      // its facts in composeDetailFact() and lays them out in buildDetailFacts() -- both
      // driven by detailLayout(), which is still the one geometry source the drawing and
      // the row hit-test share.
      return false;

    case State::DownloadRange:
      snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(tocSummary_.count));
      compose(StrId::STR_JJWXC_DETAIL_CHAPTERS, value);
      if (emit()) return true;
      // readable/total, never packaged/total: a "[本章未购买]" stub is in the book
      // but cannot be read, and reporting it as cached is what made a book of 114
      // real chapters and 72 stubs claim to be complete.
      snprintf(value, sizeof(value), "%lu/%lu", static_cast<unsigned long>(tocSummary_.readable),
               static_cast<unsigned long>(tocSummary_.count));
      compose(StrId::STR_JJWXC_DETAIL_CACHED, value);
      if (emit()) return true;
      if (tocSummary_.unpurchased + tocSummary_.locked > 0) {
        snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(tocSummary_.unpurchased + tocSummary_.locked));
        compose(StrId::STR_JJWXC_DETAIL_BLOCKED, value);
        if (emit()) return true;
      }
      return false;

    case State::ChapterList: {
      snprintf(value, sizeof(value), "%lu/%lu", static_cast<unsigned long>(tocSummary_.readable),
               static_cast<unsigned long>(tocSummary_.count));
      compose(StrId::STR_JJWXC_DETAIL_CACHED, value);
      if (emit()) return true;
      if (tocSummary_.unpurchased + tocSummary_.locked > 0) {
        snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(tocSummary_.unpurchased + tocSummary_.locked));
        compose(StrId::STR_JJWXC_DETAIL_BLOCKED, value);
        if (emit()) return true;
      }
      if (chapters_.empty()) return false;
      const int last = static_cast<int>(chapters_.size()) - 1;
      const bool hasRange = rangeFrom_ >= 0 && rangeTo_ >= 0;
      const int from = std::clamp(hasRange ? rangeFrom_ : 0, 0, last);
      const int to = std::clamp(hasRange ? rangeTo_ : 0, 0, last);
      // The endpoints live in this block now; the one-line header subtitle is
      // used for the action hint instead. Ordinals (+1), not chapterIds: every
      // other place a range is entered or shown -- the custom-range row, both
      // keyboard prompts and startCaching() itself -- speaks ordinals, and the two
      // diverge as soon as the server skips or renumbers a chapter.
      snprintf(line, sizeof(line), "%s  %d    %s  %d", tr(STR_JJWXC_FROM), from + 1, tr(STR_JJWXC_TO), to + 1);
      if (emit()) return true;
      return false;
    }

    default:
      return false;
  }
}

// ---------------------------------------------------------------------------
// The book-detail block: cover, wrapped facts beside it, wrapped blurb under it
// ---------------------------------------------------------------------------

const char* JjwxcActivity::blurbText() const { return intro_.empty() ? info_.introShort : intro_.c_str(); }

size_t JjwxcActivity::blurbLen() const { return intro_.empty() ? strlen(info_.introShort) : intro_.size(); }

bool JjwxcActivity::composeDetailFact(const int index, char* buf, const size_t bufSize,
                                     jjwxc::WrapField* field) const {
  if (field != nullptr) *field = jjwxc::WrapField::Plain;
  if (buf == nullptr || bufSize == 0 || index < 0) return false;
  buf[0] = '\0';

  char line[kInfoLineBytes];
  // Only ever holds a formatted integer; the text fields are passed straight to
  // compose() from NovelInfo's own fixed buffers.
  char value[24];
  line[0] = '\0';
  int n = 0;
  // How the fact being composed may be broken. Reported through `field` rather than
  // derived from `index` downstream: which facts exist depends on the response (a book
  // with nothing blocked has no "blocked" line), so the tags are not at a fixed index.
  jjwxc::WrapField want = jjwxc::WrapField::Plain;

  // "label  value", or an empty line when the field is absent, so a novelbasicinfo
  // response that omits a field never shows a dangling label. Two spaces rather than
  // punctuation: the separator has to read the same in every language and cannot itself
  // be a translated string.
  const auto compose = [&line, &want](const StrId label, const char* text,
                                      const jjwxc::WrapField f = jjwxc::WrapField::Plain) {
    want = f;
    if (text == nullptr || text[0] == '\0') {
      line[0] = '\0';
      return;
    }
    snprintf(line, sizeof(line), "%s  %s", I18N.get(label), text);
  };
  const auto emit = [&]() -> bool {
    if (line[0] == '\0') return false;
    if (n++ != index) return false;
    snprintf(buf, bufSize, "%s", line);
    if (field != nullptr) *field = want;
    return true;
  };

  compose(StrId::STR_JJWXC_DETAIL_AUTHOR, info_.authorName[0] ? info_.authorName : novel_.author);
  if (emit()) return true;
  // A category path ("原创-纯爱-近代现代-爱情") clipped to one line loses its tail, so it
  // breaks at its dashes instead. See JjwxcTextWrap.h for the rule and the host test
  // that pins it.
  compose(StrId::STR_JJWXC_DETAIL_CLASS, info_.novelClass, jjwxc::WrapField::Category);
  if (emit()) return true;

  value[0] = '\0';
  if (info_.chapterCount != 0) {
    snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(info_.chapterCount));
  }
  compose(StrId::STR_JJWXC_DETAIL_CHAPTERS, value);
  if (emit()) return true;

  snprintf(value, sizeof(value), "%lu/%lu", static_cast<unsigned long>(novel_.cachedChapterCount),
           static_cast<unsigned long>(novel_.remoteChapterCount));
  compose(StrId::STR_JJWXC_DETAIL_CACHED, value);
  if (emit()) return true;

  if (novel_.packagedChapterCount > novel_.cachedChapterCount) {
    snprintf(value, sizeof(value), "%lu",
             static_cast<unsigned long>(novel_.packagedChapterCount - novel_.cachedChapterCount));
    compose(StrId::STR_JJWXC_DETAIL_BLOCKED, value);
    if (emit()) return true;
  }

  compose(StrId::STR_JJWXC_DETAIL_SIZE, info_.sizeText);
  if (emit()) return true;

  if (info_.vipChapterId != 0) {
    snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(info_.vipChapterId));
    compose(StrId::STR_JJWXC_DETAIL_VIP_FROM, value);
  } else if (info_.chapterCount != 0) {
    want = jjwxc::WrapField::Plain;
    snprintf(line, sizeof(line), "%s", tr(STR_JJWXC_DETAIL_ALL_FREE));
  }
  if (emit()) return true;

  compose(StrId::STR_JJWXC_DETAIL_LATEST, info_.lastChapterName);
  if (emit()) return true;
  compose(StrId::STR_JJWXC_DETAIL_UPDATED, info_.renewDate);
  if (emit()) return true;
  // A ten-tag list is exactly as unreadable clipped as the category path was, and for
  // the same reason: it is a list, not a sentence. Broken at its separators so no tag is
  // ever split in half.
  compose(StrId::STR_JJWXC_DETAIL_TAGS, info_.novelTags, jjwxc::WrapField::Tags);
  if (emit()) return true;
  // The blurb is deliberately NOT one of these facts. Clipping novelIntro to a single
  // 192-byte row is what made the detail page read as empty: the field is ~930
  // characters for a normal book and one line of it is a teaser with the end cut off. It
  // is wrapped over as many lines as fit under this block instead -- see detailLayout()
  // and renderBookDetail(), which share one geometry source.
  return false;
}

void JjwxcActivity::buildDetailFacts(const int wrapWidth) const {
  factText_.clear();
  factLines_.clear();
  const auto measure = [this](const char* s, const size_t n) { return measureTextWidth(s, n, kSmallFont); };
  char buf[kInfoLineBytes];
  for (int i = 0;; ++i) {
    jjwxc::WrapField field = jjwxc::WrapField::Plain;
    if (!composeDetailFact(i, buf, sizeof(buf), &field)) break;
    const size_t textLen = strlen(buf);
    if (textLen == 0) continue;
    if (field == jjwxc::WrapField::Plain || wrapWidth <= 0) {
      // One line, clipped to the column exactly as before this page could wrap.
      if (wrapWidth > 0) truncateToWidth(renderer, kSmallFont, buf, wrapWidth);
      const size_t keep = std::min(strlen(buf), static_cast<size_t>(0xFFFF));
      if (keep == 0) continue;
      const auto offset = static_cast<uint32_t>(factText_.size());
      factText_.append(buf, keep);
      factLines_.push_back({offset, static_cast<uint16_t>(keep)});
      continue;
    }
    // Wrapped: each line's own bytes are appended, minus the separators the break
    // consumed, so a continuation line never starts with a dangling space. The offsets
    // therefore index factText_, not the composed line -- which is what lets the drawing
    // loop copy a line out without composing or measuring anything.
    for (size_t pos = 0; pos < textLen;) {
      const size_t n = jjwxc::wrapLineLen(buf, textLen, pos, wrapWidth, field, measure);
      if (n == 0) break;
      size_t keep = std::min(n, textLen - pos);
      while (keep > 0 && (buf[pos + keep - 1] == ' ' || buf[pos + keep - 1] == '\t')) --keep;
      if (keep > 0 && keep <= 0xFFFF) {
        const auto offset = static_cast<uint32_t>(factText_.size());
        factText_.append(buf + pos, keep);
        factLines_.push_back({offset, static_cast<uint16_t>(keep)});
      }
      pos += n;
    }
  }
}

bool JjwxcActivity::detailFactLine(const int index, char* buf, const size_t bufSize) const {
  if (buf == nullptr || bufSize == 0) return false;
  buf[0] = '\0';
  if (index < 0 || static_cast<size_t>(index) >= factLines_.size()) return false;
  const auto& wl = factLines_[static_cast<size_t>(index)];
  if (wl.offset >= factText_.size()) return false;
  const size_t avail = factText_.size() - wl.offset;
  copyWrappedLine(buf, bufSize, factText_.data() + wl.offset, std::min<size_t>(wl.bytes, avail));
  return true;
}

int JjwxcActivity::measureTextWidth(const char* text, const size_t len, const int fontId) const {
  if (text == nullptr || len == 0) return 0;
  int width = 0;
  char glyph[8];
  for (size_t pos = 0; pos < len;) {
    const size_t n = jjwxc::utf8CharLen(text, len, pos);
    if (n == 0 || n >= sizeof(glyph)) break;  // not a UTF-8 lead: stop rather than guess
    memcpy(glyph, text + pos, n);
    glyph[n] = '\0';
    width += renderer.getTextAdvanceX(fontId, glyph, EpdFontFamily::REGULAR);
    pos += n;
  }
  return width;
}

size_t JjwxcActivity::measureWrappedLine(const char* text, const size_t textLen, const size_t start, const int fontId,
                                        const int maxWidth) const {
  // One greedy walk, shared by the counting pass and the drawing pass, so the block
  // height and what actually appears cannot disagree. The rules live in JjwxcTextWrap.h
  // (pure, host-tested); this only supplies the renderer's glyph advances.
  return jjwxc::wrapLineLen(text, textLen, start, maxWidth, jjwxc::WrapField::Plain,
                            [this, fontId](const char* s, const size_t n) { return measureTextWidth(s, n, fontId); });
}

const JjwxcActivity::DetailLayout& JjwxcActivity::detailLayout() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int contentWidth = std::max(0, safe.width - 2 * metrics.contentSidePadding);
  const size_t blurbBytes = blurbLen();
  // Recomputed on a state change, on a content-width change, on the expand/collapse
  // toggle and when the blurb itself changed -- never per frame, because counting
  // wrapped lines measures every code point against the font.
  if (detailLayoutValid_ && detailLayout_.contentWidth == contentWidth &&
      detailLayout_.expanded == blurbExpanded_ && blurbLinesForLen_ == blurbBytes)
    return detailLayout_;

  DetailLayout L;
  L.contentWidth = contentWidth;
  L.expanded = blurbExpanded_;
  const int factLineH = renderer.getLineHeight(kSmallFont);
  const int blurbLineH = renderer.getLineHeight(kListFont);
  // Same bottom edge visibleRows() uses, so the block and the action rows below it are
  // measured against each other rather than against the raw panel.
  const int available = detailViewportHeight();
  // The rows are the point of the page: a blurb that pushed them off the panel would be
  // both unreadable and unreachable, since the hit-test below would report a viewport
  // with nothing in it. Collapsed, the block therefore gets only what is left once the
  // first kDetailRowsReserve rows are paid for; expanded, it gets the whole viewport and
  // the page scrolls instead (maxDetailScroll()).
  const int rowsReserve = blurbExpanded_
                              ? 0
                              : std::min(static_cast<int>(rows_.size()), kDetailRowsReserve) * rowHeight();
  // Everything the block may cost, kInfoBlockGap included, so that
  // L.height + rowsReserve <= available holds by construction. That inequality is the
  // whole guarantee the collapsed page rests on: rowTop() = listTop() + L.height, so the
  // reserved rows end at rowTop() + rowsReserve <= viewportBottom.
  const int budget = std::max(0, available - rowsReserve - kInfoBlockGap);

  // Cover slot. Reserved when a thumbnail is open OR when a cover URL is known -- the
  // second case draws the theme's placeholder, so an offline book and a book whose
  // download failed keep the same shape instead of collapsing the layout.
  const bool wantCover =
      coverBitmap_ != nullptr || info_.coverUrl[0] != '\0' || novel_.coverUrl[0] != '\0';
  if (wantCover && contentWidth > 0) {
    int coverW = std::min(kCoverThumbWidth, contentWidth * 40 / 100);
    int coverH = coverW * 7 / 5;  // the service's own 300x420 aspect
    // Never taller than what is left above the rows once the blurb's heading and its gap
    // are paid for.
    const int maxH = std::max(0, budget - blurbLineH - kBlurbGap);
    if (coverH > maxH) {
      coverH = maxH;
      coverW = coverH * 5 / 7;
    }
    if (coverW >= kCoverMinWidth && coverH >= kCoverMinWidth) {
      L.coverW = coverW;
      L.coverH = coverH;
    }
  }
  L.factX = L.coverW > 0 ? L.coverW + kCoverGap : 0;
  L.factWidth = std::max(0, contentWidth - L.factX);

  // The facts, wrapped at the column width. Built before the height is settled because
  // the height IS the wrapped line count; nothing above depends on that count, so there
  // is no cycle to break.
  buildDetailFacts(L.factWidth);
  const int factTotal = static_cast<int>(factLines_.size());
  int factLines = factTotal;
  // A wrapped fact column can be taller than the whole panel -- sixteen lines for a book
  // with a long category path, a long latest-chapter name and ten tags -- and the action
  // rows still have to be on the first screen. Collapsed, the column is therefore cut
  // back to the budget and factCut says so; the expand row is what brings the rest back,
  // so nothing is lost, only deferred.
  if (!blurbExpanded_ && factLineH > 0 && factTotal * factLineH > budget) {
    factLines = std::max(0, budget / factLineH);
    L.factCut = factLines < factTotal;
  }
  L.factLines = factLines;

  // The top band is whichever of the picture and the fact column is taller; the two
  // sit side by side, so the shorter one simply ends early.
  int y = std::max(L.coverH, factLines * factLineH);

  L.blurbX = 0;
  L.blurbWidth = contentWidth;
  blurbLines_.clear();
  blurbLinesForLen_ = blurbBytes;
  // CPY (frame 12): the blurb lives BELOW the pill band, so it never competes
  // with the actions for the first screen -- it is not part of this block's
  // height at all, and nothing about it is ever cut (the page scrolls).
  const bool cpy = UITheme::getInstance().usesCpyLayout();
  if (blurbBytes > 0 && L.blurbWidth > 0) {
    // Collapsed: only as many wrapped lines as still leave the reserved rows inside the
    // viewport, which can legitimately be zero. Expanded: all of them, and the page
    // scrolls. The heading is not free, so it comes out of the room first.
    const int room = budget - y - kBlurbGap - blurbLineH;
    const int linesThatFit = room > 0 && blurbLineH > 0 ? room / blurbLineH : 0;
    const int maxLines =
        cpy ? kMaxBlurbLines : std::clamp(blurbExpanded_ ? kMaxBlurbLines : linesThatFit, 0, kMaxBlurbLines);
    if (maxLines > 0) {
      if (!cpy) {
        y += kBlurbGap;
        L.blurbY = y;
        y += blurbLineH;  // the heading
      }
      const char* text = blurbText();
      size_t pos = 0;
      // Stops at the budget: one line short of the whole paragraph, which is enough to
      // know the text was cut without measuring a 900-character blurb that cannot be
      // shown collapsed anyway.
      while (pos < blurbBytes && static_cast<int>(blurbLines_.size()) < maxLines) {
        const size_t n = measureWrappedLine(text, blurbBytes, pos, kListFont, L.blurbWidth);
        if (n == 0) break;
        blurbLines_.push_back({static_cast<uint32_t>(pos), static_cast<uint16_t>(std::min<size_t>(n, 0xFFFF))});
        pos += n;
      }
      L.blurbLines = static_cast<int>(blurbLines_.size());
      L.blurbCut = !cpy && pos < blurbBytes;
      if (!cpy) y += L.blurbLines * blurbLineH;
    }
  }

  // Nothing at all to show -- no metadata, no cover, no blurb, which is what an
  // offline book that was never catalogued looks like -- must cost no height, exactly
  // as the old line-based block did, or the action rows would sit 12 px lower for no
  // reason.
  const int content = std::max(y, L.coverH);
  L.height = content > 0 ? content + kInfoBlockGap : 0;
  detailLayout_ = L;
  detailLayoutValid_ = true;
  return detailLayout_;
}

int JjwxcActivity::blockTop() const { return listTop() - (state_ == State::BookDetail ? detailScroll_ : 0); }

int JjwxcActivity::rowTop() const { return blockTop() + infoBlockHeight(); }

int JjwxcActivity::rowHeight() const {
  // CPY's list pages are all the design's one-line rows (frame 14's .lrow,
  // frame 13's .row: both 96px) -- every state that draws rows through
  // renderCpyPlainRows()/renderCpyChapterRows() must report that height here,
  // or the rows silently fall back to the old two-line rhythm. BookDetail's
  // "rows" are frame 12's pill band, whose height comes from the pill layout
  // itself. The smaller kMaxRows-era cap is unaffected -- this only changes
  // how tall each of the same rows is drawn and hit.
  if (UITheme::getInstance().usesCpyLayout()) {
    if (state_ == State::BookDetail) return cpyDetailPillLayout(0, nullptr, 0);
    if (state_ == State::ChapterList || state_ == State::Account || state_ == State::Menu ||
        state_ == State::Shelf || state_ == State::Library || state_ == State::SearchResults ||
        state_ == State::DownloadRange) {
      return 96;
    }
  }
  return renderer.getLineHeight(kListFont) + renderer.getLineHeight(kSmallFont) + 10;
}

int JjwxcActivity::detailViewportBottom() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  // The theme's safe area is already inside the panel; the panel height the renderer
  // reports is the hard bound (rule #8 -- never a literal panel size in an activity).
  return std::min(safe.y + safe.height - metrics.verticalSpacing, renderer.getScreenHeight());
}

int JjwxcActivity::detailViewportHeight() const { return std::max(0, detailViewportBottom() - listTop()); }

int JjwxcActivity::visibleRows() const {
  const int bottom = detailViewportBottom();
  const int h = rowHeight();
  return h > 0 ? std::max(1, (bottom - rowTop()) / h) : 1;
}

int JjwxcActivity::maxDetailScroll() const {
  if (state_ != State::BookDetail) return 0;
  const int blockH = infoBlockHeight();
  const int rowsH = static_cast<int>(rows_.size()) * rowHeight();
  // CPY (frame 12): the blurb sits below the pill band and is the page's tail,
  // so it is what the extra scroll range is for. The pill hit-test guards
  // against taps above listTop when the band has scrolled up; the block-height
  // cap below exists for the default layout's geometry assumptions.
  int below = 0;
  const bool cpy = UITheme::getInstance().usesCpyLayout();
  if (cpy && blurbLen() > 0 && detailLayout().blurbLines > 0) {
    const int blurbLineH = renderer.getLineHeight(kListFont);
    below = kBlurbGap + blurbLineH * (1 + detailLayout().blurbLines) + kCpyBlurbRuleBlock;
  }
  const int overflow = blockH + rowsH + below - detailViewportHeight();
  if (overflow <= 0) return 0;
  if (cpy) return overflow;
  // Never further than the block's own height. rowTop() = listTop() - detailScroll_ +
  // blockH then stays >= listTop(), which is what keeps renderRows()' clip, its scroll
  // hint and rowTouch()'s "a tap above `top` is not a row" on the geometry they were
  // written for: the rows can be pushed BELOW the viewport, never above it.
  return std::min(blockH, overflow);
}

void JjwxcActivity::clampDetailScroll() { detailScroll_ = std::clamp(detailScroll_, 0, maxDetailScroll()); }

int JjwxcActivity::detailPageSize() const {
  // A page of the content viewport, less one line of text so the reader keeps a line of
  // context across the turn. Never smaller than one row, or a page gesture would crawl.
  return std::max(rowHeight(), detailViewportHeight() - renderer.getLineHeight(kListFont));
}

bool JjwxcActivity::scrollDetailByPage(const int pages) {
  if (pages == 0) return false;
  const int maxScroll = maxDetailScroll();
  if (maxScroll <= 0) return false;
  const int next = std::clamp(detailScroll_ + pages * detailPageSize(), 0, maxScroll);
  if (next == detailScroll_) return false;  // already at that end: let the rows page
  detailScroll_ = next;
  requestUpdate();
  return true;
}

void JjwxcActivity::ensureDetailRowVisible() {
  const int h = rowHeight();
  if (h <= 0 || selected_ < 0 || static_cast<size_t>(selected_) >= rows_.size()) return;
  // scroll_ is 0 in this state, so row i sits at rowTop() + i * h.
  const int y = rowTop() + selected_ * h;
  const int bottom = detailViewportBottom();
  if (y < listTop()) {
    detailScroll_ -= listTop() - y;
  } else if (y + h > bottom) {
    detailScroll_ += y + h - bottom;
  }
  clampDetailScroll();
}

void JjwxcActivity::ensureVisible() {
  if (state_ == State::BookDetail) {
    // One scroll for the whole page. The rows are laid out from rowTop() in order and the
    // PAGE moves to follow the selection, so the row window stays at 0 and cannot
    // disagree with the block above it -- which is what two independent scrolls would do.
    scroll_ = 0;
    ensureDetailRowVisible();
    return;
  }
  const int vis = visibleRows();
  if (selected_ < scroll_) scroll_ = selected_;
  else if (selected_ >= scroll_ + vis) scroll_ = selected_ - vis + 1;
  if (scroll_ < 0) scroll_ = 0;
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

void JjwxcActivity::renderHeader(const char* title, const char* subtitle) const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const Rect header{safe.x, safe.y, safe.width, metrics.headerHeight};
  GUI.drawHeader(renderer, header, title);
  if (subtitle && subtitle[0]) {
    renderer.drawText(kSmallFont, safe.x + metrics.contentSidePadding,
                      header.y + header.height - renderer.getLineHeight(kSmallFont), subtitle, true);
  }
}

void JjwxcActivity::renderRows() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int x = safe.x + metrics.contentSidePadding;
  const int h = rowHeight();
  const int viewportBottom = detailViewportBottom();
  // BookDetail scrolls its whole page, so an expanded blurb can push the row viewport
  // off the bottom entirely. There is then nothing to draw, nothing to hit-test and
  // nothing wrong: this is a state, not a fault, and both the empty-list message and the
  // geometry warning below would be noise (or worse, off-screen drawing).
  if (rowTop() >= viewportBottom) return;
  if (rows_.empty()) {
    renderer.drawCenteredText(kBodyFont, rowTop() + rowHeight(), tr(STR_JJWXC_EMPTY));
    return;
  }
  if (UITheme::getInstance().usesCpyLayout() && state_ == State::ChapterList) {
    renderCpyChapterRows();
    return;
  }
  if (UITheme::getInstance().usesCpyLayout() && state_ == State::Account) {
    renderCpyPlainRows(true);
    return;
  }
  if (UITheme::getInstance().usesCpyLayout() && state_ == State::BookDetail) {
    renderCpyDetailPills();
    return;
  }
  if (UITheme::getInstance().usesCpyLayout()) {
    // The remaining app lists -- menu, shelf, library, search, range presets
    // -- take the same row language; short action menus ride in the card.
    renderCpyPlainRows(state_ == State::Menu || state_ == State::DownloadRange);
    return;
  }
  const int vis = visibleRows();
  const int last = std::min(scroll_ + vis, static_cast<int>(rows_.size()));

  // Clipped to the list viewport. The device log showed ~20,000 "GFX !! Outside range"
  // errors in under three seconds -- a row band drawn from y=1259 to y=3045 on a 1216-px
  // screen, at ~162 px spacing, which is rowHeight(). Every one of those is a wasted
  // per-pixel bounds check and a log line that buries the errors worth reading, and on an
  // e-ink device the frame that produced them took 1393 ms.
  //
  // The clip contains it; it does not explain it. Nothing in this function should be able
  // to produce those coordinates -- `last` is bounded by rows_.size() and `y` by vis -- so
  // one of rowTop(), rowHeight() or visibleRows() returned something impossible, and the
  // geometry dump below is what identifies which. ClipScope is the same tool three other
  // activities in this repo use for exactly this symptom.
  const GfxRenderer::ClipScope clip(renderer, safe.x, rowTop(), safe.width,
                                    viewportBottom > rowTop() ? viewportBottom - rowTop() : 0);
  // `vis` has a floor of 1, so a page that leaves room for LESS than one row (an expanded
  // blurb, or a fact column that had to be cut) satisfies rowTop() + vis*h > bottom while
  // being perfectly sane. Only the impossible cases are reported: a per-frame LOG_ERR that
  // fires on a legitimate state is exactly the log flood this clip exists to stop.
  const int roomBelow = viewportBottom - rowTop();
  if (scroll_ < 0 || vis <= 0 || (roomBelow >= h && rowTop() + vis * h > viewportBottom)) {
    LOG_ERR(kTag, "list geometry is off-screen: rowTop=%d rowH=%d vis=%d scroll=%d rows=%u last=%d bottom=%d",
            rowTop(), h, vis, scroll_, (unsigned)rows_.size(), last, viewportBottom);
  }

  for (int i = scroll_; i < last; ++i) {
    const int y = rowTop() + (i - scroll_) * h;
    const Rect rowRect{safe.x, y, safe.width, h};
    const bool selected = (i == selected_);
    bool foregroundBlack = true;
    if (selected) foregroundBlack = GUI.drawSelectionBackground(renderer, rowRect);

    const int textY = y + 5;
    renderer.drawText(kListFont, x, textY, rows_[i].title.c_str(), foregroundBlack,
                      selected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    if (!rows_[i].subtitle.empty()) {
      renderer.drawText(kSmallFont, x, textY + renderer.getLineHeight(kListFont) + 2, rows_[i].subtitle.c_str(),
                        foregroundBlack);
    }
  }

  // Scroll hints, since a list can be far longer than one screen.
  if (scroll_ > 0) renderer.drawText(kSmallFont, x, rowTop() - renderer.getLineHeight(kSmallFont), "▲", true);
  if (last < static_cast<int>(rows_.size())) {
    char hint[48];
    snprintf(hint, sizeof(hint), "▼ %d/%zu", selected_ + 1, rows_.size());
    // Clamped into the viewport. When the list fills the screen, `last - scroll_ == vis`
    // and this lands one whole row BELOW the last visible row, i.e. off the bottom --
    // which is where a large share of those Outside range errors came from. It now sits
    // in the leftover band under the last row, or over that row's empty lower half when
    // there is no band, which is readable and on-screen either way.
    const int lineH = renderer.getLineHeight(kSmallFont);
    const int maxY = viewportBottom - lineH;
    int hintY = rowTop() + (last - scroll_) * h + 2;
    if (hintY > maxY) hintY = maxY;
    if (hintY < rowTop()) hintY = rowTop();
    renderer.drawText(kSmallFont, x, hintY, hint, true);
  }
}

// Design frame 14's chapter rows: a monospace-looking number gutter, the title,
// and either the range marker (起/止) or the cache-state tag at the right end.
// The row language is the design's .lrow -- 96px, 32px side padding -- and the
// cursor borrows the shelf list's whole-row inversion. A black row is therefore
// one of two things, and the marker text tells them apart: an endpoint carries
// 起/止, a cursor does not. Drawn and hit on one geometry (rowHeight()/rowTop())
// exactly like the default renderer.
void JjwxcActivity::renderCpyChapterRows() const {
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int top = rowTop();
  const int bottom = detailViewportBottom();
  const int h = rowHeight();
  const int sidePad = 32;  // the design's .lrow padding, not metrics: frame 14 is explicit
  const int x0 = safe.x + sidePad;
  const int rightX = safe.x + safe.width - sidePad;
  constexpr int kGutter = 56;  // .lrow .no width
  constexpr int kGap = 16;     // .lrow gap
  const int titleX = x0 + kGutter + kGap;
  const int titleLine = renderer.getLineHeight(kListFont);
  const int smallLine = renderer.getLineHeight(kSmallFont);

  const bool haveRange = rangeFrom_ >= 0 && rangeTo_ >= 0;
  const int lo = haveRange ? std::min(rangeFrom_, rangeTo_) : -1;
  const int hi = haveRange ? std::max(rangeFrom_, rangeTo_) : -1;

  const GfxRenderer::ClipScope clip(renderer, safe.x, top, safe.width, bottom > top ? bottom - top : 0);
  const int last = std::min(scroll_ + visibleRows(), static_cast<int>(rows_.size()));
  char buf[48];
  for (int i = scroll_; i < last; ++i) {
    const int y = top + (i - scroll_) * h;
    const bool isStart = haveRange && i == lo;
    const bool isEnd = haveRange && i == hi;
    const bool cursor = i == selected_;
    const bool inverted = isStart || isEnd || cursor;
    if (inverted) renderer.fillRect(safe.x, y, safe.width, h, true);

    // The number gutter is the row's ordinal, one-based and zero-padded, so the
    // column has a stable width (the design shows 019, not 19).
    snprintf(buf, sizeof(buf), "%03d", i + 1);
    renderer.drawText(kSmallFont, x0, y + (h - smallLine) / 2, buf, !inverted);

    renderer.drawText(kListFont, titleX, y + (h - titleLine) / 2, rows_[i].title.c_str(), !inverted);

    if (isStart || isEnd) {
      // Marker, not tag: the design puts 起/止 where the tag would sit. A
      // one-chapter range is both, and shows both.
      const char* marker = isStart && isEnd ? nullptr : (isStart ? tr(STR_JJWXC_RANGE_MARK_FROM) : tr(STR_JJWXC_RANGE_MARK_TO));
      if (marker) {
        const int w = renderer.getTextWidth(kListFont, marker);
        renderer.drawText(kListFont, rightX - w, y + (h - titleLine) / 2, marker, !inverted);
      } else {
        snprintf(buf, sizeof(buf), "%s·%s", tr(STR_JJWXC_RANGE_MARK_FROM), tr(STR_JJWXC_RANGE_MARK_TO));
        const int w = renderer.getTextWidth(kListFont, buf);
        renderer.drawText(kListFont, rightX - w, y + (h - titleLine) / 2, buf, !inverted);
      }
    } else {
      const uint8_t rawState = i < static_cast<int>(chapterStates_.size()) ? chapterStates_[i] : 0;
      const bool isVip = i < static_cast<int>(chapters_.size()) && chapters_[i].isVip;
      // One tag, as the design draws it -- VIP rides inside it rather than
      // getting a second chip, because on this page the only decision a VIP
      // flag feeds is whether an unpurchased row will stay dark.
      snprintf(buf, sizeof(buf), "%s%s", stateLabel(rawState), isVip ? " · VIP" : "");
      const int textW = renderer.getTextWidth(kSmallFont, buf);
      const int padX = 10;  // .lrow .tag padding: 2px 10px
      const int tagW = textW + padX * 2;
      const int tagH = smallLine + 8;
      const int tagX = rightX - tagW;
      const int tagY = y + (h - tagH) / 2;
      renderer.drawRoundedRect(tagX, tagY, tagW, tagH, 1, 8, !inverted);
      renderer.drawText(kSmallFont, tagX + padX, tagY + (tagH - smallLine) / 2, buf, !inverted);
    }

    // The design's hairline under every row (border-bottom: 1px). Invisible on
    // an inverted row either way, so no branch.
    renderer.drawLine(safe.x, y + h - 1, safe.x + safe.width, y + h - 1, true);
  }

  // Position readout, the shelf's language ("12/69") rather than the old "▼
  // n/m" hint. Clamped into the leftover band exactly like the default
  // renderer's hint: under the last row, or over its empty lower half.
  if (!rows_.empty()) {
    snprintf(buf, sizeof(buf), "%d / %d", selected_ + 1, static_cast<int>(rows_.size()));
    const int w = renderer.getTextWidth(kSmallFont, buf);
    const int maxY = bottom - smallLine;
    int hintY = top + (last - scroll_) * h + 4;
    if (hintY > maxY) hintY = maxY;
    if (hintY < top) hintY = top;
    renderer.drawText(kSmallFont, rightX - w, hintY, buf, true);
  }
}

// Design frame 13's header half: the status card -- mascot, state, one honest
// detail line -- then the 账号 group label and the design's double rule. The
// drawn segments and infoBlockHeight()'s sum are the same constants, so the
// rows below cannot drift off the panel (AGENTS.md rule #14).
void JjwxcActivity::renderCpyAccountHeader() const {
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  constexpr int kSidePad = 32;
  constexpr int kCardH = 108;  // ring included
  constexpr int kPad = 24;
  constexpr int kDuckSlot = 56;
  constexpr int kDuck = 36;
  const int x = safe.x + kSidePad;
  const int w = safe.width - kSidePad * 2;
  const int y = listTop() + 6;

  GUI.drawCardFrame(renderer, Rect{x, y, w, kCardH}, false);
  // The design's 56px mascot slot, the 36px stand asset centred in it.
  CpyTheme::drawDuckStand(renderer, x + kPad + (kDuckSlot - kDuck) / 2, y + kPad + (kDuckSlot - kDuck) / 2);

  const int textX = x + kPad + kDuckSlot + 18;
  const int titleLine = renderer.getLineHeight(kListFont);
  const int smallLine = renderer.getLineHeight(kSmallFont);
  const bool loggedIn = haveSession();
  char detail[64] = {};
  if (loggedIn) {
    // "Synced" is a claim. Only the loaded shelf can back it, so the count
    // appears once the shelf has actually been fetched this session; before
    // that the line stays honest about what is known.
    if (!shelf_.empty()) {
      snprintf(detail, sizeof(detail), tr(STR_JJWXC_SESSION_SHELF_FMT),
               static_cast<unsigned long>(shelf_.size()));
    } else {
      snprintf(detail, sizeof(detail), "%s", tr(STR_JJWXC_SESSION_OK));
    }
  }
  const char* status = loggedIn ? tr(STR_JJWXC_LOGGED_IN) : tr(STR_JJWXC_NEED_LOGIN);
  const int blockH = titleLine + (detail[0] ? 4 + smallLine : 0);
  const int ty = y + kPad + (kDuckSlot - blockH) / 2;
  renderer.drawText(kListFont, textX, ty, status, true, EpdFontFamily::BOLD);
  if (detail[0]) renderer.drawText(kSmallFont, textX, ty + titleLine + 4, detail, true);

  // .grp + .dbl: the group label, then two hairlines 4px apart.
  int gy = y + kCardH + 14;
  renderer.drawText(UI_12_FONT_ID, x, gy, tr(STR_JJWXC_ACCOUNT), true, EpdFontFamily::BOLD);
  gy += renderer.getLineHeight(UI_12_FONT_ID) + 6;
  renderer.drawLine(x, gy, x + w, gy, true);
  renderer.drawLine(x, gy + 4, x + w, gy + 4, true);
}

// Design frame 13's rows half: single-line 96px rows, the subtitle as the
// row's right-hand value, chevrons in the CPY two-line idiom, and the shelf
// list's whole-row inversion for the cursor. `withCard` wraps short action
// lists (account, menu, range presets) in the design's card; long browsing
// lists (shelf, library, search) stay plain so the card's side padding does
// not eat the value column.
void JjwxcActivity::renderCpyPlainRows(const bool withCard) const {
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  constexpr int kSidePad = 32;
  constexpr int kPad = 24;  // .row padding: 0 24px, inside the ring
  const int top = rowTop();
  const int h = rowHeight();
  const int n = static_cast<int>(rows_.size());
  if (n <= 0) return;
  const int bottom = detailViewportBottom();

  int textX = safe.x + kSidePad;
  int rightX = safe.x + safe.width - kSidePad;
  int cardX = 0;
  int cardW = 0;
  if (withCard) {
    cardX = safe.x + kSidePad;
    cardW = safe.width - kSidePad * 2;
    // The card wraps the rows: 2px ring above the first and below the last.
    GUI.drawCardFrame(renderer, Rect{cardX, top - 4, cardW, n * h + 8}, false);
    textX = cardX + 2 + kPad;
    rightX = cardX + cardW - 2 - kPad;
  }
  const int titleLine = renderer.getLineHeight(kListFont);
  const int smallLine = renderer.getLineHeight(kSmallFont);
  const GfxRenderer::ClipScope clip(renderer, safe.x, top, safe.width, std::max(0, bottom - top));

  const int last = std::min(scroll_ + visibleRows(), n);
  for (int i = scroll_; i < last; ++i) {
    const int y = top + (i - scroll_) * h;
    const bool cursor = i == selected_;
    if (cursor) {
      renderer.fillRect(withCard ? cardX + 2 : safe.x, y, withCard ? cardW - 4 : safe.width, h, true);
    }
    if (i > 0) renderer.drawLine(textX, y, rightX, y, true);
    renderer.drawText(kListFont, textX, y + (h - titleLine) / 2, rows_[i].title.c_str(), !cursor,
                      cursor ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    if (!rows_[i].subtitle.empty()) {
      // The stored login name can be long; clip it so it never reaches the
      // chevron. Half the free width is the cap, so the title keeps its half.
      char val[64];
      snprintf(val, sizeof(val), "%s", rows_[i].subtitle.c_str());
      truncateToWidth(renderer, kSmallFont, val, std::max(24, (rightX - textX) / 2));
      const int valW = renderer.getTextWidth(kSmallFont, val);
      renderer.drawText(kSmallFont, rightX - 24 - valW, y + (h - smallLine) / 2, val, !cursor);
    }
    const int cy = y + h / 2;
    renderer.drawLine(rightX - 6, cy - 7, rightX, cy, 2, !cursor);
    renderer.drawLine(rightX, cy, rightX - 6, cy + 7, 2, !cursor);
  }
}

// Frame 12's action pills: the same rows_ actions, left to right at the design's
// 64px pill height, wrapped onto another line when the page width runs out.
// Returns the band height -- what rowHeight() reports, so the collapsed layout's
// row reserve pays for the whole band -- and optionally fills the per-pill rects
// the drawing and the tap test share.
int JjwxcActivity::cpyDetailPillLayout(const int top, Rect* out, const int maxOut) const {
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  constexpr int kSidePad = 32;  // the design's pill-row padding: 24px 32px
  constexpr int kPadX = 30;     // .pill padding: 0 30px
  constexpr int kGap = 14;      // .chips gap
  constexpr int kPillH = 64;    // .pill height
  constexpr int kBandPad = 8;
  const int left = safe.x + kSidePad;
  const int right = safe.x + safe.width - kSidePad;
  const int n = static_cast<int>(rows_.size());
  int x = left;
  int y = top + kBandPad;
  int lines = 1;
  for (int i = 0; i < n; ++i) {
    const int w = renderer.getTextWidth(UI_10_FONT_ID, rows_[i].title.c_str()) + kPadX * 2;
    if (x > left && x + w > right) {
      x = left;
      y += kPillH + kGap;
      ++lines;
    }
    if (out != nullptr && i < maxOut) out[i] = Rect{x, y, w, kPillH};
    x += w + kGap;
  }
  return lines * kPillH + (lines - 1) * kGap + kBandPad * 2;
}

void JjwxcActivity::renderCpyDetailPills() const {
  const int n = static_cast<int>(rows_.size());
  if (n <= 0) return;
  const int top = rowTop();
  if (top >= detailViewportBottom()) return;
  constexpr int kMaxPills = 8;
  Rect rects[kMaxPills];
  cpyDetailPillLayout(top, rects, kMaxPills);
  const int count = std::min(n, kMaxPills);

  // The design's primary pill is the read action. That is the 打开本地 row when
  // the book has a readable artefact; otherwise the first action (缓存章节) is
  // what gets the reader there, so it carries the emphasis instead.
  int primary = 0;
  for (int i = 0; i < count; ++i) {
    if (rowIds_[i] == "open") {
      primary = i;
      break;
    }
  }

  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int textLine = renderer.getLineHeight(UI_10_FONT_ID);
  constexpr int kRadius = 32;  // a 64px pill is a full capsule
  // The band scrolls with the block, so its clip starts at whichever of the band
  // and the content viewport is lower -- a scrolled-up pill must not paint over
  // the header, the same rule the block's own clip follows.
  const int clipTop = std::max(top, listTop());
  const GfxRenderer::ClipScope clip(renderer, safe.x, clipTop, safe.width,
                                    std::max(0, detailViewportBottom() - clipTop));
  for (int i = 0; i < count; ++i) {
    const Rect& r = rects[i];
    const char* label = rows_[i].title.c_str();
    const bool isPrimary = i == primary;
    if (isPrimary) {
      renderer.fillRoundedRect(r.x, r.y, r.width, r.height, kRadius, Color::Black);
    } else {
      renderer.drawRoundedRect(r.x, r.y, r.width, r.height, 1, kRadius, true);
    }
    // The cursor is a ring -- the same "selected" language as the cover grid --
    // so it stays readable through both pill styles.
    if (i == selected_) {
      renderer.drawRoundedRect(r.x - 3, r.y - 3, r.width + 6, r.height + 6, 2, kRadius + 3, true);
    }
    const int textW = renderer.getTextWidth(UI_10_FONT_ID, label);
    renderer.drawText(UI_10_FONT_ID, r.x + (r.width - textW) / 2, r.y + (r.height - textLine) / 2, label, !isPrimary);
  }

  // Design frame 12's page order: card, actions, the double rule, then the
  // blurb. The synopsis is the page's tail and the one part that scrolls past
  // (maxDetailScroll() pays for it), so the actions always own the first
  // screen.
  const DetailLayout& L = detailLayout();
  {
    const int bandH = cpyDetailPillLayout(top, nullptr, 0);
    int y = top + bandH;
    constexpr int kSidePad = 32;
    const int x = safe.x + kSidePad;
    const int w = safe.width - kSidePad * 2;
    renderer.drawLine(x, y, x + w, y, true);
    renderer.drawLine(x, y + 4, x + w, y + 4, true);
    y += kCpyBlurbRuleBlock;
    if (L.blurbLines > 0) {
      const int lineH = renderer.getLineHeight(kListFont);
      if (y + lineH > listTop() && y < detailViewportBottom()) {
        renderer.drawText(kListFont, x, y, tr(STR_JJWXC_DETAIL_INTRO), true, EpdFontFamily::BOLD);
      }
      y += lineH;
      const char* text = blurbText();
      const size_t len = blurbLen();
      char buf[kBlurbLineBytes];
      for (int i = 0; i < L.blurbLines; ++i) {
        const int ly = y + i * lineH;
        if (ly + lineH <= listTop()) continue;  // scrolled above the viewport
        if (ly >= detailViewportBottom()) break;
        if (static_cast<size_t>(i) >= blurbLines_.size()) break;
        const auto& wl = blurbLines_[static_cast<size_t>(i)];
        if (wl.offset >= len) break;
        copyWrappedLine(buf, sizeof(buf), text + wl.offset, std::min<size_t>(wl.bytes, len - wl.offset));
        if (buf[0] != '\0') renderer.drawText(kListFont, x, ly, buf, true);
      }
    }
  }
}

void JjwxcActivity::renderDisclaimer() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int x = safe.x + metrics.contentSidePadding;
  int y = safe.y + metrics.verticalSpacing;
  const bool cpy = UITheme::getInstance().usesCpyLayout();
  if (cpy) {
    // Frame 18/19's page type: the standard sub-page bar (round back + title +
    // battery) over the body, exactly like every other CPY page.
    renderHeader(tr(STR_JJWXC_DISCLAIMER_TITLE), nullptr);
    y = safe.y + metrics.headerHeight + 12;
  } else {
    renderer.drawText(kBodyFont, x, y, tr(STR_JJWXC_DISCLAIMER_TITLE), true, EpdFontFamily::BOLD);
    y += renderer.getLineHeight(kBodyFont) + 8;
  }

  // Fixed lines rather than a wrapped paragraph: the wording is short and this
  // avoids pulling in the reader's layout engine for one screen.
  const char* lines[] = {tr(STR_JJWXC_DISCLAIMER_1), tr(STR_JJWXC_DISCLAIMER_2), tr(STR_JJWXC_DISCLAIMER_3),
                         tr(STR_JJWXC_DISCLAIMER_4)};
  for (const char* line : lines) {
    if (!line || !line[0]) continue;
    renderer.drawText(kListFont, x, y, line, true);
    y += renderer.getLineHeight(kListFont) + 6;
  }
  y += 12;
  const Rect acceptRect{safe.x, y, safe.width, rowHeight()};
  // Cached so the input handler hit-tests the same geometry it drew.
  disclaimerAcceptY_ = y;
  if (cpy) {
    // The design's primary pill, centred in the same accept band the hit-test
    // reads -- drawing and hit stay on one geometry.
    constexpr int kPillH = 64;
    constexpr int kPillPad = 32;
    const int pillW = std::min(safe.width - kPillPad * 2, 360);
    const int pillX = safe.x + (safe.width - pillW) / 2;
    const int pillY = y + (rowHeight() - kPillH) / 2;
    renderer.fillRoundedRect(pillX, pillY, pillW, kPillH, kPillH / 2, Color::Black);
    const char* label = tr(STR_JJWXC_ACCEPT);
    const int textW = renderer.getTextWidth(kBodyFont, label);
    const int lineH = renderer.getLineHeight(kBodyFont);
    renderer.drawText(kBodyFont, pillX + (pillW - textW) / 2, pillY + (kPillH - lineH) / 2, label, false,
                      EpdFontFamily::BOLD);
  } else {
    const bool fg = GUI.drawSelectionBackground(renderer, acceptRect);
    renderer.drawText(kBodyFont, x, y + 6, tr(STR_JJWXC_ACCEPT), fg, EpdFontFamily::BOLD);
  }
}

void JjwxcActivity::renderInfoBlock() const {
  // BookDetail is not a stack of equal lines: it has a picture in it and a wrapped
  // paragraph under it. Its own renderer, driven by the same cached layout that
  // infoBlockHeight() -- and therefore rowTop(), visibleRows() and the row hit-test --
  // reads, so the drawing and the geometry cannot drift apart (rule #14).
  if (state_ == State::BookDetail) {
    renderBookDetail();
    return;
  }
  if (state_ == State::Account && UITheme::getInstance().usesCpyLayout()) {
    renderCpyAccountHeader();
    return;
  }
  const int count = infoLineCount();
  if (count <= 0) return;
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int x = safe.x + metrics.contentSidePadding;
  const int maxWidth = safe.width - 2 * metrics.contentSidePadding;
  const int lineH = renderer.getLineHeight(kSmallFont);
  int y = listTop();
  char buf[kInfoLineBytes];
  for (int i = 0; i < count; ++i) {
    if (!infoLine(i, buf, sizeof(buf))) break;
    // Clipped rather than wrapped: the block's height is what rowTop() reports to
    // both the drawing loop and the row hit-test, so it must stay exactly
    // infoLineCount() lines tall.
    truncateToWidth(renderer, kSmallFont, buf, maxWidth);
    renderer.drawText(kSmallFont, x, y, buf, true);
    y += lineH;
  }
}

// Draws the book-detail block from the cached layout. Every number it uses comes out
// of detailLayout(), and every line it draws is one the layout measured and recorded,
// so what appears on the panel and what rowTop() tells the hit-tester are the same
// geometry.
//
// Allocation-free and measurement-free: the cover's Bitmap and its row scratch were
// created when the state was entered, the wrapped lines were recorded by the layout
// pass, and the two text buffers are on the stack. Per frame this only copies lines out
// of PSRAM and skips the ones the page has scrolled past.
void JjwxcActivity::renderBookDetail() const {
  const DetailLayout& L = detailLayout();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int x0 = safe.x + metrics.contentSidePadding;
  const int top = blockTop();
  const int viewportBottom = detailViewportBottom();
  // The page scrolls, so the block can be partly above the viewport; without the clip it
  // would paint over the header. Same tool renderRows() uses for the same reason.
  const GfxRenderer::ClipScope clip(renderer, safe.x, listTop(), safe.width,
                                    std::max(0, viewportBottom - listTop()));

  // CPY (frame 12): the card frames the cover + facts band. Its extents come
  // from the cached layout -- the same numbers the drawing below uses -- so it
  // can never frame the wrong box. The bottom edge stops short when the blurb
  // follows, because kBlurbGap is smaller than the card's padding and the
  // heading would otherwise print on the ring.
  if (UITheme::getInstance().usesCpyLayout()) {
    const int contentW = L.factX + L.factWidth;
    const int contentH = std::max(L.coverH, L.factLines * renderer.getLineHeight(kSmallFont));
    if (contentW > 0 && contentH > 0) {
      constexpr int kPad = 24;  // .card>.in padding
      constexpr int kRing = 2;
      const int bottomPad = L.blurbLines > 0 ? std::max(4, kBlurbGap - kRing - 2) : kPad;
      int cardL = x0 - kPad - kRing;
      int cardR = x0 + contentW + kPad + kRing;
      if (cardL < safe.x) cardL = safe.x;
      if (cardR > safe.x + safe.width) cardR = safe.x + safe.width;
      const int cardT = top - kPad - kRing;
      const int cardB = top + contentH + bottomPad + kRing;
      if (cardB > cardT) GUI.drawCardFrame(renderer, Rect{cardL, cardT, cardR - cardL, cardB - cardT}, false);
    }
  }

  // drawBitmap() scales a bitmap DOWN to fit the box and never up
  // (GfxRenderer.cpp:1887), which is why the thumbnail is generated at exactly the
  // size this slot asks for: on the panel it was sized for it is a 1:1 blit, and on a
  // narrower one it shrinks once rather than twice.
  if (L.coverW > 0 && L.coverH > 0 && top + L.coverH > listTop() && top < viewportBottom) {
    const Rect slot{x0, top, L.coverW, L.coverH};
    if (coverBitmap_) {
      renderer.drawBitmap(*coverBitmap_, slot.x, slot.y, slot.width, slot.height);
    } else {
      // The theme's own "no cover art" box. Only reached when a cover URL is known
      // but the thumbnail is not on the card -- offline, or the download failed -- so
      // the page keeps its shape instead of collapsing.
      GUI.drawCoverPlaceholder(renderer, slot);
    }
  }

  if (L.factLines > 0 && L.factWidth > 0) {
    char buf[kInfoLineBytes];
    const int lineH = renderer.getLineHeight(kSmallFont);
    for (int i = 0; i < L.factLines; ++i) {
      const int y = top + i * lineH;
      if (y + lineH <= listTop()) continue;  // scrolled above the viewport
      if (y >= viewportBottom) break;        // and so is everything after it
      if (!detailFactLine(i, buf, sizeof(buf))) break;
      if (i == L.factLines - 1 && L.factCut) appendEllipsis(renderer, kSmallFont, buf, sizeof(buf), L.factWidth);
      renderer.drawText(kSmallFont, x0 + L.factX, y, buf, true);
    }
  }

  if (L.blurbLines <= 0) return;
  // CPY (frame 12): the blurb is drawn below the pill band, not inside this
  // block -- see renderCpyDetailPills().
  if (UITheme::getInstance().usesCpyLayout()) return;
  const int lineH = renderer.getLineHeight(kListFont);
  const int headingY = top + L.blurbY;
  if (headingY + lineH > listTop() && headingY < viewportBottom) {
    renderer.drawText(kListFont, x0 + L.blurbX, headingY, tr(STR_JJWXC_DETAIL_INTRO), true, EpdFontFamily::BOLD);
  }

  const char* text = blurbText();
  const size_t len = blurbLen();
  char buf[kBlurbLineBytes];
  for (int i = 0; i < L.blurbLines; ++i) {
    const int y = headingY + lineH * (i + 1);
    if (y + lineH <= listTop()) continue;
    if (y >= viewportBottom) break;
    if (static_cast<size_t>(i) >= blurbLines_.size()) break;
    const auto& wl = blurbLines_[static_cast<size_t>(i)];
    // The blurb is replaced by the worker and the offsets by the layout pass; if the two
    // ever disagree, stop rather than index past the paragraph.
    if (wl.offset >= len) break;
    copyWrappedLine(buf, sizeof(buf), text + wl.offset, std::min<size_t>(wl.bytes, len - wl.offset));
    if (i == L.blurbLines - 1 && L.blurbCut) appendEllipsis(renderer, kListFont, buf, sizeof(buf), L.blurbWidth);
    // An empty line is the gap between the tagline and the blurb: counted by the
    // layout so the two agree, and drawn as nothing.
    if (buf[0] != '\0') renderer.drawText(kListFont, x0 + L.blurbX, y, buf, true);
  }
}

void JjwxcActivity::renderMessage() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int x = safe.x + metrics.contentSidePadding;
  const int maxWidth = safe.width - 2 * metrics.contentSidePadding;
  int y = safe.y + safe.height / 4;

  // The failed operation is a bold heading, so fail() never has to splice two
  // translated strings into one sentence.
  if (!messageHeading_.empty()) {
    char heading[kInfoLineBytes];
    snprintf(heading, sizeof(heading), "%s", messageHeading_.c_str());
    truncateToWidth(renderer, kBodyFont, heading, maxWidth);
    renderer.drawText(kBodyFont, x, y, heading, true, EpdFontFamily::BOLD);
    y += renderer.getLineHeight(kBodyFont) + 10;
  }

  const int lineH = renderer.getLineHeight(kBodyFont);
  const int bottom = safe.y + safe.height - 3 * lineH;
  const int maxLines = std::max(1, (bottom - y) / (lineH + 4));
  size_t pos = 0;
  for (int i = 0; i < maxLines && pos < message_.size(); ++i) {
    // Greedy fill from a stack buffer. getTextWidth() needs a NUL-terminated
    // string, and the previous implementation built a std::string for every
    // candidate byte, i.e. hundreds of tiny render-path allocations per frame;
    // truncateToWidth() cuts on a code-point boundary in place instead.
    char lineBuf[kInfoLineBytes];
    const size_t take = std::min(message_.size() - pos, sizeof(lineBuf) - 1);
    memcpy(lineBuf, message_.data() + pos, take);
    lineBuf[take] = '\0';
    truncateToWidth(renderer, kBodyFont, lineBuf, maxWidth);
    size_t used = strlen(lineBuf);
    if (used == 0) {
      // Nothing at all fits: advance one whole code point so the loop terminates.
      used = 1;
      while (pos + used < message_.size() && (static_cast<unsigned char>(message_[pos + used]) & 0xC0) == 0x80) ++used;
    } else {
      renderer.drawText(kBodyFont, x, y, lineBuf, true);
    }
    y += lineH + 4;
    pos += used;
  }
  y += 10;
  if (UITheme::getInstance().usesCpyLayout()) {
    // Frame 19's page type: an OK pill. The old hint was actively wrong on
    // this hardware -- ReadPico has no Confirm key at all.
    constexpr int kPillH = 64;
    constexpr int kPillW = 220;
    const int pillX = safe.x + (safe.width - kPillW) / 2;
    renderer.fillRoundedRect(pillX, y, kPillW, kPillH, kPillH / 2, Color::Black);
    const char* label = tr(STR_OK_BUTTON);
    const int textW = renderer.getTextWidth(kBodyFont, label);
    const int lineH = renderer.getLineHeight(kBodyFont);
    renderer.drawText(kBodyFont, pillX + (kPillW - textW) / 2, y + (kPillH - lineH) / 2, label, false,
                      EpdFontFamily::BOLD);
  } else {
    renderer.drawCenteredText(kSmallFont, y, tr(STR_JJWXC_PRESS_OK));
  }
}

// Generic "a job owns the screen" page. State::Downloading keeps its own page
// with a bar; every other network or SD job shares this one, so a request that
// takes seconds can never look like a hang.
void JjwxcActivity::renderBusy() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int maxWidth = safe.width - 2 * metrics.contentSidePadding;
  int y = safe.y + safe.height / 3;

  char line[kInfoLineBytes];
  snprintf(line, sizeof(line), "%s", busyText_.empty() ? tr(STR_JJWXC_LOADING) : busyText_.c_str());
  truncateToWidth(renderer, kBodyFont, line, maxWidth);
  renderer.drawCenteredText(kBodyFont, y, line, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(kBodyFont) + 12;

  renderer.drawCenteredText(kSmallFont, y, tr(STR_JJWXC_BUSY_HINT), true);
  y += renderer.getLineHeight(kSmallFont) + 24;
  renderer.drawCenteredText(kSmallFont, y, tr(STR_JJWXC_CANCEL_HINT), true);
}

void JjwxcActivity::renderProgress() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const int x = safe.x + metrics.contentSidePadding;
  int y = safe.y + safe.height / 3;

  // The packaging half of the job has its own label: it is SD-bound, usually
  // short, and showing "Downloading" while nothing is on the network would be a
  // lie about what the device is doing.
  const bool packaging = dlPhase_.load() == static_cast<uint8_t>(JobPhase::Packaging);
  const char* headline = packaging ? tr(STR_JJWXC_PACKAGING) : busyText_.c_str();
  renderer.drawCenteredText(kBodyFont, y, headline, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(kBodyFont) + 14;

  char line[160];
  const size_t done = dlDone_.load();
  const size_t total = dlTotal_.load();
  if (total > 0) {
    if (packaging) {
      snprintf(line, sizeof(line), "%zu / %zu", done, total);
    } else {
      // The skipped count is part of the line rather than a footnote: without it a
      // run that is sailing through purchase stubs reads as a successful download,
      // and the bar reaches 100% either way.
      const size_t skipped = dlSkipped_.load();
      if (skipped > 0) {
        snprintf(line, sizeof(line), "%zu / %zu · %zu KB · %s %zu", done, total, dlBytes_.load() / 1024,
                 tr(STR_JJWXC_SUM_SKIPPED), skipped);
      } else {
        snprintf(line, sizeof(line), "%zu / %zu · %zu KB", done, total, dlBytes_.load() / 1024);
      }
    }
    renderer.drawCenteredText(kListFont, y, line, true);
    y += renderer.getLineHeight(kListFont) + 12;
    // The theme's progress bar (CPY draws the water wave with the duck riding
    // the fill edge; INX keeps the plain outlined bar). The extra headroom
    // above the track gives the duck room without crowding the count line.
    const int barW = safe.width - 2 * metrics.contentSidePadding;
    y += 16;
    GUI.drawProgressBar(renderer, Rect{x, y, barW, 10}, std::min(done, total), total, false);
    y += 26;
  } else {
    renderer.drawCenteredText(kListFont, y, tr(STR_JJWXC_BUSY_HINT), true);
    y += renderer.getLineHeight(kListFont) + 12;
  }
  if (!dlTitle_.empty()) renderer.drawCenteredText(kSmallFont, y, dlTitle_.c_str(), true);
  y += renderer.getLineHeight(kSmallFont) + 16;
  renderer.drawCenteredText(kSmallFont, y, tr(STR_JJWXC_CANCEL_HINT));
}

void JjwxcActivity::render(RenderLock&&) {
  // The option dialog paints over the retained framebuffer, so it has to be
  // offered before anything clears the screen (WeReadActivity::render() uses the
  // same order).
  if (optionPopup_.processRender(renderer, mappedInput)) return;

  renderer.setOrientation(GfxRenderer::Orientation::Portrait);
  renderer.clearScreen();

  switch (state_) {
    case State::Disclaimer:
      renderDisclaimer();
      break;
    case State::Downloading:
      renderProgress();
      break;
    case State::Message:
      renderMessage();
      break;
    default: {
      if (busyScreen_) {
        renderBusy();
        break;
      }
      const char* title = tr(STR_JJWXC_TITLE);
      switch (state_) {
        case State::Shelf: title = tr(STR_JJWXC_SHELF); break;
        case State::SearchResults: title = tr(STR_JJWXC_SEARCH); break;
        case State::Library: title = tr(STR_JJWXC_LIBRARY); break;
        case State::Account: title = tr(STR_JJWXC_ACCOUNT); break;
        case State::BookDetail:
          // The live response wins over the persisted record so a rename shows up
          // at once; the persisted one keeps the header correct offline.
          if (info_.novelName[0]) title = info_.novelName;
          else if (novel_.title[0]) title = novel_.title;
          break;
        case State::DownloadRange:
          title = refreshPending_ ? tr(STR_JJWXC_REFRESH_CACHE) : tr(STR_JJWXC_PICK_RANGE);
          break;
        case State::ChapterList: title = tr(STR_JJWXC_CHAPTERS); break;
        default: break;
      }
      char cpyTitle[96] = {};
      char subtitle[96] = {};
      if (state_ == State::ChapterList && !chapters_.empty()) {
        // The range endpoints moved into the info block, so the one header line
        // is free to say how a chapter is activated -- which differs by hardware,
        // because ReadPico has no physical Confirm key at all.
        if (UITheme::getInstance().usesCpyLayout()) {
          // Frame 14: the count rides in the title (章节列表 · 186 章); the
          // tap hint is the INX shape and stays on that side.
          char countLine[32];
          snprintf(countLine, sizeof(countLine), tr(STR_JJWXC_CHAPTERS_COUNT),
                   static_cast<unsigned long>(tocSummary_.count));
          snprintf(cpyTitle, sizeof(cpyTitle), "%s · %s", tr(STR_JJWXC_CHAPTERS), countLine);
          title = cpyTitle;
        } else {
          snprintf(subtitle, sizeof(subtitle), "%s",
                   mappedInput.hasTouch() ? tr(STR_JJWXC_TAP_CHAPTER_HINT) : tr(STR_JJWXC_KEY_CHAPTER_HINT));
        }
      } else if (state_ == State::SearchResults && searchTotal_ > 0) {
        snprintf(subtitle, sizeof(subtitle), "%s  %lu", tr(STR_JJWXC_SEARCH), static_cast<unsigned long>(searchTotal_));
      }
      renderHeader(title, subtitle[0] ? subtitle : nullptr);
      renderInfoBlock();
      renderRows();
      break;
    }
  }

  // Every Activity flushes its own framebuffer; ActivityManager does not. Without
  // this the panel keeps showing whatever came before, so the app looks like a
  // blank, unresponsive white screen.
  const bool full = fullRefreshPending_;
  fullRefreshPending_ = false;
  renderer.displayBuffer(full ? HalDisplay::FULL_REFRESH : HalDisplay::FAST_REFRESH);
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

void JjwxcActivity::loop() {
  pollJob();

  if (entryFrame_) {
    entryFrame_ = false;
    return;  // Drop the frame whose snapshot still carries the triggering gesture.
  }
  if (waitForBackRelease_ || waitForConfirmRelease_) {
    waitForBackRelease_ = waitForBackRelease_ && mappedInput.isPressed(MappedInputManager::Button::Back);
    waitForConfirmRelease_ = waitForConfirmRelease_ && mappedInput.isPressed(MappedInputManager::Button::Confirm);
    return;  // Consume the release frame too.
  }

  // The first real input ends the post-job auto-sleep grace window. main.cpp
  // restarts its own inactivity clock on exactly these events (main.cpp:1149).
  if (sleepHoldoffUntil_ != 0 &&
      (mappedInput.wasAnyPressed() || mappedInput.wasAnyReleased() || mappedInput.wasScreenTouchReleased())) {
    sleepHoldoffUntil_ = 0;
  }

  // CPY: the message page draws an OK pill, so a tap must honour it the way
  // the Back key already does. One release, one dismissal; the entry-frame
  // gate above keeps the opening gesture from closing it again.
  if (state_ == State::Message && UITheme::getInstance().usesCpyLayout() &&
      mappedInput.wasScreenTouchReleased()) {
    enter(returnState_);
    return;
  }

  if (optionPopup_.handleInput(mappedInput, [this] { requestUpdate(); })) {
    optionPopupClosing_ = !optionPopup_.isActive();
    return;
  }
  if (optionPopupClosing_) {
    // Rule #13: the gesture that dismissed the dialog belongs to the dialog, so
    // gate the inherited hold and consume the triggering release.
    if (mappedInput.isPressed(MappedInputManager::Button::Back) ||
        mappedInput.isPressed(MappedInputManager::Button::Confirm)) {
      return;
    }
    optionPopupClosing_ = false;
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      return;
    }
  }

  // While a job owns the screen the only accepted input is cancel. Without this
  // gate a tap would still hit-test the stale rows underneath the busy page.
  if (busyScreen_ || state_ == State::Downloading) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      jobCancel_.store(true);
      // A streaming fetch stops at its next chunk, but a single-request job
      // (novelbasicinfo, login, sendDeviceCode) has no sink to poll and only ends
      // at the transport's own timeout. Acknowledge the cancel on the page rather
      // than leaving it looking frozen for up to 45 s.
      busyText_ = tr(STR_JJWXC_CANCELLED);
      requestUpdate();
      return;
    }
    if (state_ == State::Downloading) {
      // Redraw only when the bar crosses into the next 5% bucket, not once per
      // second: WeReadActivity.cpp:885 buckets the same way, and a 300-chapter
      // download would otherwise ask the panel for a refresh per chapter. The
      // phase change is a bucket of its own, so switching to packaging repaints
      // immediately.
      const uint8_t bucket = progressBucket(dlDone_.load(), dlTotal_.load(), kProgressBuckets);
      const uint8_t phase = dlPhase_.load();
      if (bucket != lastProgressBucket_ || phase != lastProgressPhase_) {
        lastProgressBucket_ = bucket;
        lastProgressPhase_ = phase;
        requestUpdate();
      }
    }
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    switch (state_) {
      case State::Disclaimer:
        activityManager.goToApps();
        return;
      case State::Menu:
        activityManager.goToApps();
        return;
      case State::Message:
        enter(returnState_);
        return;
      case State::Account:
      case State::Library:
        enter(State::Menu);
        return;
      case State::Shelf:
      case State::SearchResults:
        enter(State::Menu);
        return;
      case State::BookDetail:
        enter(bookDetailOrigin_);
        return;
      case State::DownloadRange:
      case State::ChapterList:
        enter(State::BookDetail);
        return;
      default:
        enter(State::Menu);
        return;
    }
  }

  if (state_ == State::Disclaimer) {
    const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
    const bool tappedAccept =
        disclaimerAcceptY_ >= 0 && mappedInput.wasTapInRect(safe.x, disclaimerAcceptY_, safe.width, rowHeight());
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) || tappedAccept) {
      if (!JjwxcStore::acceptDisclaimer()) {
        // The marker did not reach the card, so the next entry would ask again.
        // Say so instead of silently pretending it was recorded.
        LOG_ERR(kTag, "acceptDisclaimer failed to persist");
        showMessage(tr(STR_JJWXC_ERR_STORAGE), State::Disclaimer);
        return;
      }
      enter(State::Menu);
    }
    return;
  }

  if (state_ == State::Message) {
    int x, y;
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y)) {
      enter(returnState_);
    }
    return;
  }

  // Swipes page the list, matching every other long list in the repo
  // (WifiSelectionActivity.cpp:898, UiListActivity.cpp:87). Checked before the
  // row hit-test because a swipe ends in a release that wasScreenTapped never
  // reports, so the two cannot both claim one contact.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    const int pages = swipe == MappedInputManager::SwipeDir::Up ? 1 : -1;
    // BookDetail scrolls the whole page -- block and rows together -- rather than
    // windowing the rows, because an expanded blurb is taller than the panel and the
    // action rows have to be able to reach the top. Falls through to paging the rows when
    // the page has nothing to scroll, which is every other state (and a detail page whose
    // content already fits).
    if (!scrollDetailByPage(pages)) moveSelectionByPage(pages);
    return;
  }

  // CPY: BookDetail's "rows" are frame 12's pills, so the band hit-test is
  // per-pill rects (from the same layout the drawing uses), not the y-slot
  // rowTouch computes. A tap between pills hits nothing -- there is no other
  // touch target below the block on this page.
  const bool cpyDetail = UITheme::getInstance().usesCpyLayout() && state_ == State::BookDetail;
  if (cpyDetail) {
    constexpr int kMaxPills = 8;
    Rect rects[kMaxPills];
    cpyDetailPillLayout(rowTop(), rects, kMaxPills);
    const int count = std::min(static_cast<int>(rows_.size()), kMaxPills);
    for (int i = 0; i < count; ++i) {
      // The band scrolls with the page; a band that has scrolled up must not
      // answer taps in the header its rect would otherwise reach into.
      if (rects[i].y < listTop() || rects[i].y >= detailViewportBottom()) continue;
      if (mappedInput.wasTapInRect(rects[i].x, rects[i].y, rects[i].width, rects[i].height)) {
        RenderLock lock(*this);
        selected_ = i;
        lock.unlock();
        onListConfirm();
        return;
      }
    }
  }

  int row = -1;
  // rowTouch() returns a SCREEN-RELATIVE slot -- it computes (y - top) / rowStep and
  // knows nothing about scrolling. renderRows() draws absolute row i at
  // rowTop() + (i - scroll_) * h, so the inverse is i = scroll_ + slot.
  //
  // The old call assigned the slot straight to selected_ and passed rows_.size() as the
  // bound, so on any scrolled list a tap on the k-th VISIBLE row selected absolute row
  // k. On the chapter list that is not a cosmetic mis-highlight: both books tested have
  // vipChapterid=21 and only ~9 rows fit, so reaching a VIP chapter requires scrolling,
  // and a scrolled tap could therefore only ever land on an early FREE chapter -- which
  // then downloaded successfully with no error and opened in the reader. That is the
  // reported "an unpurchased VIP chapter silently became an earlier free one". On the
  // 135-book shelf the same bug opens the wrong book.
  //
  // Sokoban (SokobanGameActivity.cpp:203, `selectedLevel = scrollOffset + touched`) and
  // WeRead both add their scroll offset here; this list was the one that did not.
  const int bound = std::min(visibleRows(), static_cast<int>(rows_.size()));
  const auto touch = cpyDetail ? MappedInputManager::RowTouch::None
                               : mappedInput.rowTouch(row, rowTop(), rowHeight(), bound);
  if (touch != MappedInputManager::RowTouch::None && row >= 0) {
    row += scroll_;
    if (row >= static_cast<int>(rows_.size())) row = -1;
  }
  if (touch == MappedInputManager::RowTouch::Down && row >= 0 && row != selected_) {
    RenderLock lock(*this);
    selected_ = row;
    ensureVisible();
    lock.unlock();
    requestUpdate();
    return;
  }
  if (touch == MappedInputManager::RowTouch::Tap && row >= 0) {
    RenderLock lock(*this);
    selected_ = row;
    lock.unlock();
    onListConfirm();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    onListConfirm();
    return;
  }

  navigateListButtons();
}

// One shared navigation path for every list state.
//
// ReadPico's three strip keys publish BTN_UP / BTN_BACK / BTN_DOWN
// (freeink-sdk/libs/hardware/BoardReadPico/src/BoardReadPico.cpp:447-449), and
// MappedInputManager maps Button::PageBack / Button::PageForward onto those very
// same BTN_UP / BTN_DOWN pins (MappedInputManager.cpp:112-140). A
// wasReleased(PageForward) test placed after wasReleased(Down) can therefore
// never fire: the single-step branch consumes the edge first. That is why the old
// `moveSelection(+-visibleRows())` code was dead on every board.
//
// The repo's own answer is ButtonNavigator -- short press moves one row, holding
// the same key repeats by a full page (docs/engineering/ui-and-input.md, "Input
// Frames and Event Semantics"; UiListActivity::navigateButtons and
// WifiSelectionActivity::loop do exactly this).
void JjwxcActivity::navigateListButtons() {
  buttonNavigator_.onPreviousPress([this] { moveSelection(-1); });
  buttonNavigator_.onNextPress([this] { moveSelection(1); });
  // Held, the same keys page. On BookDetail a page moves the whole page (see the swipe
  // path in loop() for why), and only falls back to windowing the rows when there is
  // nothing to scroll.
  buttonNavigator_.onPreviousContinuous([this] {
    if (!scrollDetailByPage(-1)) moveSelectionByPage(-1);
  });
  buttonNavigator_.onNextContinuous([this] {
    if (!scrollDetailByPage(1)) moveSelectionByPage(1);
  });
}

void JjwxcActivity::moveSelectionByPage(const int pages) {
  const int count = static_cast<int>(rows_.size());
  if (count == 0) return;
  const int perPage = visibleRows();
  const int next = pages > 0 ? ButtonNavigator::nextPageIndex(selected_, count, perPage)
                             : ButtonNavigator::previousPageIndex(selected_, count, perPage);
  if (next == selected_) return;
  selected_ = next;
  ensureVisible();
  requestUpdate();
}

void JjwxcActivity::onListConfirm() {
  switch (state_) {
    case State::Menu: onMenuConfirm(); return;
    case State::Account: onAccountConfirm(); return;
    case State::Shelf:
    case State::SearchResults:
      if (selected_ >= 0 && static_cast<size_t>(selected_) < rowIds_.size()) openBook(rowIds_[selected_].c_str());
      return;
    case State::Library:
      if (selected_ >= 0 && static_cast<size_t>(selected_) < rowIds_.size()) openLocalBook(rowIds_[selected_].c_str());
      return;
    case State::BookDetail: showBookActions(); return;
    case State::DownloadRange: {
      if (selected_ < 0 || static_cast<size_t>(selected_) >= rowIds_.size()) return;
      // Copied, not aliased: rowIds_ holds jjwxc::PsramString now, and the dispatch
      // below is a chain of `id == "literal"` comparisons. Binding a const char* here
      // instead would still compile and would compare pointers, so every row would
      // silently fall through to the default branch.
      const std::string id(rowIds_[static_cast<size_t>(selected_)].c_str());
      const CacheMode mode = refreshPending_ ? CacheMode::Refresh : CacheMode::Incremental;
      if (id == "whole") {
        startCaching(0, tocSummary_.count > 0 ? tocSummary_.count - 1 : 0, /*openAfter=*/false, mode);
      } else if (id == "firstn") {
        promptFirstN();
      } else if (id == "uncached") {
        if (!tocSummary_.hasPending) {
          showMessage(tr(STR_JJWXC_ALL_CACHED), State::DownloadRange);
          return;
        }
        startCaching(tocSummary_.firstPending, tocSummary_.lastPending, /*openAfter=*/false, mode);
      } else if (id == "retry") {
        // Explicitly asked for, so the range is the refused chapters only and the
        // mode is what makes the run touch nothing else. This is the only path that
        // re-requests a recorded refusal, which over WAP costs nothing (an
        // unpurchased chapter is declined with 302 -> /buy) but is how a chapter
        // bought later, on the phone, ever reaches the card -- which is why it is
        // its own row rather than part of "uncached".
        startCaching(tocSummary_.firstPending, tocSummary_.lastPending, /*openAfter=*/false, CacheMode::RetryBlocked);
      } else if (id == "custom") {
        promptRangeStart();
      }
      return;
    }
    case State::ChapterList: showChapterActions(); return;
    default: return;
  }
}

void JjwxcActivity::onMenuConfirm() {
  if (selected_ < 0 || static_cast<size_t>(selected_) >= rowIds_.size()) return;
  const std::string id(rowIds_[selected_].c_str());
  if (id == "shelf") loadShelf();
  else if (id == "search") promptSearchKeyword();
  else if (id == "library") enter(State::Library);
  else if (id == "account") enter(State::Account);
}

void JjwxcActivity::onAccountConfirm() {
  if (selected_ < 0 || static_cast<size_t>(selected_) >= rowIds_.size()) return;
  const std::string id(rowIds_[selected_].c_str());
  if (id == "last") loginWithSavedAccount();
  else if (id == "login") {
    // Prefilled from the saved shortcut: an on-screen keyboard on e-ink is slow and
    // the common case is the same account with a fresh password, not a different
    // person. Clearing the field is one key press.
    if (accountName_.empty() && savedAccount_.valid()) accountName_ = savedAccount_.loginName;
    promptAccountName();
  }
  else if (id == "logout") promptLogout();
  else if (id == "clearaccount") promptClearAccount();
}

void JjwxcActivity::loadLibrary() {
  books_.clear();
  JjwxcStore::listNovels(&JjwxcActivity::onNovelEntry, this, kMaxLocalBooks);
}

// Hands a finished file to the built-in reader. While Wi-Fi is up this mirrors
// WeReadActivity::openBook() (WeReadActivity.cpp:1357-1380) exactly: persist the
// target and silent-restart into the reader. The restart is not cosmetic -- it is
// what reclaims the radio's heap for the reader and what restarts main.cpp's
// inactivity clock, so a download that outlasted the sleep timeout does not put
// the device straight back to sleep on the reader's first frame.
void JjwxcActivity::handOffToReader(const std::string& path) {
  // Reading is offline: drop the TLS session first so the reader gets the heap back.
  transport_.resetSession();
#ifdef CROSSPOINT_EMULATED
  activityManager.goToReader(path);
#else
  if (WiFi.getMode() == WIFI_MODE_NULL) {
    activityManager.goToReader(path);
    return;
  }

  APP_STATE.openEpubPath = path;
  APP_STATE.readerActivityLoadCount = 0;
  if (!APP_STATE.saveToFile()) {
    LOG_ERR(kTag, "failed to persist reader target; opening without restart");
    activityManager.goToReader(path);
    return;
  }

  WiFi.disconnect(false);
  delay(30);
  silentRestartToReader();
#endif
}

void JjwxcActivity::openLocalBook(const std::string& novelId) {
  JjwxcStore::NovelRecord rec;
  if (!JjwxcStore::loadNovel(novelId.c_str(), rec)) {
    showMessage(tr(STR_JJWXC_NOT_DOWNLOADED), State::Library);
    return;
  }
  const std::string path = JjwxcStore::finalBookPath(rec);
  if (!Storage.exists(path.c_str())) {
    LOG_ERR(kTag, "novel.bin present but the EPUB is not: %s", path.c_str());
    showMessage(tr(STR_JJWXC_NOT_DOWNLOADED), State::Library);
    return;
  }
  // Reading is offline and the reader wants the heap: no network step, no job.
  handOffToReader(path);
}

// Second confirmation, then the two failure modes WeRead separates in
// performLogout() (WeReadActivity.cpp:1507): a token that could not be deleted is
// retryable and must not be reported as "signed out".
void JjwxcActivity::promptLogout() {
  // ActivityManager owns the child across frames, so this has to be a fallible
  // heap allocation rather than a stack object (AGENTS.md rule #2).
  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_JJWXC_LOGOUT_CONFIRM),
                                                              tr(STR_JJWXC_LOGOUT_KEEP_DOWNLOADS));
  if (!confirmation) {
    LOG_ERR(kTag, "OOM: logout confirmation (%u bytes)", (unsigned)sizeof(ConfirmationActivity));
    return;
  }
  startActivityForResult(std::move(confirmation), [this](const ActivityResult& result) {
    // The child can close on a key edge; arm the release barrier so that same
    // edge cannot also drive this activity (rule #13).
    waitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
    if (result.isCancelled) {
      requestUpdate();
      return;
    }
    performLogout();
  });
}

void JjwxcActivity::performLogout() {
  // The WAP jar is the session now, so it goes first and both halves have to succeed:
  // the in-memory one, or haveSession() keeps saying "signed in" and the account page
  // keeps offering Sign out; and the file, or the next boot restores the session the
  // user just ended. `device` is deliberately untouched -- that is the same split whose
  // absence made every login demand a fresh verification code.
  bool sessionCleared = true;
  if (jar_ != nullptr) jar_->clear();
  if (!JjwxcStore::clearCookies()) {
    LOG_ERR(kTag, "clearCookies failed");
    sessionCleared = false;
  }
  if (!JjwxcStore::clearCredentials()) {
    // The token is still on the card, so the session is NOT over. Keep cred_ and
    // send the user back to the account page, where signing out again retries.
    LOG_ERR(kTag, "clearCredentials failed");
    sessionCleared = false;
  }
  if (!sessionCleared) {
    showMessage(tr(STR_JJWXC_LOGOUT_FAILED), State::Account);
    return;
  }
  cred_ = jjwxc::Credentials{};
  // Dropping the whole struct would drop the fingerprint with it, and signing in
  // again without leaving the app never re-runs onEnter() -- so startLogin() would
  // mint a fresh identity and overwrite the device file. Reload it here for the same
  // reason it lives in its own file: reusing one fingerprint is what stops JJWXC
  // demanding a verification code on every login.
  JjwxcStore::DeviceIdentity device;
  if (JjwxcStore::loadDevice(device)) {
    snprintf(cred_.identifiers, sizeof(cred_.identifiers), "%s", device.identifiers);
    snprintf(cred_.readerId, sizeof(cred_.readerId), "%s", device.readerId);
  }
  // The transport may still hold a keep-alive TLS session to m.jjwxc.net that was
  // opened with the old cookie header. Nothing replays a stale Cookie header -- the
  // jar is rebuilt per request -- but dropping the connection costs one handshake and
  // removes any doubt about which session a following request belongs to.
  transport_.resetSession();
  // The previous account's lists must not survive the sign-out. The chapter cache,
  // the generated EPUBs and the disclaimer acceptance record are deliberately kept,
  // and so is savedAccount_ -- it is the login shortcut, and "清除已保存的账号" is
  // its own explicit action, so a logout never takes a stored password with it by
  // accident.
  shelf_.clear();
  search_.clear();
  searchTotal_ = 0;
  showMessage(tr(STR_JJWXC_LOGGED_OUT), State::Menu);
}

// The only path that removes a stored password. Confirmed separately because it
// is not reversible and because the file is obfuscated rather than encrypted: the
// point of the action is to make it gone, not unreadable.
void JjwxcActivity::promptClearAccount() {
  if (!savedAccount_.valid()) {
    enter(State::Account);
    return;
  }
  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_JJWXC_CLEAR_ACCOUNT_CONFIRM),
                                                              savedAccount_.loginName.c_str());
  if (!confirmation) {
    LOG_ERR(kTag, "OOM: clear-account confirmation (%u bytes)", (unsigned)sizeof(ConfirmationActivity));
    return;
  }
  startActivityForResult(std::move(confirmation), [this](const ActivityResult& result) {
    waitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
    if (result.isCancelled) {
      requestUpdate();
      return;
    }
    // The file is a few dozen bytes and this is a one-off action, so the SD write
    // stays on the UI thread instead of costing a worker task.
    if (!JjwxcStore::clearAccount()) {
      showMessage(tr(STR_JJWXC_CLEAR_ACCOUNT_FAILED), State::Account);
      return;
    }
    savedAccount_ = JjwxcStore::SavedAccount{};
    password_.clear();
    saveScope_ = JjwxcStore::SaveScope::AccountOnly;
    showMessage(tr(STR_JJWXC_CLEAR_ACCOUNT_DONE), State::Account);
  });
}

// ---------------------------------------------------------------------------
// Book / chapter actions
// ---------------------------------------------------------------------------

void JjwxcActivity::showBookActions() {
  if (selected_ < 0 || static_cast<size_t>(selected_) >= rowIds_.size()) return;
  const std::string id(rowIds_[static_cast<size_t>(selected_)].c_str());
  if (id == "intro") {
    toggleBlurb();
  } else if (id == "cache") {
    loadChapters(State::DownloadRange);
  } else if (id == "chapters") {
    loadChapters(State::ChapterList);
  } else if (id == "open") {
    openLocalBook(novelId_);
  } else if (id == "refresh") {
    promptRefresh();
  }
}

// Expands or collapses the detail block. This is the one input on this page that changes
// the page's own geometry, so it invalidates everything derived from it: the cached
// layout (which rebuildRows() drops), the row label, and the scroll offset -- an offset
// that was sane for a 400-px block is not sane for a 5,000-px one, and a stale value
// would leave the user looking at blank panel with the rows unreachable.
void JjwxcActivity::toggleBlurb() {
  blurbExpanded_ = !blurbExpanded_;
  detailScroll_ = 0;
  // Rebuilds the row (its subtitle is the state) and drops detailLayoutValid_, so the
  // next geometry read recomputes in the new mode.
  rebuildRows();
  if (blurbExpanded_) {
    // Put the paragraph the user just asked for at the top of the viewport. An expanded
    // blurb sits under a full (uncut) fact column, so at offset 0 it is entirely below
    // the fold and the only visible effect of the tap would be an ellipsis disappearing
    // -- which reads as a tap that did nothing. Clamped, so a short expansion that
    // already fits does not move the page at all.
    detailScroll_ = std::max(0, detailLayout().blurbY);
  }
  // Collapsing starts back at the top: the cover, the facts and the action rows are what
  // the collapsed page is for, and an offset that was sane for a 5,000-px block is not
  // sane for a 700-px one.
  clampDetailScroll();
  scroll_ = 0;
  if (selected_ >= static_cast<int>(rows_.size())) {
    selected_ = rows_.empty() ? 0 : static_cast<int>(rows_.size()) - 1;
  }
  // Deliberately NOT ensureVisible(): that follows the selection, and expanding makes the
  // block thousands of pixels tall, so "show the selected row" would throw the user
  // straight past the paragraph they just asked to read. Navigation moves the offset
  // afterwards, which is what the page scroll is for.
  // A screenful of prose appearing or disappearing is worth a full waveform; the fast LUT
  // ghosts the previous layout badly at this scale.
  fullRefreshPending_ = true;
  requestUpdate();
}

// Refresh is an explicit choice, never a consequence of the EPUB already
// existing. It refetches every chapter in range, including the ones recorded as
// unpurchased or locked, and updates savedAt/remoteSize per chapter.
void JjwxcActivity::promptRefresh() {
  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_JJWXC_REFRESH_CONFIRM),
                                                              tr(STR_JJWXC_REFRESH_BODY));
  if (!confirmation) {
    LOG_ERR(kTag, "OOM: refresh confirmation (%u bytes)", (unsigned)sizeof(ConfirmationActivity));
    return;
  }
  startActivityForResult(std::move(confirmation), [this](const ActivityResult& result) {
    waitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
    if (result.isCancelled) {
      requestUpdate();
      return;
    }
    // The catalogue is refetched first so remoteSize changes are merged in before
    // anything is re-downloaded.
    refreshPending_ = true;
    loadChapters(State::DownloadRange);
  });
}

void JjwxcActivity::promptFirstN() {
  if (tocSummary_.count == 0) {
    showMessage(tr(STR_JJWXC_NO_CATALOGUE), State::BookDetail);
    return;
  }
  const int maximum = static_cast<int>(std::min<uint32_t>(tocSummary_.count, 999999));
  auto handler = [this, maximum](const ActivityResult& result) {
    waitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
    if (result.isCancelled) {
      enter(State::DownloadRange);
      return;
    }
    const auto& kb = std::get<KeyboardResult>(result.data);
    const int n = parseOrdinal(kb.text, maximum);
    if (n < 0) {
      showMessage(tr(STR_JJWXC_RANGE_INVALID), State::DownloadRange);
      return;
    }
    firstN_ = n;
    startCaching(0, static_cast<uint32_t>(n) - 1, /*openAfter=*/false,
                 refreshPending_ ? CacheMode::Refresh : CacheMode::Incremental);
  };
  char initial[8];
  snprintf(initial, sizeof(initial), "%d", firstN_);
  startActivityForResultWith<KeyboardEntryActivity>(handler, tr(STR_JJWXC_RANGE_COUNT), initial, 6, InputType::Ascii);
}

void JjwxcActivity::promptRangeStart() {
  if (tocSummary_.count == 0) {
    showMessage(tr(STR_JJWXC_NO_CATALOGUE), State::BookDetail);
    return;
  }
  const int maximum = static_cast<int>(tocSummary_.count);
  auto handler = [this, maximum](const ActivityResult& result) {
    waitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
    if (result.isCancelled) {
      enter(State::DownloadRange);
      return;
    }
    const auto& kb = std::get<KeyboardResult>(result.data);
    const int from = parseOrdinal(kb.text, maximum);
    if (from < 0) {
      showMessage(tr(STR_JJWXC_RANGE_INVALID), State::DownloadRange);
      return;
    }
    rangeFrom_ = from - 1;
    if (rangeTo_ < rangeFrom_) rangeTo_ = rangeFrom_;
    promptRangeEnd();
  };
  char initial[8];
  snprintf(initial, sizeof(initial), "%d", rangeFrom_ >= 0 ? rangeFrom_ + 1 : 1);
  startActivityForResultWith<KeyboardEntryActivity>(handler, tr(STR_JJWXC_RANGE_START), initial, 6, InputType::Ascii);
}

void JjwxcActivity::promptRangeEnd() {
  const int maximum = static_cast<int>(tocSummary_.count);
  auto handler = [this, maximum](const ActivityResult& result) {
    waitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    waitForConfirmRelease_ = mappedInput.isPressed(MappedInputManager::Button::Confirm);
    if (result.isCancelled) {
      enter(State::DownloadRange);
      return;
    }
    const auto& kb = std::get<KeyboardResult>(result.data);
    const int to = parseOrdinal(kb.text, maximum);
    if (to < 0) {
      showMessage(tr(STR_JJWXC_RANGE_INVALID), State::DownloadRange);
      return;
    }
    rangeTo_ = to - 1;
    startCaching(static_cast<uint32_t>(rangeFrom_), static_cast<uint32_t>(rangeTo_), /*openAfter=*/false,
                 refreshPending_ ? CacheMode::Refresh : CacheMode::Incremental);
  };
  char initial[8];
  snprintf(initial, sizeof(initial), "%d", rangeTo_ >= 0 ? rangeTo_ + 1 : maximum);
  startActivityForResultWith<KeyboardEntryActivity>(handler, tr(STR_JJWXC_RANGE_END), initial, 6, InputType::Ascii);
}

// Chapter actions. ReadPico maps its three strip keys to BTN_UP / BTN_BACK /
// BTN_DOWN only (freeink-sdk BoardReadPico.cpp:447-449), so there is no physical
// Confirm on that board and a tap is the only way in -- which is why the popup,
// not a key sequence, owns every chapter action.
void JjwxcActivity::showChapterActions() {
  if (selected_ < 0 || static_cast<size_t>(selected_) >= chapters_.size()) return;
  // OptionPopup copies every label into its own std::string during show(), so
  // these tr() pointers only have to stay alive for the call.
  const char* options[] = {tr(STR_JJWXC_CHAPTER_READ), tr(STR_JJWXC_CHAPTER_CACHE), tr(STR_JJWXC_CHAPTER_FROM),
                           tr(STR_JJWXC_CHAPTER_TO),   tr(STR_JJWXC_CHAPTER_DOWNLOAD_RANGE)};
  const uint32_t row = static_cast<uint32_t>(selected_);
  // The chapter name is the dialog's subject line, so the user can see which
  // chapter the actions apply to.
  optionPopup_.show(tr(STR_JJWXC_CHAPTER_ACTION), chapters_[static_cast<size_t>(row)].name, options,
                    static_cast<int>(sizeof(options) / sizeof(options[0])), 0, [this, row](const int index) {
                      switch (index) {
                        case 0:
                          // Caches this one chapter and then opens the same single
                          // EPUB a whole-book cache produces: one artefact per
                          // novel, whatever the entry point.
                          cacheSingleChapter(row, /*openAfter=*/true);
                          return;
                        case 1:
                          cacheSingleChapter(row, /*openAfter=*/false);
                          return;
                        case 2:
                          rangeFrom_ = static_cast<int>(row);
                          if (rangeTo_ < rangeFrom_) rangeTo_ = rangeFrom_;
                          break;
                        case 3:
                          rangeTo_ = static_cast<int>(row);
                          if (rangeFrom_ < 0 || rangeFrom_ > rangeTo_) rangeFrom_ = rangeTo_;
                          break;
                        case 4:
                          if (rangeFrom_ < 0 || rangeTo_ < 0) {
                            showMessage(tr(STR_JJWXC_RANGE_INVALID), State::ChapterList);
                            return;
                          }
                          startCaching(static_cast<uint32_t>(rangeFrom_), static_cast<uint32_t>(rangeTo_),
                                       /*openAfter=*/false, CacheMode::Incremental);
                          return;
                        default:
                          return;
                      }
                      // The "●" range markers are row subtitles, so the rows have
                      // to be rebuilt for the new endpoints to show.
                      selected_ = static_cast<int>(row);
                      infoLineCount_ = -1;
                      rebuildRows();
                      ensureVisible();
                      requestUpdate();
                    });
  requestUpdate();
}

// ---------------------------------------------------------------------------
// Login
//
// JJWXC demands a device verification code for any client it has not seen
// before, so the flow is: account -> password -> attempt -> if the server asks
// for a code (221003), send one to the bound email/phone and retry with it.
// ---------------------------------------------------------------------------

void JjwxcActivity::promptAccountName() {
  auto handler = [this](const ActivityResult& result) {
    if (!result.isCancelled) {
      const auto& kb = std::get<KeyboardResult>(result.data);
      accountName_ = kb.text;
    }
    if (accountName_.empty()) {
      enter(State::Account);
      return;
    }
    promptPassword();
  };
  startActivityForResultWith<KeyboardEntryActivity>(handler, tr(STR_JJWXC_ACCOUNT_NAME), accountName_, 64,
                                                    InputType::Ascii);
}

void JjwxcActivity::promptPassword() {
  auto handler = [this](const ActivityResult& result) {
    if (!result.isCancelled) {
      const auto& kb = std::get<KeyboardResult>(result.data);
      password_ = kb.text;
    }
    if (password_.empty()) {
      enter(State::Account);
      return;
    }
    promptSaveScope();
  };
  startActivityForResultWith<KeyboardEntryActivity>(handler, tr(STR_PASSWORD), "", 64, InputType::Password);
}

// "用上次账号登录". The whole point of the shortcut is to skip the keyboard, so a
// stored password goes straight to startLogin(); only the scope prompt is skipped
// too, because the answer is already on the card.
void JjwxcActivity::loginWithSavedAccount() {
  if (!savedAccount_.valid()) {
    enter(State::Account);
    return;
  }
  accountName_ = savedAccount_.loginName;
  if (!savedAccount_.hasPassword()) {
    promptPassword();
    return;
  }
  password_ = savedAccount_.password;
  saveScope_ = savedAccount_.scope;
  startLogin(false);
}

// Asked once per manual login, before the request rather than after: the answer
// decides what lands on the card, and asking afterwards would mean a failed login
// had already written a password that was never verified.
void JjwxcActivity::promptSaveScope() {
  const char* options[] = {tr(STR_JJWXC_SAVE_NOTHING), tr(STR_JJWXC_SAVE_ACCOUNT), tr(STR_JJWXC_SAVE_BOTH)};
  int initial = static_cast<int>(saveScope_);
  if (initial < 0 || initial > static_cast<int>(JjwxcStore::SaveScope::AccountAndPassword)) {
    initial = static_cast<int>(JjwxcStore::SaveScope::AccountOnly);
  }
  optionPopup_.showMessage(tr(STR_JJWXC_SAVE_SCOPE), tr(STR_JJWXC_SAVE_SCOPE_HINT), options,
                           static_cast<int>(sizeof(options) / sizeof(options[0])), initial, [this](const int index) {
                             switch (index) {
                               case 0:
                                 saveScope_ = JjwxcStore::SaveScope::Nothing;
                                 break;
                               case 1:
                                 saveScope_ = JjwxcStore::SaveScope::AccountOnly;
                                 break;
                               case 2:
                                 saveScope_ = JjwxcStore::SaveScope::AccountAndPassword;
                                 break;
                               default:
                                 // Back dismisses without firing the callback, so an
                                 // out-of-range index cannot reach here; treat it as
                                 // "abort" rather than as a silent scope change.
                                 return;
                             }
                             startLogin(false);
                           });
  requestUpdate();
}

void JjwxcActivity::promptDeviceCode() {
  auto handler = [this](const ActivityResult& result) {
    if (result.isCancelled) {
      enter(State::Account);
      return;
    }
    const auto& kb = std::get<KeyboardResult>(result.data);
    const std::string code = kb.text;
    if (code.empty()) {
      enter(State::Account);
      return;
    }
    pendingDeviceCode_ = code;
    startLogin(true);
  };
  startActivityForResultWith<KeyboardEntryActivity>(handler, tr(STR_JJWXC_DEVICE_CODE), "", 8, InputType::Ascii);
}

void JjwxcActivity::startLogin(bool withDeviceCode) {
  // A login that carries no code is the start of a sequence, so it re-arms the one
  // code send that sequence is allowed. A retry (withDeviceCode) must not.
  if (!withDeviceCode) deviceCodeSent_ = false;
  if (!ensureWapSession()) {
    showMessage(tr(STR_JJWXC_ERR_MEMORY), State::Account);
    return;
  }
  const std::string checkType = withDeviceCode ? pendingCheckType_ : std::string();
  const std::string code = withDeviceCode ? pendingDeviceCode_ : std::string();
  // Lengths only. The account name is an email and the password is a password; neither
  // belongs in a serial log, and the DEBUG HTTP log already prints full URLs.
  LOG_INF(kTag, "WAP login: account=%u chars, code=%u chars, checktype='%s'", (unsigned)accountName_.size(),
          (unsigned)code.size(), checkType.c_str());

  withNetwork([this, checkType, code, withDeviceCode] {
    jobWhat_ = tr(STR_JJWXC_LOGIN);
    jobNextState_ = State::Account;
    returnState_ = State::Account;
    busyText_ = tr(STR_JJWXC_LOGINING);
    launchJob(
        [this, checkType, code, withDeviceCode] {
          jjwxc::WapLoginBuffers bufs;
          bufs.form = reinterpret_cast<char*>(scratch_);
          bufs.formCap = kWapFormBytes;
          bufs.page = reinterpret_cast<char*>(scratch_ + kWapFormBytes);
          bufs.pageCap = (scratchCap_ > kWapFormBytes) ? (scratchCap_ - kWapFormBytes) : 0;
          if (bufs.pageCap > kWapPageBytes) bufs.pageCap = kWapPageBytes;
          if (scratch_ == nullptr || bufs.formCap == 0 || bufs.pageCap < 48 * 1024) {
            jobStatus_ = jjwxc::Status::TooLarge;
            jobFailKind_ = FailKind::OutOfMemory;
            return;
          }

          wap_->setNowUnix(cookieClock());
          jjwxc::WapLoginResult res;
          const jjwxc::WapLoginStatus st =
              withDeviceCode ? jjwxc::wapLoginWithCode(*wap_, accountName_.c_str(), password_.c_str(),
                                                       checkType.c_str(), code.c_str(), bufs, res)
                             : jjwxc::wapLogin(*wap_, accountName_.c_str(), password_.c_str(), bufs, res);

          // The page buffer is NEVER logged, in whole or in part. The needs-code page
          // echoes loginname and loginpass back into the form in cleartext --
          // type="password" only affects how a browser renders it -- so printing any of
          // it would put the password in the serial log and, if anyone saved it, on the
          // card.
          LOG_INF(kTag, "WAP login -> %s http=%d redirects=%u readerId=%lu cookies=%u truncated=%d cookieTrunc=%d",
                  jjwxc::wapLoginStatusText(st), res.httpStatus, (unsigned)res.redirects,
                  (unsigned long)res.readerId, (unsigned)jar_->count(cookieClock()), (int)res.pageTruncated,
                  (int)res.cookieHeaderTruncated);

          switch (st) {
            case jjwxc::WapLoginStatus::Ok: {
              jobStatus_ = jjwxc::Status::Ok;
              // The jar IS the session, so this is the write that makes the login
              // survive a reboot. Without it every power cycle costs another attempt
              // against a risk-controlled account.
              if (!JjwxcStore::saveCookies(*jar_)) {
                LOG_ERR(kTag, "saveCookies failed; this session will not survive a reboot");
              }
              // NAMES only, never values -- a log line must stay shareable. This exists
              // to answer one question the previous run could not: every WAP login so
              // far has demanded a fresh emailed code, and if the site hands back a
              // device-recognition cookie (certification / wap_reader_openid are the
              // candidates) then preserving it across a logout might stop that. Without
              // the names it is guesswork, and guessing costs a real login attempt.
              {
                const uint64_t now = cookieClock();
                LOG_INF(kTag, "session cookies: sid=%d JJSESS=%d certification=%d nickname=%d openid=%d JJEVER=%d "
                              "closecomment=%d",
                        (int)jar_->has("sid", now), (int)jar_->has("JJSESS", now), (int)jar_->has("certification", now),
                        (int)jar_->has("nickname", now), (int)jar_->has("wap_reader_openid", now),
                        (int)jar_->has("JJEVER", now), (int)jar_->has("userclosecomment", now));
              }
              // readerId rides along in the device file, which nothing clears. The
              // fingerprint field is left as it was: WAP does not use it, and blanking
              // a value a previous App-API login stored would be a pointless loss.
              JjwxcStore::DeviceIdentity device;
              if (!JjwxcStore::loadDevice(device)) device = JjwxcStore::DeviceIdentity{};
              if (res.readerId != 0) snprintf(device.readerId, sizeof(device.readerId), "%lu",
                                             (unsigned long)res.readerId);
              if (!JjwxcStore::saveDevice(device)) LOG_ERR(kTag, "saveDevice failed after login");
              // Only a login the server accepted may write the shortcut: saving a
              // mistyped password would make the next "last account" login fail too,
              // and the user would have no idea why.
              persistSavedAccount();
              break;
            }
            case jjwxc::WapLoginStatus::NeedDeviceCode:
              // Reported as a successful job: pollJob() turns needDeviceCode_ into the
              // code prompt, and a failure path would skip it.
              jobStatus_ = jjwxc::Status::Ok;
              pendingCheckType_ = res.checkType[0] != '\0' ? res.checkType : "email";
              needDeviceCode_ = true;
              break;
            case jjwxc::WapLoginStatus::Refused:
              jobStatus_ = jjwxc::Status::BadCredentials;
              jobFailKind_ = FailKind::LoginReturned;
              break;
            case jjwxc::WapLoginStatus::Network:
              jobStatus_ = jjwxc::Status::Network;
              jobDetailCode_ = res.httpStatus;
              break;
            case jjwxc::WapLoginStatus::Protocol:
            default:
              jobStatus_ = jjwxc::Status::Protocol;
              jobDetailCode_ = res.httpStatus;
              LOG_ERR(kTag, "unrecognised login page: http=%d redirects=%u truncated=%d", res.httpStatus,
                      (unsigned)res.redirects, (int)res.pageTruncated);
              break;
          }
        },
        tr(STR_JJWXC_LOGINING));
  },
              State::Account);
}

// Worker task. Reads accountName_/password_/saveScope_, which the UI thread filled
// in before launching and cannot touch while busyScreen_ owns the input, and
// publishes only an atomic flag: savedAccount_ owns std::strings that rebuildRows()
// walks, so the copy happens in applyPersistedAccount() on the UI thread.
bool JjwxcActivity::persistSavedAccount() {
  JjwxcStore::SavedAccount acc;
  acc.scope = saveScope_;
  if (saveScope_ != JjwxcStore::SaveScope::Nothing) {
    acc.loginName = accountName_;
    if (saveScope_ == JjwxcStore::SaveScope::AccountAndPassword) acc.password = password_;
  }
  const bool ok = JjwxcStore::saveAccount(acc);
  if (!ok) {
    // Not fatal: the session itself is already on the card, so this login still
    // worked. It only means the shortcut will not be there next time.
    LOG_ERR(kTag, "saveAccount failed (scope=%d)", (int)saveScope_);
    return false;
  }
  jobAccountPersisted_.store(true);
  return true;
}

void JjwxcActivity::applyPersistedAccount() {
  if (!jobAccountPersisted_.exchange(false)) return;
  savedAccount_ = JjwxcStore::SavedAccount{};
  if (saveScope_ == JjwxcStore::SaveScope::Nothing) {
    // The user declined to store the password, so do not keep the plaintext alive
    // in RAM for the rest of the session either.
    password_.clear();
    return;
  }
  savedAccount_.scope = saveScope_;
  savedAccount_.loginName = accountName_;
  if (saveScope_ == JjwxcStore::SaveScope::AccountAndPassword) {
    savedAccount_.password = password_;
  } else {
    password_.clear();
  }
}
