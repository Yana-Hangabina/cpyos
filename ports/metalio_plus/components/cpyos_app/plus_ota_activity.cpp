#include "plus_ota_activity.h"

#include <Arduino.h>
#include <HalDisplay.h>
#include <HalPowerManager.h>
#include <I18n.h>
#include <WiFi.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_system.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "BackgroundWork.h"
#include "NetworkStartup.h"
#include "WifiCredentialStore.h"
#include "components/StatusCards.h"
#include "components/UITheme.h"

namespace {
constexpr const char* kTempPath = "/.crosspoint/ota/update.bin";

void otaProgress(size_t done, size_t total, void* ctx) {
  if (auto* self = static_cast<PlusOtaActivity*>(ctx)) self->publishProgress(done, total);
}

// Wire format for plus_ota::installPacks(): same (done, total) shape as the firmware
// download, so the one progress bar serves both.
void packProgress(size_t done, size_t total, void* ctx) {
  if (auto* self = static_cast<PlusOtaActivity*>(ctx)) self->publishProgress(done, total);
}

bool hit(const Rect& r, int x, int y) {
  return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

// The data-pack row's value. Technical, language-neutral, and deliberately not a new
// translation key: the English i18n blob has ~6 bytes of headroom, and a pack state is a
// technical fact ("i18n stale", "core 3500/8105") before it is prose. The two labels that
// are real prose reuse keys this tree already ships for the Read Pico pack channel.
std::string packValueFor(const plus_ota::PackStatus& packs, const size_t done, const size_t total) {
  char percent[8];
  switch (packs.state) {
    case plus_ota::PackState::NotChecked:
      return "-";
    case plus_ota::PackState::InSync:
    case plus_ota::PackState::Done:
      return "OK";
    case plus_ota::PackState::Mismatch:
      return tr(STR_UPDATE);
    case plus_ota::PackState::Applying:
      if (total == 0) return "...";
      std::snprintf(percent, sizeof(percent), "%u%%", static_cast<unsigned>(done * 100 / total));
      return percent;
    case plus_ota::PackState::Failed:
      return tr(STR_ERROR_MSG);
  }
  return "-";
}

// One ASCII line saying *which* part of the pack set is off, so the user is not asked to
// trust a colour. `core -/-` means "not checked", which is different from "wrong".
std::string packDetailFor(const plus_ota::PackStatus& packs) {
  std::string out = "i18n ";
  out += packs.languagePackKnown ? (packs.languagePackStale ? "stale" : "ok") : "?";
  out += " | core ";
  out += packs.installedTier.empty() ? "?" : packs.installedTier;
  out += "/";
  out += packs.expectedTier.empty() ? "-" : packs.expectedTier;
  if (packs.packCount > 0) {
    out += " | ";
    out += std::to_string(packs.packCount);
    out += " packs";
  }
  return out;
}
}  // namespace

void PlusOtaActivity::onEnter() {
  Activity::onEnter();
  LOG_INF("OTA", "page: local=%s id=%s channel=%s configured=%d", plus_ota::currentVersion(), plus_ota::deviceId(),
          "partner", plus_ota::configured() ? 1 : 0);
  if (!plus_ota::configured()) setError("此构建未配置 CloudZao 产品标识");
  requestUpdate();
}

void PlusOtaActivity::onExit() {
  cancelRequested_ = true;
  const unsigned long deadline = millis() + 50000;
  while (worker_ != nullptr && millis() < deadline) {
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  if (worker_ != nullptr) {
    /* The worker may still be inside a socket or a flash write, and it holds
     * `this`: freeing the activity here is a use-after-free, deleting the task
     * corrupts the socket/flash, and releasing the radio deinitializes lwIP
     * under its socket. A reset is the only safe recovery; the boot slot has
     * not been switched, so an interrupted inactive-slot write is harmless. */
    LOG_ERR("OTA", "worker did not stop; restarting instead of freeing its owner");
    esp_restart();
  }
  NetworkStartup::releaseRadio();
  Activity::onExit();
}

void PlusOtaActivity::setError(const std::string& text) {
  error_ = text;
  state_ = State::Failed;
  LOG_ERR("OTA", "error: %s", text.c_str());
  requestUpdate();
}

void PlusOtaActivity::debugCheck() {
  channel_ = plus_ota::Channel::Test;
  startJob(Job::Check);
}
void PlusOtaActivity::debugSetChannel(const int channel) {
  channel_ = channel == 0 ? plus_ota::Channel::Stable : plus_ota::Channel::Test;
  requestUpdate();
}

void PlusOtaActivity::debugInstallUrl(const char* url) {
  startInstallUrl(url);
}

void PlusOtaActivity::startInstallUrl(const char* url) {
  plus_ota::Info info;
  info.ok = true;
  info.hasUpdate = true;
  info.url = url ? url : "";
  info.version = "direct";
  info.size = 0;
  startInstall(info);
}

void PlusOtaActivity::startInstall(const plus_ota::Info& info) {
  if (busy()) return;
  info_ = info;
  state_ = State::Downloading;
  progressBytes_.store(0);
  progressTotal_.store(info.size);
  startJob(Job::Install);
}

// Data packs: fetch this version's manifest, then write only what differs. Unlike the
// firmware check this needs no CloudZao identity -- packs are GitHub release assets.
void PlusOtaActivity::startPackSync() {
  if (busy()) return;
  packsError_.clear();
  progressBytes_.store(0);
  progressTotal_.store(0);
  startJob(Job::Packs);
}

// Silent connect to the last saved AP on the UI task (the worker must not touch
// the renderer). OTA needs the radio for the check and the download.
bool PlusOtaActivity::ensureWifi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  HalPowerManager::Lock powerLock(/*quiet=*/true);
  WIFI_STORE.loadFromFile();
  const auto credential = WIFI_STORE.findCredential(WIFI_STORE.getLastConnectedSsid());
  if (!credential.has_value()) {
    LOG_INF("OTA", "no saved network to connect silently");
    return false;
  }
  LOG_INF("OTA", "connecting saved network %.32s", credential->ssid.c_str());
  NetworkStartup::prepare(renderer);
  if (!NetworkStartup::setMode(renderer, WIFI_STA)) return false;
  WiFi.begin(credential->ssid.c_str(), credential->password.c_str());
  const uint32_t deadline = millis() + 15000;
  while (WiFi.status() != WL_CONNECTED && static_cast<int32_t>(deadline - millis()) > 0) {
    delay(100);
  }
  const bool connected = WiFi.status() == WL_CONNECTED;
  LOG_INF("OTA", "saved network connect %s", connected ? "ok" : "failed");
  if (!connected) NetworkStartup::releaseRadio();
  return connected;
}

void PlusOtaActivity::startJob(const Job job) {
  if (worker_ != nullptr) return;
  if (!plus_ota::configured() && job == Job::Check) {
    setError("此构建未配置 CloudZao 产品标识");
    return;
  }
  if (!ensureWifi()) {
    setError("需要 Wi-Fi 连接（请先在设置里加入网络）");
    return;
  }
  job_ = job;
  cancelRequested_ = false;
  workerDone_.store(false);
  stage_.store(job == Job::Check ? 0 : job == Job::Packs ? 3 : 1);
  if (job == Job::Check) state_ = State::Checking;
  // Internal stack on purpose: the install step erases/writes internal flash,
  // and a PSRAM stack trips esp_task_stack_is_sane_cache_disabled() during the
  // cache-off window (measured: assert right after "downloaded …"). TLS already
  // allocates from PSRAM via the wolfSSL allocator, so 16 KiB internal is enough.
  constexpr uint32_t kWorkerStackBytes = 16 * 1024;
  workerStackInPsram_ = false;
  const BaseType_t ok = xTaskCreatePinnedToCore(workerTrampoline, "plusOta", kWorkerStackBytes,
                                                this, tskIDLE_PRIORITY, &worker_, 0);
  if (ok != pdPASS) {
    worker_ = nullptr;
    job_ = Job::None;
    setError("cannot start the OTA task");
    return;
  }
  LOG_INF("OTA", "worker up (internal stack; flash writes need it)");
  requestUpdate();
}

void PlusOtaActivity::workerTrampoline(void* param) {
  auto* self = static_cast<PlusOtaActivity*>(param);
  {
    background_work::Guard guard;  // no light/deep sleep while writing flash
    self->runWorker();
  }
  self->workerDone_.store(true);
  for (;;) vTaskDelay(pdMS_TO_TICKS(1000));  // reaped by the UI task
}

void PlusOtaActivity::runWorker() {
  if (job_ == Job::Check) {
    info_ = plus_ota::check(channel_);
    stage_.store(0);
    return;
  }
  if (job_ == Job::Packs) {
    // This task has an internal stack on purpose (see startJob), which is what the pack
    // writer requires: it erases the data partition, and that would remove a PSRAM-stack
    // caller's own stack mid-image.
    std::string error;
    if (!plus_ota::installPacks(packProgress, this, &cancelRequested_, error)) packsError_ = error;
    return;
  }
  // Install: download first (informational), then flash.
  stage_.store(1);
  std::string error;
  const bool down = plus_ota::download(info_, kTempPath, otaProgress, this, &cancelRequested_, error);
  if (!down) {
    info_.ok = false;
    info_.error = error;
    return;
  }
  stage_.store(2);
  if (!plus_ota::install(kTempPath, error)) {
    info_.ok = false;
    info_.error = error;
    return;
  }
  info_.ok = true;
}

void PlusOtaActivity::pollWorker() {
  if (worker_ == nullptr || !workerDone_.load()) return;
  const Job finished = job_;
  reapWorker();
  job_ = Job::None;
  if (finished == Job::Packs) {
    packs_ = plus_ota::packStatus();
    packsDirty_ = false;
    if (packs_.state == plus_ota::PackState::Done) {
      // The language pack and the core face are read once at boot, so a restart is what
      // makes the new bytes take effect -- same handshake as a firmware install.
      state_ = State::Done;
      rebootPending_ = true;
      rebootForPacks_ = true;
      rebootAt_ = millis() + 1500;
    } else if (!packsError_.empty() && packsError_ != "cancelled") {
      // The pack row carries the reason; the firmware state line stays as it was so the
      // user can still check/install the app from the same page.
      state_ = State::Failed;
      error_ = packsError_;
    } else {
      state_ = State::Idle;
      error_.clear();
    }
    requestUpdate();
    return;
  }
  if (state_ == State::Failed) return;
  if (finished != Job::Install) {
    if (!info_.ok) {
      setError(info_.error.empty() ? "cannot check for updates" : info_.error);
    } else if (!info_.hasUpdate) {
      state_ = State::Idle;
      error_ = "已是最新版本";
    } else {
      state_ = State::Available;
    }
  } else {
    if (!info_.ok) {
      setError(info_.error.empty() ? "update failed" : info_.error);
    } else {
      state_ = State::Done;
      rebootPending_ = true;
      rebootForPacks_ = false;
      rebootAt_ = millis() + 1500;
    }
  }
  requestUpdate();
}

void PlusOtaActivity::reapWorker() {
  if (worker_ == nullptr) return;
  if (workerStackInPsram_) {
    vTaskDeleteWithCaps(worker_);
  } else {
    vTaskDelete(worker_);
  }
  worker_ = nullptr;
  workerStackInPsram_ = false;
}

void PlusOtaActivity::onPrimary() {
  switch (state_) {
    case State::Available:
      startInstall(info_);
      break;
    case State::Failed:
    case State::Idle:
      startJob(Job::Check);
      break;
    case State::Done:
      esp_restart();
      break;
    default:
      break;
  }
}

void PlusOtaActivity::onSecondary() {
  if (busy()) {
    cancelRequested_ = true;
    return;
  }
  finish();
}

void PlusOtaActivity::debugConfirm() { onPrimary(); }
void PlusOtaActivity::debugCancel() { onSecondary(); }

void PlusOtaActivity::loop() {
  pollWorker();
  if (rebootPending_ && millis() >= rebootAt_) {
    LOG_INF("OTA", "rebooting into the new slot");
    esp_restart();
  }
  // The pack verdict reads internal flash (language pack header, core carrier), so it is
  // taken here on the UI task: a pushed activity's onEnter() can run on the render task,
  // whose stack is in PSRAM, and a refused read there must not be turned into a verdict.
  if (packsDirty_) {
    const auto before = packs_.state;
    packs_ = plus_ota::inspectPacks();
    packsDirty_ = false;
    if (packs_.state != before) requestUpdate();
  }
  int x = 0, y = 0;
  if (mappedInput.wasScreenTapped(x, y)) {
    if (hit(primaryRect_, x, y)) {
      onPrimary();
      return;
    }
    if (hit(secondaryRect_, x, y)) {
      onSecondary();
      return;
    }
    // The whole pack card is the target: the capsule is small and this is the only way to
    // repair a stale data partition without a computer.
    if (!busy() && hit(packsRect_, x, y)) {
      startPackSync();
      return;
    }
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (busy()) {
      cancelRequested_ = true;
      return;
    }
    finish();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    onPrimary();
  }
}

void PlusOtaActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  const int h = renderer.getScreenHeight();
  renderer.clearScreen();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, w, metrics.headerHeight}, "系统更新");

  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int x = safe.x;
  const int cardW = safe.width;
  const int line10 = renderer.getLineHeight(UI_10_FONT_ID);
  const int line12 = renderer.getLineHeight(UI_12_FONT_ID);
  const int pad = 20;
  const int rowH = line10 + 16;

  int y = metrics.topPadding + metrics.headerHeight + 20;

  // One information card: label on the left, value right-aligned on the same
  // baseline so long model names cannot push the label around.
  const int rows = 4;
  const int cardH = pad * 2 + rows * rowH;
  renderer.drawRoundedRect(x, y, cardW, cardH, 2, 16, true);
  int rowY = y + pad;
  auto infoRow = [&](const char* label, const char* value) {
    renderer.drawText(UI_10_FONT_ID, x + pad, rowY, label);
    // A long model string must wrap its column with an ellipsis instead of
    // running through the card border (Metalio E-Ink4 Plus · esp32s31 did).
    const int valueMax = std::max(40, cardW - pad * 2 - 130);
    const std::string shown = renderer.truncatedText(UI_10_FONT_ID, value, valueMax);
    const int valueW = renderer.getTextWidth(UI_10_FONT_ID, shown.c_str());
    renderer.drawText(UI_10_FONT_ID, x + cardW - pad - valueW, rowY, shown.c_str(), true);
    rowY += rowH;
  };
  infoRow("当前版本", plus_ota::currentVersion());
  infoRow("固件名称", plus_ota::appName());
  char model[96];
  std::snprintf(model, sizeof(model), "%s · %s", plus_ota::boardName(), plus_ota::chipName());
  infoRow("设备型号", model);
  infoRow("设备 ID", plus_ota::deviceId());
  y += cardH + 18;

  // Data packs. This card exists because CloudZao publishes one app image and no data
  // partition: after a market update the language pack and the reading core are the
  // previous build's, which reads as English fallback and tofu with no explanation on
  // screen. Its state is taken from the device (language pack key set + core tier), not
  // from the network, so it is already right on the first frame after a market update.
  {
    const plus_ota::PackStatus packs = packs_;
    const int pillH = 44;
    const int packH = pad * 2 + pillH + 6 + line10;
    renderer.drawRoundedRect(x, y, cardW, packH, 2, 16, true);
    const int innerY = y + pad;
    renderer.drawText(UI_12_FONT_ID, x + pad, innerY + (pillH - line12) / 2, tr(STR_UPDATE_PACKS));
    std::string detail = packDetailFor(packs);
    if (packs.state == plus_ota::PackState::Applying && progressTotal_.load() > 0) {
      detail += " | ";
      detail += std::to_string(progressBytes_.load() / 1024);
      detail += "/";
      detail += std::to_string(progressTotal_.load() / 1024);
      detail += " KB";
    } else if (!packs.error.empty() && packs.state == plus_ota::PackState::Failed) {
      detail += " | ";
      detail += packs.error;
    }
    renderer.drawText(UI_10_FONT_ID, x + pad, innerY + pillH, detail.c_str());

    // The action sits on the card's right edge; the card as a whole is the hit target.
    // Filled when it can run, outlined while a job owns the network/flash.
    const std::string value = packValueFor(packs, progressBytes_.load(), progressTotal_.load());
    const bool actionable = !busy() && packs.state != plus_ota::PackState::Applying;
    const int valueW = renderer.getTextWidth(UI_10_FONT_ID, value.c_str());
    const int chipW = std::max(96, valueW + 32);
    const int chipH = 40;
    const int chipX = x + cardW - pad - chipW;
    const int chipY = innerY + (pillH - chipH) / 2;
    if (actionable) {
      renderer.fillRoundedRect(chipX, chipY, chipW, chipH, chipH / 2, Color::Black);
    } else {
      renderer.drawRoundedRect(chipX, chipY, chipW, chipH, 2, chipH / 2, true);
    }
    renderer.drawText(UI_10_FONT_ID, chipX + (chipW - valueW) / 2, chipY + (chipH - line10) / 2, value.c_str(),
                      actionable, actionable ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    packsRect_ = Rect{x, y, cardW, packH};
    y += packH + 18;
  }

  char buf[192];
  switch (state_) {
    case State::Checking:
      renderer.drawText(UI_12_FONT_ID, x + 4, y, "正在检查更新…");
      break;
    case State::Available:
      std::snprintf(buf, sizeof(buf), "发现新版本  %s  (%u KB)", info_.version.c_str(),
                    static_cast<unsigned>(info_.size / 1024));
      renderer.drawText(UI_12_FONT_ID, x + 4, y, buf, true, EpdFontFamily::BOLD);
      y += line12 + 8;
      if (!info_.versionStatus.empty()) {
        std::snprintf(buf, sizeof(buf), "版本状态  %s", info_.versionStatus.c_str());
        renderer.drawText(UI_10_FONT_ID, x + 4, y, buf);
      }
      break;
    case State::Downloading: {
      const size_t done = progressBytes_.load();
      const size_t total = progressTotal_.load();
      std::snprintf(buf, sizeof(buf), "正在下载  %u / %u KB", static_cast<unsigned>(done / 1024),
                    static_cast<unsigned>(total / 1024));
      renderer.drawText(UI_12_FONT_ID, x + 4, y, buf);
      y += line12 + 10;
      const int barW = cardW - 8;
      renderer.drawRoundedRect(x + 4, y, barW, 16, 2, 8, true);
      if (total > 0) {
        const int fill = static_cast<int>(static_cast<uint64_t>(barW - 4) * done / total);
        if (fill > 0) {
          renderer.fillRoundedRect(x + 6, y + 2, std::max(4, fill), 12, 6, Color::Black);
        }
      }
      break;
    }
    case State::Installing:
      renderer.drawText(UI_12_FONT_ID, x + 4, y, "正在写入新版本…");
      break;
    case State::Done:
      renderer.drawText(UI_12_FONT_ID, x + 4, y, rebootForPacks_ ? "数据包已写入，正在重启…" : "更新已写入，正在重启…",
                        true, EpdFontFamily::BOLD);
      break;
    case State::Failed:
      renderer.drawText(UI_12_FONT_ID, x + 4, y, "更新失败", true, EpdFontFamily::BOLD);
      y += line12 + 8;
      renderer.drawText(UI_10_FONT_ID, x + 4, y, error_.c_str());
      break;
    case State::Idle:
      renderer.drawText(UI_12_FONT_ID, x + 4, y,
                        error_.empty() ? "点击下方按钮检查更新" : error_.c_str(),
                        error_.empty() ? false : true,
                        error_.empty() ? EpdFontFamily::REGULAR : EpdFontFamily::BOLD);
      break;
  }

  // Two capsules, equal size: primary filled, secondary outlined. Both use the
  // same radius so the pair reads as one control row.
  const int btnH = 56;
  const int gap = 16;
  const int btnW = (safe.width - gap) / 2;
  const int btnY = h - metrics.buttonHintsHeight - btnH - 24;
  const char* primary = state_ == State::Available ? "安装更新"
                       : state_ == State::Done    ? "立即重启"
                                                  : "检查更新";
  if (state_ == State::Checking || state_ == State::Downloading || state_ == State::Installing) primary = "请稍候";
  primaryRect_ = Rect{safe.x, btnY, btnW, btnH};
  secondaryRect_ = Rect{safe.x + btnW + gap, btnY, btnW, btnH};
  renderer.fillRoundedRect(primaryRect_.x, primaryRect_.y, primaryRect_.width, primaryRect_.height, btnH / 2,
                           Color::Black);
  const int primaryW = renderer.getTextWidth(UI_12_FONT_ID, primary, EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, primaryRect_.x + (btnW - primaryW) / 2,
                    primaryRect_.y + (btnH - line12) / 2, primary, false, EpdFontFamily::BOLD);
  renderer.drawRoundedRect(secondaryRect_.x, secondaryRect_.y, secondaryRect_.width, secondaryRect_.height, 2,
                           btnH / 2, true);
  const char* secondary = busy() ? "取消" : "返回";
  const int secondaryW = renderer.getTextWidth(UI_12_FONT_ID, secondary);
  renderer.drawText(UI_12_FONT_ID, secondaryRect_.x + (btnW - secondaryW) / 2,
                    secondaryRect_.y + (btnH - line12) / 2, secondary, true);
  // Like every activity, this one owns its push; without it the page only
  // appeared when some later frame happened to flush the framebuffer.
  renderer.displayBuffer();
}
