#include "PlusAudioPlayerActivity.h"

#if defined(CROSSPOINT_PLUS_PORT)

#include <Arduino.h>
#include <Bitmap.h>
#include <CrossPointSettings.h>
#include <HalStorage.h>
#include <JpegToBmpConverter.h>
#include <Logging.h>
#include <PngToBmpConverter.h>
#include <fcntl.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "I18n.h"
#include "components/UITheme.h"
#include "components/icons/listIcons48.h"
#include "fontIds.h"
#include "plus_media_decoder.h"
#include "plus_media_player.h"

namespace {

constexpr const char* kDir = "/music";
constexpr const char* kTag = "MUSIC";
constexpr const char* kCoverDir = "/.crosspoint";
/* Scratch files for the one-shot cover conversion. The BMP is what the page
 * draws; the .src holds the raw JPEG/PNG bytes the converters take. */
constexpr const char* kCoverSrc = "/.crosspoint/audio_cover.src";
constexpr const char* kCoverBmp = "/.crosspoint/audio_cover.bmp";
constexpr int kCoverPixels = 456; /* the art box of the 480 px card, drawn 1:1 */
constexpr int kGap = 8;
/* The 456 px APIC/Opus picture is parsed and converted, but the 1-bit
 * drawBitmapCropToFill path shears the page (cover art draw corrupts the
 * framebuffer rows on this panel). Keep the system placeholder until that draw
 * is fixed; the extraction itself is host-tested and ready. */
constexpr bool kShowCover = false;

bool isAudioFile(const char* name) {
  if (name == nullptr) return false;
  const size_t len = std::strlen(name);
  if (len < 5) return false;
  const char* ext = name + len;
  while (ext > name && ext[-1] != '.') --ext;
  if (ext <= name) return false;
  char low[6] = {0};
  const size_t n = std::min<size_t>(len - static_cast<size_t>(ext - name), sizeof(low) - 1);
  for (size_t i = 0; i < n; ++i) low[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(ext[i])));
  return std::strcmp(low, "wav") == 0 || std::strcmp(low, "mp3") == 0 || std::strcmp(low, "opus") == 0 ||
         std::strcmp(low, "ogg") == 0;
}

void formatClock(char* out, size_t cap, uint32_t seconds) {
  std::snprintf(out, cap, "%u:%02u", static_cast<unsigned>(seconds / 60), static_cast<unsigned>(seconds % 60));
}

std::string baseName(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

const char* codecName(plus_media::Codec codec) {
  switch (codec) {
    case plus_media::Codec::Wav:
      return "WAV";
    case plus_media::Codec::Opus:
      return "OPUS";
    case plus_media::Codec::Mp3:
      return "MP3";
    default:
      return "";
  }
}

/* "44.1 kHz" / "48 kHz": the rate the file stores, not the 16 kHz output. */
void formatRate(char* out, size_t cap, uint32_t hz) {
  if (hz == 0) {
    std::snprintf(out, cap, "--");
  } else if (hz % 1000 == 0) {
    std::snprintf(out, cap, "%u kHz", static_cast<unsigned>(hz / 1000));
  } else {
    const unsigned tenths = ((hz % 1000) + 50) / 100;
    if (tenths >= 10) {
      std::snprintf(out, cap, "%u kHz", static_cast<unsigned>(hz / 1000 + 1));
    } else {
      std::snprintf(out, cap, "%u.%u kHz", static_cast<unsigned>(hz / 1000), tenths);
    }
  }
}

bool hitRect(const Rect& r, int x, int y) {
  return r.width > 0 && r.height > 0 && x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

/* ------------------------------------------------------------- geometry -- */
/* One source for what is drawn and what is tapped (Golden Rule 14): both the
 * render pass and the touch handler call makeLayout(), so a button can never be
 * painted in one place and hit in another. */
constexpr int kCardRadius = 16;
constexpr int kArtInset = 12;
constexpr int kButtonRadius = 22;
constexpr int kButtonHeight = 104;
constexpr int kButtonWidth = 168;
constexpr int kButtonGap = 24;
constexpr int kProgressHeight = 14;

struct PlayerLayout {
  Rect card;
  Rect art;
  Rect bar;
  Rect barHit; /* taller than the bar so a seek tap is easy to land */
  Rect transport[3];
  int titleTop;
  int titleHeight;
  int metaTop;
  int metaHeight;
  int timeTop;
  int timeHeight;
};

PlayerLayout makeLayout(const GfxRenderer& renderer, const ThemeMetrics& metrics) {
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int pad = metrics.contentSidePadding;
  const int contentWidth = std::max(0, width - pad * 2);
  const int top = metrics.topPadding + metrics.headerHeight + metrics.tabBarHeight;
  const int bottom = height - 24;

  constexpr int kGapCover = 40;
  constexpr int kGapTitle = 12;
  constexpr int kGapMeta = 34;
  constexpr int kGapBar = 12;
  constexpr int kGapTimes = 34;

  PlayerLayout layout{};
  layout.titleHeight = renderer.getLineHeight(NOTOSERIF_TITLE_FONT_ID);
  layout.metaHeight = renderer.getLineHeight(UI_10_FONT_ID);
  layout.timeHeight = renderer.getLineHeight(NOTOSANS_18_FONT_ID);

  const int fixed = kGapCover + layout.titleHeight + kGapTitle + layout.metaHeight + kGapMeta + kProgressHeight +
                    kGapBar + layout.timeHeight + kGapTimes + kButtonHeight;
  const int band = std::max(0, bottom - top);
  int card = std::min(contentWidth, 480);
  if (card + fixed > band) card = std::max(120, band - fixed);

  int y = top + std::max(0, (band - (card + fixed)) / 2);
  layout.card = Rect((width - card) / 2, y, card, card);
  layout.art = Rect(layout.card.x + kArtInset, layout.card.y + kArtInset, card - 2 * kArtInset, card - 2 * kArtInset);
  y = layout.card.y + card + kGapCover;

  layout.titleTop = y;
  y += layout.titleHeight + kGapTitle;
  layout.metaTop = y;
  y += layout.metaHeight + kGapMeta;

  layout.bar = Rect(pad, y, contentWidth, kProgressHeight);
  layout.barHit = Rect(pad, y - 16, contentWidth, kProgressHeight + 32);
  y += kProgressHeight + kGapBar;

  layout.timeTop = y;
  y += layout.timeHeight + kGapTimes;

  const int stripWidth = kButtonWidth * 3 + kButtonGap * 2;
  const int stripX = (width - stripWidth) / 2;
  for (int i = 0; i < 3; ++i) {
    layout.transport[i] = Rect(stripX + i * (kButtonWidth + kButtonGap), y, kButtonWidth, kButtonHeight);
  }
  return layout;
}

/* -------------------------------------------------------------- glyphs --- */
/* Drawn, not typed: the old page spelled transport controls "|<", ">", ">|"
 * in the body font. These are geometric so they stay crisp at any size. */
void drawTriangle(const GfxRenderer& renderer, int cx, int cy, int width, int height, bool pointingRight,
                  bool ink) {
  int xs[3];
  int ys[3];
  ys[0] = cy - height / 2;
  ys[1] = cy + height / 2;
  ys[2] = cy;
  xs[0] = pointingRight ? cx - width / 2 : cx + width / 2;
  xs[1] = xs[0];
  xs[2] = pointingRight ? cx + width / 2 : cx - width / 2;
  renderer.fillPolygon(xs, ys, 3, ink);
}

void drawPlayGlyph(const GfxRenderer& renderer, const Rect& box, bool ink) {
  /* A right triangle looks left-heavy when centred on its bounding box. */
  drawTriangle(renderer, box.x + box.width / 2 + 4, box.y + box.height / 2, 40, 46, true, ink);
}

void drawPauseGlyph(const GfxRenderer& renderer, const Rect& box, bool ink) {
  const int cx = box.x + box.width / 2;
  const int cy = box.y + box.height / 2;
  constexpr int kBarWidth = 12;
  constexpr int kBarHeight = 46;
  constexpr int kBarGap = 10;
  renderer.fillRect(cx - kBarGap / 2 - kBarWidth, cy - kBarHeight / 2, kBarWidth, kBarHeight, ink);
  renderer.fillRect(cx + kBarGap / 2, cy - kBarHeight / 2, kBarWidth, kBarHeight, ink);
}

void drawSkipGlyph(const GfxRenderer& renderer, const Rect& box, bool toNext, bool ink) {
  const int cx = box.x + box.width / 2;
  const int cy = box.y + box.height / 2;
  constexpr int kBarWidth = 7;
  constexpr int kBarHeight = 46;
  constexpr int kTriangle = 36;
  constexpr int kGlyphGap = 4;
  /* Bar and triangle are laid out as one 47 px block so both buttons carry the
   * same optical weight and the mirror image lines up. */
  const int blockWidth = kTriangle + kGlyphGap + kBarWidth;
  const int left = cx - blockWidth / 2;
  if (toNext) {
    drawTriangle(renderer, left + kTriangle / 2, cy, kTriangle, kBarHeight, true, ink);
    renderer.fillRect(left + kTriangle + kGlyphGap, cy - kBarHeight / 2, kBarWidth, kBarHeight, ink);
  } else {
    renderer.fillRect(left, cy - kBarHeight / 2, kBarWidth, kBarHeight, ink);
    drawTriangle(renderer, left + kGlyphGap + kBarWidth + kTriangle / 2, cy, kTriangle, kBarHeight, false, ink);
  }
}

}  // namespace

void PlusAudioPlayerActivity::onEnter() {
  (void)Storage.ensureDirectoryExists(kDir);
  loadTracks();
  phase_ = Phase::List;
  lastSecond_ = 0;
  lastState_ = -1;
  external_ = false;
  externalName_.clear();
  reason_.clear();

  if (!initialPath_.empty()) {
    /* Only an exact /music path counts as a list entry: matching on the base
     * name played the wrong file when two folders held the same file name. */
    int index = -1;
    for (int i = 0; i < count_; ++i) {
      char path[320];
      std::snprintf(path, sizeof(path), "%s/%s", kDir, tracks_[i].name);
      if (initialPath_ == path) {
        index = i;
        break;
      }
    }
    if (index >= 0) {
      playTrack(index);
    } else {
      /* A file outside /music: the transport page is still the right surface,
       * but Up/Down cannot step through a list that does not contain it. */
      external_ = true;
      externalName_ = baseName(initialPath_);
      playPath(initialPath_);
    }
    LOG_INF(kTag, "page enter from %s: %d track(s)", initialPath_.c_str(), count_);
    return;
  }

  LOG_INF(kTag, "page enter: %d track(s) under %s", count_, kDir);
  requestUpdate();
}

void PlusAudioPlayerActivity::onExit() {
  /* The page owns the transport while it is open. Keeping a track playing after
   * the page is popped would also remove the only preventAutoSleep() holder. */
  plus_media::stop();
  clearCover();
  LOG_INF(kTag, "page exit");
  Activity::onExit();
}

void PlusAudioPlayerActivity::prepareForSleep() {
  plus_media::stop();
}

bool PlusAudioPlayerActivity::preventAutoSleep() { return plus_media::active(); }

/* ------------------------------------------------------------------ list -- */

void PlusAudioPlayerActivity::loadTracks() {
  count_ = 0;
  const std::vector<String> names = Storage.listFiles(kDir, kMaxTracks * 2);
  for (const auto& name : names) {
    if (count_ >= kMaxTracks) break;
    if (!isAudioFile(name.c_str())) continue;
    /* A name that does not fit would be truncated into a different path. */
    if (std::strlen(name.c_str()) >= sizeof(Track::name)) continue;
    char path[512];
    std::snprintf(path, sizeof(path), "%s/%s", kDir, name.c_str());
    HalFile file = Storage.open(path, O_RDONLY);
    if (!file) continue;
    Track& track = tracks_[count_++];
    std::snprintf(track.name, sizeof(track.name), "%s", name.c_str());
    track.bytes = static_cast<uint32_t>(file.size());
  }
  if (selected_ >= count_) selected_ = count_ > 0 ? count_ - 1 : 0;
  LOG_INF(kTag, "list: %d track(s)", count_);
}

void PlusAudioPlayerActivity::playPath(const std::string& path) {
  lastPath_ = path;
  phase_ = Phase::Player;
  lastSecond_ = 0;
  lastState_ = -1;
  LOG_INF(kTag, "play %s", path.c_str());
  if (!plus_media::play(path.c_str(), SETTINGS.audioVolume)) {
    resolveFailure();
    return;
  }
  if (kShowCover) refreshCover(path);
  requestUpdate();
}

void PlusAudioPlayerActivity::playTrack(int index) {
  if (index < 0 || index >= count_) return;
  selected_ = index;
  external_ = false;
  externalName_.clear();
  char path[512];
  std::snprintf(path, sizeof(path), "%s/%s", kDir, tracks_[index].name);
  playPath(path);
}

void PlusAudioPlayerActivity::moveSelection(int delta) {
  if (count_ == 0) return;
  int next = selected_ + delta;
  if (next < 0) next = count_ - 1;
  if (next >= count_) next = 0;
  if (next == selected_) return;
  selected_ = next;
  requestUpdate();
}

void PlusAudioPlayerActivity::stepTrack(int delta) {
  if (external_ || count_ == 0) return;
  int next = selected_ + delta;
  if (next < 0) next = count_ - 1;
  if (next >= count_) next = 0;
  playTrack(next);
}

bool PlusAudioPlayerActivity::seekBy(int seconds) {
  const int64_t now = plus_media::positionSeconds();
  int64_t target = now + seconds;
  if (target < 0) target = 0;
  const uint32_t total = plus_media::durationSeconds();
  if (total > 0 && target >= static_cast<int64_t>(total)) target = total > 1 ? total - 1 : 0;
  return plus_media::seekSeconds(static_cast<uint32_t>(target));
}

int PlusAudioPlayerActivity::rowCount() const { return count_; }

int PlusAudioPlayerActivity::rowHeight() const { return GUI.getListRowStep(true); }

int PlusAudioPlayerActivity::listTop() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  return metrics.topPadding + metrics.headerHeight + metrics.tabBarHeight + kGap;
}

int PlusAudioPlayerActivity::listHeight() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  return std::max(0, renderer.getScreenHeight() - listTop() - metrics.buttonHintsHeight - kGap);
}

std::string PlusAudioPlayerActivity::rowTitleOf(int row) const {
  if (row < 0 || row >= count_) return "";
  return tracks_[row].name;
}

std::string PlusAudioPlayerActivity::rowSubtitleOf(int row) const {
  if (row < 0 || row >= count_) return "";
  char buf[48];
  std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(tracks_[row].bytes) / 1024.0);
  return buf;
}

void PlusAudioPlayerActivity::togglePlayback() {
  if (plus_media::state() == plus_media::State::Ended) {
    /* Ended is not "paused at the end": restart, or every press would stick. */
    if (!lastPath_.empty()) playPath(lastPath_);
    return;
  }
  plus_media::togglePause();
  lastState_ = -1;
  requestUpdate();
}

/* --------------------------------------------------------------- failure -- */

void PlusAudioPlayerActivity::resolveFailure() {
  char error[192] = {0};
  plus_media::lastError(error, sizeof(error));
  reason_.clear();
  if (error[0] != '\0') {
    /* The service reports "<reason>: <path>"; the card shows the two parts in
     * their own styles, so keep only the reason here. */
    const char* sep = std::strstr(error, ": /");
    reason_.assign(error, sep != nullptr ? static_cast<size_t>(sep - error) : std::strlen(error));
  }
  if (reason_.empty()) reason_ = tr(STR_FAILED_LOWER);
  plus_media::stop();
  phase_ = Phase::Error;
  LOG_ERR(kTag, "playback failed: %s (%s)", reason_.c_str(), lastPath_.c_str());
  requestUpdate();
}

/* ----------------------------------------------------------------- cover -- */

void PlusAudioPlayerActivity::clearCover() {
  coverReady_ = false;
  coverPath_.clear();
  Storage.remove(kCoverBmp);
  Storage.remove(kCoverSrc);
}

void PlusAudioPlayerActivity::refreshCover(const std::string& path) {
  if (coverReady_ && coverPath_ == path) return;
  coverReady_ = false;
  coverPath_ = path;
  Storage.remove(kCoverBmp);

  if (!Storage.ensureDirectoryExists(kCoverDir)) return;

  bool jpeg = false;
  {
    plus_media::CoverArt art;
    if (!plus_media::readCover(path.c_str(), art)) {
      LOG_INF(kTag, "no embedded cover: %s", path.c_str());
      return;
    }
    jpeg = art.jpeg;
    LOG_INF(kTag, "cover %u B (%s)", static_cast<unsigned>(art.size), jpeg ? "jpeg" : "png");

    HalFile source;
    if (!Storage.openFileForWrite(kTag, kCoverSrc, source)) return;
    if (source.write(art.data, art.size) != static_cast<int>(art.size)) {
      LOG_ERR(kTag, "cannot stage cover art (%u B)", static_cast<unsigned>(art.size));
      Storage.remove(kCoverSrc);
      return;
    }
    source.flush();
  } /* the raw picture is on the card now; its PSRAM copy is freed here */

  bool converted = false;
  {
    HalFile input;
    HalFile output;
    if (Storage.openFileForRead(kTag, kCoverSrc, input) && Storage.openFileForWrite(kTag, kCoverBmp, output)) {
      /* Same scratch loan the image viewer uses: the converters borrow the
       * framebuffer while the page is not mid-render. */
      GfxRenderer::FrameBufferLoan loan(renderer);
      converted = jpeg ? JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(input, output, kCoverPixels,
                                                                           kCoverPixels, /*crop=*/true)
                       : PngToBmpConverter::pngFileTo1BitBmpStreamWithSize(input, output, kCoverPixels, kCoverPixels,
                                                                          /*crop=*/true);
      output.flush();
    }
  }
  Storage.remove(kCoverSrc);
  if (!converted) {
    LOG_ERR(kTag, "cover conversion failed: %s", path.c_str());
    Storage.remove(kCoverBmp);
    return;
  }
  coverReady_ = true;
}

/* ------------------------------------------------------------------ loop -- */

void PlusAudioPlayerActivity::loop() {
  if (phase_ == Phase::List) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      if (fromFileBrowser_) {
        finish();
      } else {
        activityManager.goToApps();
      }
      return;
    }
    if (mappedInput.wasPressed(MappedInputManager::Button::Up)) moveSelection(-1);
    if (mappedInput.wasPressed(MappedInputManager::Button::Down)) moveSelection(1);
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      playTrack(selected_);
      return;
    }
    const auto touch = handleListTouch(selected_, rowCount(), listTop(), listHeight(), true);
    if (touch == ListTouchResult::Activated) {
      playTrack(selected_);
      return;
    }
    return;
  }

  if (phase_ == Phase::Error) {
    /* Back leaves the card the way it was entered; Select retries the same
     * path, so a card held in the wrong slot does not need a page re-entry. */
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      if (fromFileBrowser_) {
        finish();
      } else {
        phase_ = Phase::List;
        requestUpdate();
      }
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && !lastPath_.empty()) playPath(lastPath_);
    return;
  }

  /* Player phase. */
  if (plus_media::state() == plus_media::State::Error) {
    resolveFailure();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    plus_media::stop();
    if (fromFileBrowser_) {
      finish();
      return;
    }
    phase_ = Phase::List;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    togglePlayback();
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Up)) {
    stepTrack(-1);
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Down)) {
    stepTrack(1);
    return;
  }
  if (plus_media::seekable()) {
    if (mappedInput.wasPressed(MappedInputManager::Button::Left)) (void)seekBy(-10);
    if (mappedInput.wasPressed(MappedInputManager::Button::Right)) (void)seekBy(10);
  } else {
    if (mappedInput.wasPressed(MappedInputManager::Button::Left)) stepTrack(-1);
    if (mappedInput.wasPressed(MappedInputManager::Button::Right)) stepTrack(1);
  }

#if FREEINK_CAP_TOUCH
  int tapX = 0;
  int tapY = 0;
  if (mappedInput.wasScreenTapped(tapX, tapY)) handlePlayerTouch(tapX, tapY);
#endif

  /* Repaint on the clock every other second only: a player page has no claim on
   * a 1 Hz full refresh. State changes repaint immediately. */
  const uint32_t second = plus_media::positionSeconds();
  const int stateValue = static_cast<int>(plus_media::state());
  if (second / 10 != lastSecond_ / 10 || stateValue != lastState_) {
    lastSecond_ = second;
    lastState_ = stateValue;
    requestUpdate();
  }
}

void PlusAudioPlayerActivity::handlePlayerTouch(int x, int y) {
  const PlayerLayout layout = makeLayout(renderer, UITheme::getInstance().getMetrics());
  if (hitRect(layout.transport[1], x, y)) {
    togglePlayback();
    return;
  }
  if (hitRect(layout.transport[0], x, y)) {
    stepTrack(-1);
    return;
  }
  if (hitRect(layout.transport[2], x, y)) {
    stepTrack(1);
    return;
  }
  if (hitRect(layout.barHit, x, y) && plus_media::seekable() && layout.bar.width > 0) {
    const uint32_t total = plus_media::durationSeconds();
    if (total > 0) {
      const int rel = std::clamp(x - layout.bar.x, 0, layout.bar.width);
      const uint32_t target = static_cast<uint32_t>((static_cast<uint64_t>(rel) * total) / layout.bar.width);
      if (plus_media::seekSeconds(target)) {
        lastState_ = -1;
        requestUpdate();
      }
    }
  }
}

/* ---------------------------------------------------------------- render -- */

void PlusAudioPlayerActivity::renderPlayer() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const int pad = metrics.contentSidePadding;
  const PlayerLayout layout = makeLayout(renderer, metrics);

  /* Cover card. The art is inset so the rounded frame stays visible around it;
   * no art means the system music note, never a blank box. */
  renderer.fillRoundedRect(layout.card.x, layout.card.y, layout.card.width, layout.card.height, kCardRadius,
                           Color::White);
  bool drewCover = false;
  if (kShowCover && coverReady_) {
    HalFile file;
    if (Storage.openFileForRead(kTag, kCoverBmp, file)) {
      Bitmap bitmap(file);
      if (bitmap.parseHeaders() == BmpReaderError::Ok && bitmap.getWidth() > 0 && bitmap.getHeight() > 0) {
        drewCover =
            renderer.drawBitmapCropToFill(bitmap, layout.art.x, layout.art.y, layout.art.width, layout.art.height);
      }
    }
  }
  if (!drewCover) {
    const int note = std::max(48, layout.art.width * 2 / 5);
    const int noteX = layout.art.x + (layout.art.width - note) / 2;
    const int noteY = layout.art.y + (layout.art.height - note) / 2;
    renderer.drawMaskAA(icon_music_48_bits, icon_music_48.w, icon_music_48.h, noteX, noteY, note, note,
                        /*maskInverted=*/true, /*inkBlack=*/true, /*rotate90=*/false);
  }
  renderer.drawRoundedRect(layout.card.x, layout.card.y, layout.card.width, layout.card.height, 2, kCardRadius, true);

  const std::string title = external_ ? externalName_ : rowTitleOf(selected_);
  const std::string shownTitle =
      renderer.truncatedText(NOTOSERIF_TITLE_FONT_ID, title.c_str(), width - pad * 2, EpdFontFamily::BOLD);
  const int titleWidth = renderer.getTextWidth(NOTOSERIF_TITLE_FONT_ID, shownTitle.c_str(), EpdFontFamily::BOLD);
  renderer.drawText(NOTOSERIF_TITLE_FONT_ID, (width - titleWidth) / 2, layout.titleTop, shownTitle.c_str(), true,
                    EpdFontFamily::BOLD);

  const std::string source = lastPath_;
  const std::string shownSource = renderer.truncatedText(UI_10_FONT_ID, source.c_str(), width - pad * 2);
  const int sourceWidth = renderer.getTextWidth(UI_10_FONT_ID, shownSource.c_str());
  renderer.drawText(UI_10_FONT_ID, (width - sourceWidth) / 2, layout.metaTop, shownSource.c_str(), true);

  uint32_t position = plus_media::positionSeconds();
  const uint32_t total = plus_media::durationSeconds();
  if (total > 0 && position > total) position = total;

  renderer.fillRoundedRect(layout.bar.x, layout.bar.y, layout.bar.width, layout.bar.height, layout.bar.height / 2,
                           Color::White);
  renderer.drawRoundedRect(layout.bar.x, layout.bar.y, layout.bar.width, layout.bar.height, 2,
                           layout.bar.height / 2, true);
  if (total > 0 && layout.bar.width > 8) {
    const int innerWidth = layout.bar.width - 6;
    const int filled = static_cast<int>((static_cast<uint64_t>(innerWidth) * position) / total);
    if (filled > 0 && filled < layout.bar.height) {
      renderer.fillRect(layout.bar.x + 3, layout.bar.y + 3, filled, layout.bar.height - 6, true);
    } else if (filled > 0) {
      renderer.fillRoundedRect(layout.bar.x + 3, layout.bar.y + 3, filled, layout.bar.height - 6,
                               (layout.bar.height - 6) / 2, Color::Black);
    }
  }

  char now[16];
  char totalText[16];
  formatClock(now, sizeof(now), position);
  if (total > 0) {
    formatClock(totalText, sizeof(totalText), total);
  } else {
    std::snprintf(totalText, sizeof(totalText), "--:--");
  }
  renderer.drawText(NOTOSANS_18_FONT_ID, layout.bar.x, layout.timeTop, now, true);
  const int smallLineHeight = renderer.getLineHeight(UI_12_FONT_ID);
  const int totalWidth = renderer.getTextWidth(UI_12_FONT_ID, totalText);
  renderer.drawText(UI_12_FONT_ID, layout.bar.x + layout.bar.width - totalWidth,
                    layout.timeTop + (layout.timeHeight - smallLineHeight), totalText, true);

  /* Transport: drawn and hit from the same rects (Golden Rule 14). */
  const bool playing = plus_media::state() == plus_media::State::Playing;
  const bool canSkip = !external_ && count_ > 0;

  const Rect& previous = layout.transport[0];
  renderer.fillRoundedRect(previous.x, previous.y, previous.width, previous.height, kButtonRadius, Color::White);
  renderer.drawRoundedRect(previous.x, previous.y, previous.width, previous.height, 2, kButtonRadius, true);
  if (canSkip) drawSkipGlyph(renderer, previous, /*toNext=*/false, /*ink=*/true);

  const Rect& middle = layout.transport[1];
  if (playing) {
    renderer.fillRoundedRect(middle.x, middle.y, middle.width, middle.height, kButtonRadius, Color::Black);
    drawPauseGlyph(renderer, middle, /*ink=*/false);
  } else {
    renderer.fillRoundedRect(middle.x, middle.y, middle.width, middle.height, kButtonRadius, Color::White);
    renderer.drawRoundedRect(middle.x, middle.y, middle.width, middle.height, 2, kButtonRadius, true);
    drawPlayGlyph(renderer, middle, /*ink=*/true);
  }

  const Rect& next = layout.transport[2];
  renderer.fillRoundedRect(next.x, next.y, next.width, next.height, kButtonRadius, Color::White);
  renderer.drawRoundedRect(next.x, next.y, next.width, next.height, 2, kButtonRadius, true);
  if (canSkip) drawSkipGlyph(renderer, next, /*toNext=*/true, /*ink=*/true);
}

void PlusAudioPlayerActivity::renderFailure() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int pad = metrics.contentSidePadding;
  const int top = metrics.topPadding + metrics.headerHeight + metrics.tabBarHeight;
  const int band = std::max(0, height - 24 - top);

  const int cardHeight = std::min(std::max(band - 32, 240), 460);
  const Rect card{pad, top + (band - cardHeight) / 2, width - pad * 2, cardHeight};
  renderer.fillRoundedRect(card.x, card.y, card.width, card.height, kCardRadius, Color::White);
  renderer.drawRoundedRect(card.x, card.y, card.width, card.height, 2, kCardRadius, true);

  constexpr int kInner = 32;
  const int textWidth = card.width - kInner * 2;
  const int textX = card.x + kInner;

  /* Localised headline plus the service's own word, so "无法打开文件" explains
   * itself and "file not found" still names the exact failure. */
  const bool cannotOpen =
      reason_.find("not found") != std::string::npos || reason_.find("too long") != std::string::npos;
  const int headlineHeight = renderer.getLineHeight(UI_12_FONT_ID);
  const int detailHeight = renderer.getLineHeight(SMALL_FONT_ID);
  int y = card.y + 44;
  UITheme::drawCenteredWrappedText(renderer, Rect{textX, y, textWidth, headlineHeight}, UI_12_FONT_ID,
                                   cannotOpen ? tr(STR_FILE_OPEN_FAILED) : tr(STR_FAILED_LOWER), 1, true,
                                   EpdFontFamily::BOLD);
  y += headlineHeight + 10;
  UITheme::drawCenteredWrappedText(renderer, Rect{textX, y, textWidth, detailHeight * 2}, SMALL_FONT_ID,
                                   reason_.c_str(), 2);
  y += detailHeight * 2 + 24;

  const int hintHeight = renderer.getLineHeight(SMALL_FONT_ID);
  char hint[64];
  std::snprintf(hint, sizeof(hint), "%s · %s", tr(STR_BACK), tr(STR_RETRY));
  UITheme::drawCenteredWrappedText(
      renderer, Rect{textX, card.y + card.height - hintHeight - 32, textWidth, hintHeight}, SMALL_FONT_ID, hint, 1);

  const int pathBottom = card.y + card.height - hintHeight - 32 - 20;
  if (pathBottom > y) {
    UITheme::drawCenteredWrappedText(renderer, Rect{textX, y, textWidth, pathBottom - y}, UI_10_FONT_ID,
                                     lastPath_.c_str(), 3, true, EpdFontFamily::REGULAR,
                                     UITheme::TextVerticalAlignment::TOP);
  }
}

void PlusAudioPlayerActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();

  renderer.clearScreen();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.headerHeight}, tr(STR_MUSIC));

  char status[128];
  char index[16];
  const char* subtitle = "";
  const char* right = nullptr;
  if (phase_ == Phase::List) {
    if (count_ == 0) {
      subtitle = tr(STR_NO_FILES_FOUND);
    } else {
      std::snprintf(status, sizeof(status), "%d · %s", count_, kDir);
      subtitle = status;
    }
  } else if (phase_ == Phase::Error) {
    subtitle = tr(STR_FAILED_LOWER);
  } else {
    const char* codec = codecName(plus_media::codec());
    if (plus_media::state() == plus_media::State::Loading || codec[0] == '\0') {
      subtitle = tr(STR_LOADING_POPUP);
    } else {
      char rate[16];
      formatRate(rate, sizeof(rate), plus_media::sampleRate());
      std::snprintf(status, sizeof(status), "%s · %s", codec, rate);
      subtitle = status;
    }
    if (!external_ && count_ > 0) {
      std::snprintf(index, sizeof(index), "%d/%d", selected_ + 1, count_);
      right = index;
    }
  }
  GUI.drawSubHeader(renderer, Rect{0, metrics.topPadding + metrics.headerHeight, width, metrics.tabBarHeight},
                    subtitle, right);

  if (phase_ == Phase::List) {
    const Rect list{0, listTop(), width, listHeight()};
    if (rowCount() > 0) {
      GUI.drawList(renderer, list, rowCount(), std::min(selected_, rowCount() - 1),
                   [this](const int i) { return rowTitleOf(i); },
                   [this](const int i) { return rowSubtitleOf(i); });
    } else {
      GUI.drawEmptyState(renderer, list, tr(STR_NO_FILES_FOUND));
    }
  } else if (phase_ == Phase::Error) {
    renderFailure();
  } else {
    renderPlayer();
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}

/* ----------------------------------------------------------------- debug -- */

void PlusAudioPlayerActivity::debugConfirm() {
  if (phase_ == Phase::List) {
    playTrack(selected_);
  } else if (phase_ == Phase::Error) {
    if (!lastPath_.empty()) playPath(lastPath_);
  } else {
    togglePlayback();
  }
}

void PlusAudioPlayerActivity::debugCancel() {
  plus_media::stop();
  if (fromFileBrowser_) {
    finish();
  } else {
    activityManager.goToApps();
  }
}

#endif  // CROSSPOINT_PLUS_PORT