#include "plus_resources_activity.h"

#include <Arduino.h>
#include <HalPowerManager.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#include "BackgroundWork.h"
#include "activities/network/WifiSelectionActivity.h"
#include "FontCacheManager.h"
#include "LibraryBuilder.h"
#include "Logging.h"
#include "NetworkStartup.h"
#include "SdCardFontSystem.h"
#include "WifiCredentialStore.h"
#include "components/StatusCards.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/QrUtils.h"

namespace fui = freeink::ui;

namespace {
constexpr uint32_t kConnectTimeoutMs = 15000;
constexpr uint32_t kWorkerWaitMs = 50000;

bool hit(const Rect& r, const int x, const int y) {
  return r.width > 0 && x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

const char* itemTypeText(const plus_resources::Type type) {
  switch (type) {
    case plus_resources::Type::Book:
      return tr(STR_BOOK);
    case plus_resources::Type::Badge:
      return tr(STR_RESOURCE_BADGE);
    case plus_resources::Type::Font:
      return tr(STR_FONT);
    default:
      return "";
  }
}
}  // namespace

void PlusResourcesActivity::onEnter() {
  UiListActivity::onEnter();
  app.on(ACTION_USER, &PlusResourcesActivity::onCancel, this);
  rows_dirty_ = true;
  state_ = State::List;
  requestUpdate();
  LOG_INF("RES", "page: key=%d source=%s device=%s version=%s", plus_resources::configured() ? 1 : 0,
          plus_resources::keySource(), plus_resources::deviceId(), plus_resources::currentVersion());
}

void PlusResourcesActivity::onExit() {
  if (worker_ != nullptr) {
    cancel_requested_ = true;
    const uint32_t deadline = millis() + kWorkerWaitMs;
    while (worker_ != nullptr && !worker_done_.load(std::memory_order_acquire) &&
           static_cast<int32_t>(deadline - millis()) > 0) {
      vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (worker_ != nullptr && !worker_done_.load(std::memory_order_acquire)) {
      // The worker holds `this` and can be inside TLS or an SD write. Deleting
      // it here would corrupt the heap; a reset is the safe recovery.
      LOG_ERR("RES", "worker did not stop; restarting instead of freeing its owner");
      esp_restart();
    }
    if (worker_ != nullptr) reapWorker();
  }
  releaseOwnedRadio();
  UiListActivity::onExit();
}

int PlusResourcesActivity::listCount() const { return 2 + static_cast<int>(items_.size()); }

const char* PlusResourcesActivity::headerTitle() const { return tr(STR_DEVICE_RESOURCES); }

void PlusResourcesActivity::drawFooter() {
  if (bind_guide_) return;
  if (state_ == State::Binding || state_ == State::Fetching || state_ == State::Downloading) {
    const auto labels = mappedInput.mapLabels(tr(STR_CANCEL), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    return;
  }
  if (state_ == State::Error) return;  // drawErrorCard() owns the error footer.
  UiListActivity::drawFooter();
}

void PlusResourcesActivity::rebuildRows() {
  constexpr int kActionRows = 2;
  row_labels_.clear();
  row_subtitles_.clear();
  row_values_.clear();
  row_items_.clear();
  row_labels_.reserve(kActionRows + items_.size());
  row_subtitles_.reserve(kActionRows + items_.size());
  row_values_.reserve(kActionRows + items_.size());
  row_items_.reserve(kActionRows + items_.size());

  row_labels_.push_back(bound_ ? tr(STR_DEVICE_BOUND) : tr(STR_BIND_DEVICE));
  if (bound_) {
    row_subtitles_.push_back(tr(STR_CONNECTED));
    row_values_.push_back(tr(STR_DONE));
  } else if (!activation_code_.empty()) {
    row_subtitles_.push_back(tr(STR_ACTIVATION_CODE));
    row_values_.push_back(activation_code_);
  } else {
    row_subtitles_.push_back(bind_message_.empty()
                                 ? (plus_resources::configured() ? tr(STR_BIND_HINT) : tr(STR_RESOURCE_KEY_MISSING))
                                 : bind_message_);
    row_values_.push_back("-");
  }

  row_labels_.push_back(tr(STR_FETCH));
  if (!fetched_) {
    row_subtitles_.push_back(tr(STR_DEVICE_RESOURCES));
  } else if (items_.empty()) {
    row_subtitles_.push_back(tr(STR_NO_RESOURCES));
  } else {
    row_subtitles_.push_back(std::to_string(items_.size()));
  }
  row_values_.push_back(tr(STR_FETCH));

  for (size_t i = 0; i < items_.size(); ++i) {
    const auto& item = items_[i];
    row_labels_.push_back(item.display_name.empty() ? item.name.c_str() : item.display_name.c_str());
    std::string sub = itemTypeText(item.type);
    if (item.file_size != 0) {
      sub += " · ";
      sub += plus_resources::formatBytes(item.file_size);
    }
    row_subtitles_.push_back(std::move(sub));
    if (!item.supported || item.state == plus_resources::ItemState::Unsupported) {
      row_values_.push_back(tr(STR_UNSUPPORTED_RESOURCE));
    } else if (item.state == plus_resources::ItemState::SavedNotAcknowledged) {
      row_values_.push_back(tr(STR_RESOURCE_ACK_FAILED));
    } else {
      row_values_.push_back(tr(STR_DOWNLOAD));
    }
  }

  for (size_t i = 0; i < row_labels_.size(); ++i) {
    fui::ListItem item;
    item.label = row_labels_[i].c_str();
    item.subtitle = row_subtitles_[i].c_str();
    item.value = row_values_[i].c_str();
    item.actionValue = static_cast<int16_t>(i);
    row_items_.push_back(item);
  }
  rows_dirty_ = false;
}

void PlusResourcesActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));
  if (state_ != State::List) {
    if (mappedInput.hasTouch() &&
        (state_ == State::Binding || state_ == State::Fetching || state_ == State::Downloading)) {
      fui::FooterAction action[1] = {{tr(STR_CANCEL), ACTION_USER}};
      screen.footer(action, 1);
    }
    return;
  }
  if (rows_dirty_) rebuildRows();
  if (row_items_.empty()) {
    screen.centeredText(tr(STR_NO_RESOURCES), screen.theme().bodyText);
    return;
  }
  fui::ListProps props;
  props.items = row_items_.data();
  props.count = static_cast<uint16_t>(row_items_.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  syncListViewport(screen, props);
  screen.list(props);
}

void PlusResourcesActivity::activateIndex(const int index) {
  if (state_ != State::List) return;
  app.clearTapFlash();
  if (index == 0) {
    startBind();
    return;
  }
  if (index == 1) {
    startFetch();
    return;
  }
  const int item_index = index - 2;
  if (item_index < 0 || item_index >= static_cast<int>(items_.size())) return;
  if (!items_[item_index].supported || items_[item_index].state == plus_resources::ItemState::Unsupported) {
    setError(tr(STR_UNSUPPORTED_RESOURCE));
    return;
  }
  startDownload(item_index);
}

void PlusResourcesActivity::startBind() {
  if (busy()) return;
  if (!plus_resources::configured()) {
    setError(tr(STR_RESOURCE_KEY_MISSING));
    return;
  }
  queueJob(PendingAction::Bind, -1);
}

void PlusResourcesActivity::startFetch() {
  if (busy()) return;
  if (!plus_resources::configured()) {
    setError(tr(STR_RESOURCE_KEY_MISSING));
    return;
  }
  queueJob(PendingAction::Fetch, -1);
}

void PlusResourcesActivity::startDownload(const int item_index) {
  if (busy()) return;
  if (item_index < 0 || item_index >= static_cast<int>(items_.size())) return;
  if (!items_[item_index].supported || items_[item_index].state == plus_resources::ItemState::Unsupported) {
    setError(tr(STR_UNSUPPORTED_RESOURCE));
    return;
  }
  queueJob(PendingAction::Download, item_index);
}

void PlusResourcesActivity::queueJob(const PendingAction action, const int item_index) {
  pending_action_ = action;
  pending_index_ = item_index;
  ensureWifi();
}

void PlusResourcesActivity::ensureWifi() {
  // Wi-Fi is required before the worker starts. Keep the time-sync pause for
  // the whole session, then try the last saved AP silently. If that is not
  // possible, hand the user the normal Wi-Fi picker instead of failing with a
  // generic error: the resource action stays queued until the sheet returns.
  if (!time_sync_suspended_) {
    NetworkStartup::suspendTimeSync();
    time_sync_suspended_ = true;
  }
  if (static_cast<int>(WiFi.getMode()) != static_cast<int>(WIFI_MODE_NULL) && WiFi.status() == WL_CONNECTED) {
    onWifiSelectionComplete(true);
    return;
  }

  bool connectedSilently = false;
  {
    HalPowerManager::Lock power_lock(/*quiet=*/true);
    WIFI_STORE.loadFromFile();
    const auto credential = WIFI_STORE.findCredential(WIFI_STORE.getLastConnectedSsid());
    if (credential.has_value()) {
      LOG_INF("RES", "connecting saved network %.32s", credential->ssid.c_str());
      NetworkStartup::prepare(renderer);
      if (NetworkStartup::setMode(renderer, WIFI_STA)) {
        WiFi.begin(credential->ssid.c_str(), credential->password.c_str());
        const uint32_t deadline = millis() + kConnectTimeoutMs;
        while (WiFi.status() != WL_CONNECTED && static_cast<int32_t>(deadline - millis()) > 0) {
          delay(100);
        }
        connectedSilently = WiFi.status() == WL_CONNECTED;
        LOG_INF("RES", "saved network connect %s", connectedSilently ? "ok" : "failed");
      }
      if (!connectedSilently) NetworkStartup::releaseRadio();
    } else {
      LOG_INF("RES", "no saved network; opening the Wi-Fi picker");
    }
  }
  if (connectedSilently) {
    wifi_owned_ = true;
    onWifiSelectionComplete(true);
    return;
  }

  wifi_owned_ = true;
  if (!startActivityForResultWith<WifiSelectionActivity>(
          [this](const ActivityResult& result) { onWifiSelectionComplete(!result.isCancelled); })) {
    wifi_owned_ = false;
    pending_action_ = PendingAction::None;
    pending_index_ = -1;
    setError(tr(STR_FONT_EXTRAS_NEED_WIFI));
  }
}

void PlusResourcesActivity::onWifiSelectionComplete(const bool success) {
  if (!success) {
    pending_action_ = PendingAction::None;
    pending_index_ = -1;
    setError(tr(STR_FONT_EXTRAS_NEED_WIFI));
    return;
  }
  const PendingAction action = pending_action_;
  const int item_index = pending_index_;
  pending_action_ = PendingAction::None;
  pending_index_ = -1;
  if (action == PendingAction::Bind) {
    beginBindJob();
  } else if (action == PendingAction::Fetch) {
    beginFetchJob();
  } else if (action == PendingAction::Download) {
    beginDownloadJob(item_index);
  }
}

void PlusResourcesActivity::beginBindJob() {
  if (busy()) return;
  state_ = State::Binding;
  job_ = Job::Bind;
  job_index_ = -1;
  retry_job_ = Job::None;
  retry_index_ = -1;
  cancel_requested_ = false;
  worker_done_.store(false, std::memory_order_relaxed);
  progress_bytes_.store(0);
  progress_total_.store(0);
  stage_.store(1);
  job_started_ms_ = millis();
  last_paint_ms_ = job_started_ms_;
  requestUpdateAndWait();
  if (!startWorker(Job::Bind, -1)) setError(tr(STR_MEMORY_ERROR));
}

void PlusResourcesActivity::beginFetchJob() {
  if (busy()) return;
  state_ = State::Fetching;
  job_ = Job::Fetch;
  job_index_ = -1;
  retry_job_ = Job::None;
  retry_index_ = -1;
  cancel_requested_ = false;
  worker_done_.store(false, std::memory_order_relaxed);
  progress_bytes_.store(0);
  progress_total_.store(0);
  stage_.store(1);
  job_started_ms_ = millis();
  last_paint_ms_ = job_started_ms_;
  requestUpdateAndWait();
  if (!startWorker(Job::Fetch, -1)) setError(tr(STR_MEMORY_ERROR));
}

void PlusResourcesActivity::beginDownloadJob(const int item_index) {
  if (busy()) return;
  if (item_index < 0 || item_index >= static_cast<int>(items_.size())) return;
  job_item_ = items_[item_index];
  download_title_ = job_item_.display_name.empty() ? std::string(job_item_.name.c_str()) : std::string(job_item_.display_name.c_str());
  state_ = State::Downloading;
  job_ = Job::Download;
  job_index_ = item_index;
  retry_job_ = Job::None;
  retry_index_ = -1;
  cancel_requested_ = false;
  worker_done_.store(false, std::memory_order_relaxed);
  progress_bytes_.store(0);
  progress_total_.store(static_cast<size_t>(job_item_.file_size));
  stage_.store(1);
  job_started_ms_ = millis();
  last_paint_ms_ = job_started_ms_;
  requestUpdateAndWait();
  if (!startWorker(Job::Download, item_index)) setError(tr(STR_MEMORY_ERROR));
}

void PlusResourcesActivity::scheduleProbe() {
  if (probe_deadline_ms_ == 0 || !bind_guide_) {
    probe_deadline_ms_ = millis() + 120000;
    probe_attempts_ = 0;
  }
  next_probe_ms_ = millis() + 4000;
}

void PlusResourcesActivity::startProbe() {
  if (worker_ != nullptr || job_ != Job::None) return;
  if (probe_attempts_ >= 30 || static_cast<int32_t>(millis() - probe_deadline_ms_) >= 0) return;
  ++probe_attempts_;
  job_ = Job::Probe;
  job_index_ = -1;
  cancel_requested_ = false;
  worker_done_.store(false, std::memory_order_relaxed);
  stage_.store(1);
  job_started_ms_ = millis();
  if (!startWorker(Job::Probe, -1)) setError(tr(STR_MEMORY_ERROR));
}

bool PlusResourcesActivity::startWorker(const Job job, const int item_index) {
  (void)item_index;
  if (worker_ != nullptr) return false;
  NetworkStartup::prepare(renderer);
  {
    const RenderLock lock;
    if (auto* font_cache = renderer.getFontCacheManager()) {
      font_cache->clearCache();
      font_cache->releaseSdFontCaches();
    }
    std::vector<fui::ListItem>().swap(row_items_);
    std::vector<std::string>().swap(row_labels_);
    std::vector<std::string>().swap(row_subtitles_);
    std::vector<std::string>().swap(row_values_);
    rows_dirty_ = true;
  }
  job_ = job;
  worker_done_.store(false, std::memory_order_relaxed);
  constexpr uint32_t kPsramStackBytes = 24 * 1024;
  constexpr uint32_t kInternalStackBytes = 12 * 1024;
  BaseType_t ok = pdFAIL;
#if defined(BOARD_HAS_PSRAM)
  ok = xTaskCreatePinnedToCoreWithCaps(workerTrampoline, "plusRes", kPsramStackBytes / sizeof(StackType_t), this,
                                       tskIDLE_PRIORITY, &worker_, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  worker_stack_in_psram_ = ok == pdPASS;
  if (ok != pdPASS) LOG_ERR("RES", "PSRAM worker stack refused (%d); using internal RAM", static_cast<int>(ok));
#endif
  if (ok != pdPASS) {
    worker_stack_in_psram_ = false;
    ok = xTaskCreatePinnedToCore(workerTrampoline, "plusRes", kInternalStackBytes / sizeof(StackType_t), this,
                                 tskIDLE_PRIORITY, &worker_, 0);
  }
  if (ok != pdPASS) {
    worker_ = nullptr;
    job_ = Job::None;
    return false;
  }
  LOG_INF("RES", "worker up: stack in %s, free=%u largest=%u", worker_stack_in_psram_ ? "PSRAM" : "INTERNAL RAM",
          static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getMaxAllocHeap()));
  return true;
}

void PlusResourcesActivity::workerTrampoline(void* param) {
  auto* self = static_cast<PlusResourcesActivity*>(param);
  {
    background_work::Guard guard;
    self->runWorker();
  }
  self->worker_done_.store(true, std::memory_order_release);
  vTaskSuspend(nullptr);
}

void PlusResourcesActivity::progressThunk(const size_t done, const size_t total, void* ctx) {
  auto* self = static_cast<PlusResourcesActivity*>(ctx);
  self->progress_bytes_.store(done);
  self->progress_total_.store(total);
  if (done > 0) self->stage_.store(2, std::memory_order_relaxed);
}

void PlusResourcesActivity::runWorker() {
  vTaskDelay(pdMS_TO_TICKS(1000));
  HalPowerManager::Lock power_lock(/*quiet=*/true);
  stage_.store(1);
  if (job_ == Job::Bind) {
    bind_result_ = plus_resources::bindDevice();
  } else if (job_ == Job::Fetch || job_ == Job::Probe) {
    fetch_result_ = plus_resources::fetchResources();
  } else if (job_ == Job::Download) {
    transfer_result_ = plus_resources::downloadAndAck(job_item_, &PlusResourcesActivity::progressThunk, this,
                                                       &cancel_requested_);
  }
  stage_.store(3);
}

void PlusResourcesActivity::reapWorker() {
  if (worker_ == nullptr) return;
  if (worker_stack_in_psram_) {
    vTaskDeleteWithCaps(worker_);
  } else {
    vTaskDelete(worker_);
  }
  worker_ = nullptr;
  worker_stack_in_psram_ = false;
}

void PlusResourcesActivity::releaseOwnedRadio() {
  if (wifi_owned_) {
    NetworkStartup::releaseRadio();
    wifi_owned_ = false;
  }
  if (time_sync_suspended_) {
    NetworkStartup::resumeTimeSync();
    time_sync_suspended_ = false;
  }
}

void PlusResourcesActivity::pollWorker() {
  if (worker_ == nullptr || !worker_done_.load(std::memory_order_acquire)) return;
  reapWorker();
  // Keep the STA link while the binding guide is open; the probe loop would
  // otherwise pay a full reconnect for every check. onExit() releases it.
  const Job finished = job_;
  job_ = Job::None;
  job_index_ = -1;
  stage_.store(0);
  const bool cancelled = cancel_requested_;
  cancel_requested_ = false;
  if (cancelled) {
    state_ = State::List;
    rows_dirty_ = true;
    requestUpdate(true);
    return;
  }
  if (finished == Job::Bind) {
    if (!bind_result_.ok) {
      setError(bind_result_.error.empty() ? tr(STR_ERROR_GENERAL_FAILURE) : bind_result_.error, Job::Bind);
      return;
    }
    activation_code_ = bind_result_.code;
    bind_message_.clear();
    bind_url_ = bind_result_.bind_url;
    bound_ = false;
    bind_guide_ = true;
    state_ = State::List;
    rows_dirty_ = true;
    scheduleProbe();
    requestUpdate(true);
    return;
  }
  if (finished == Job::Fetch || finished == Job::Probe) {
    if (!fetch_result_.ok) {
      if (fetch_result_.business_code == 500) {
        // A normal "not bound yet" answer from the resource service, not a
        // transport error. Keep the guide open and let the user finish in the
        // mini-program; the automatic probe retries shortly.
        bound_ = false;
        bind_guide_ = true;
        bind_message_ = tr(STR_NOT_BOUND);
        state_ = State::List;
        rows_dirty_ = true;
        scheduleProbe();
        requestUpdate(true);
        return;
      }
      setError(fetch_result_.error.empty() ? tr(STR_ERROR_GENERAL_FAILURE) : fetch_result_.error,
               finished == Job::Probe ? Job::Probe : Job::Fetch);
      return;
    }
    bound_ = true;
    bind_guide_ = false;
    activation_code_.clear();
    bind_url_.clear();
    bind_message_.clear();
    items_ = std::move(fetch_result_.items);
    fetched_ = true;
    state_ = State::List;
    rows_dirty_ = true;
    requestUpdate(true);
    return;
  }
  if (finished == Job::Download) {
    const int index = job_index_;
    if (!transfer_result_.ok) {
      if (transfer_result_.unsupported) {
        if (index >= 0 && index < static_cast<int>(items_.size())) {
          items_[index].state = plus_resources::ItemState::Unsupported;
        }
        state_ = State::List;
        rows_dirty_ = true;
        requestUpdate(true);
      } else {
        setError(transfer_result_.error.empty() ? tr(STR_DOWNLOAD_FAILED) : transfer_result_.error, Job::Download,
                 index);
      }
      return;
    }
    if (index >= 0 && index < static_cast<int>(items_.size())) {
      if (!transfer_result_.acked) {
        items_[index].state = plus_resources::ItemState::SavedNotAcknowledged;
      } else {
        if (items_[index].type == plus_resources::Type::Book) {
          library::markLibraryIndexDirty();
        } else if (items_[index].type == plus_resources::Type::Font) {
          sdFontSystem.markRegistryDirty();
          sdFontSystem.refreshIfDirty();
        }
        items_.erase(items_.begin() + index);
      }
    }
    state_ = State::List;
    rows_dirty_ = true;
    requestUpdate(true);
  }
}

void PlusResourcesActivity::setError(std::string message, const Job retry_job, const int retry_index) {
  {
    RenderLock lock(*this);
    error_message_ = std::move(message);
    retry_job_ = retry_job;
    retry_index_ = retry_index;
    state_ = State::Error;
    job_ = Job::None;
  }
  LOG_ERR("RES", "error: %s", error_message_.c_str());
  requestUpdate(true);
}

void PlusResourcesActivity::retryLastJob() {
  const Job retry = retry_job_;
  const int index = retry_index_;
  retry_job_ = Job::None;
  retry_index_ = -1;
  if (retry == Job::Bind) {
    startBind();
  } else if (retry == Job::Fetch) {
    startFetch();
  } else if (retry == Job::Download) {
    startDownload(index);
  }
}

void PlusResourcesActivity::onCancel(const fui::ActionEvent&, void* user) {
  auto* self = static_cast<PlusResourcesActivity*>(user);
  if (self->state_ != State::Binding && self->state_ != State::Fetching && self->state_ != State::Downloading) return;
  if (self->cancel_requested_) return;
  self->cancel_requested_ = true;
  self->requestUpdate(true);
}

void PlusResourcesActivity::pollCancelInput() {
  mappedInput.update();
  int tap_x = 0;
  int tap_y = 0;
  if (mappedInput.wasScreenTapped(tap_x, tap_y) && hit(wait_cancel_rect_, tap_x, tap_y) && !cancel_requested_) {
    cancel_requested_ = true;
    requestUpdate(true);
  }
  if ((mappedInput.wasReleased(MappedInputManager::Button::Back) || mappedInput.wasHomeGesture()) &&
      !cancel_requested_) {
    cancel_requested_ = true;
    requestUpdate(true);
  }
  UiAppHost::routeTouch(mappedInput);
  if (app.invalidated()) requestUpdate();
}

void PlusResourcesActivity::drawWait() {
  const uint32_t elapsed = millis() - job_started_ms_;
  const size_t done = progress_bytes_.load();
  const size_t total = progress_total_.load();
  const int stage = stage_.load();
  int permille = 80 + std::min<int>(300, static_cast<int>(elapsed / 60));
  std::string detail = tr(STR_LOADING);
  if (cancel_requested_) {
    detail = tr(STR_CANCEL);
  } else if (state_ == State::Downloading) {
    if (total != 0) {
      permille = 400 + static_cast<int>(std::min<uint64_t>(550, static_cast<uint64_t>(done) * 550 / total));
      detail = plus_resources::formatBytes(done) + " / " + plus_resources::formatBytes(total);
    } else {
      permille = 400 + std::min(500, static_cast<int>(done / 2048) * 100);
      detail = plus_resources::formatBytes(done);
    }
  } else if (state_ == State::Fetching) {
    detail = tr(STR_LOADING);
  } else if (state_ == State::Binding) {
    detail = tr(STR_BIND_DEVICE);
  }
  if (stage >= 3) permille = 940;
  permille = std::max(0, std::min(1000, permille));
  const char* title = state_ == State::Binding ? tr(STR_BIND_DEVICE)
                      : state_ == State::Fetching ? tr(STR_DEVICE_RESOURCES)
                                                  : tr(STR_DOWNLOADING);
  const char* subtitle = state_ == State::Downloading ? download_title_.c_str() : nullptr;
  wait_cancel_rect_ =
      status_card::paintWait(renderer, title, subtitle, detail.c_str(), permille, /*withCancel=*/true, elapsed).cancel;
}

void PlusResourcesActivity::drawBindGuide() {
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int cardW = std::min(600, safe.width - 32);
  const int cardH = std::min(540, safe.height - 40);
  const int cardX = safe.x + (safe.width - cardW) / 2;
  const int cardY = safe.y + (safe.height - cardH) / 2;
  GUI.drawModalScrim(renderer);
  GUI.drawModalCardFrame(renderer, Rect{cardX, cardY, cardW, cardH});

  const int pad = 24;
  int x = cardX + pad;
  int y = cardY + 18;
  const int line12 = renderer.getLineHeight(UI_12_FONT_ID);
  const int line10 = renderer.getLineHeight(UI_10_FONT_ID);
  renderer.drawText(UI_12_FONT_ID, x, y, tr(STR_BIND_DEVICE), true, EpdFontFamily::BOLD);
  y += line12 + 8;

  const int qrSize = std::min(240, cardH - 150);
  const Rect qrRect{x, y, qrSize, qrSize};
  if (!bind_url_.empty()) {
    QrUtils::drawQrCode(renderer, qrRect, bind_url_);
  } else {
    renderer.drawRoundedRect(qrRect.x, qrRect.y, qrRect.width, qrRect.height, 2, 12, true);
    renderer.drawCenteredText(UI_10_FONT_ID, qrRect.y + qrRect.height / 2 - line10 / 2, tr(STR_NOT_BOUND), true);
  }

  const int rightX = x + qrSize + 20;
  const int rightW = cardX + cardW - pad - rightX;
  int ry = y;
  const auto qrHint = renderer.wrappedText(UI_10_FONT_ID, tr(STR_SCAN_QR_HINT), rightW, 3);
  for (const auto& line : qrHint) {
    renderer.drawText(UI_10_FONT_ID, rightX, ry, line.c_str());
    ry += line10 + 2;
  }
  ry += 10;
  renderer.drawText(UI_10_FONT_ID, rightX, ry, tr(STR_ACTIVATION_CODE));
  ry += line10 + 4;
  std::string codeLine;
  for (const char c : activation_code_) {
    if (!codeLine.empty()) codeLine.push_back(' ');
    codeLine.push_back(c);
  }
  renderer.drawText(UI_12_FONT_ID, rightX, ry, codeLine.empty() ? "-" : codeLine.c_str(), true,
                    EpdFontFamily::BOLD);
  ry += line12 + 12;

  const char* status = busy() ? tr(STR_LOADING)
                       : bound_ ? tr(STR_DEVICE_BOUND)
                                : (bind_message_.empty() ? tr(STR_NOT_BOUND) : bind_message_.c_str());
  const auto statusLines = renderer.wrappedText(UI_10_FONT_ID, status, rightW, 4);
  for (const auto& line : statusLines) {
    renderer.drawText(UI_10_FONT_ID, rightX, ry, line.c_str());
    ry += line10 + 2;
  }

  constexpr int kButtonH = 54;
  constexpr int kGap = 10;
  constexpr int kCheckW = 190;
  constexpr int kRetryW = 150;
  constexpr int kBackW = 96;
  const int rowW = kCheckW + kRetryW + kBackW + 2 * kGap;
  const int rowX = cardX + (cardW - rowW) / 2;
  const int rowY = cardY + cardH - kButtonH - 18;
  bind_check_rect_ = Rect{rowX, rowY, kCheckW, kButtonH};
  bind_retry_rect_ = Rect{rowX + kCheckW + kGap, rowY, kRetryW, kButtonH};
  bind_back_rect_ = Rect{rowX + kCheckW + kRetryW + 2 * kGap, rowY, kBackW, kButtonH};
  GUI.drawActionButton(renderer, bind_check_rect_, tr(STR_CHECK_BINDING), true);
  GUI.drawActionButton(renderer, bind_retry_rect_, tr(STR_RETRY), false);
  GUI.drawActionButton(renderer, bind_back_rect_, tr(STR_BACK), false);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_CHECK_BINDING), nullptr, nullptr);
  GUI.drawButtonHintsWithStyle(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4, false);
}

bool PlusResourcesActivity::handleBindGuideInput() {
  int tapX = 0;
  int tapY = 0;
  const bool tapped = mappedInput.wasScreenTapped(tapX, tapY);
  if (tapped && hit(bind_check_rect_, tapX, tapY)) {
    startProbe();
    return true;
  }
  if (tapped && hit(bind_retry_rect_, tapX, tapY)) {
    bind_guide_ = false;
    startBind();
    return true;
  }
  if (tapped && hit(bind_back_rect_, tapX, tapY)) {
    bind_guide_ = false;
    releaseOwnedRadio();
    requestUpdate();
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    bind_guide_ = false;
    releaseOwnedRadio();
    requestUpdate();
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    startProbe();
    return true;
  }
  return true;
}

void PlusResourcesActivity::drawErrorCard() {
  status_card::paintMessage(renderer, tr(STR_DEVICE_RESOURCES), error_message_.c_str());
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  const auto& metrics = UITheme::getInstance().getMetrics();
  constexpr int kButtonH = 56;
  constexpr int kRetryW = 200;
  constexpr int kBackW = 140;
  constexpr int kGap = 20;
  const int row_y = safe.y + safe.height - metrics.buttonHintsHeight - kButtonH - 8;
  if (retry_job_ != Job::None) {
    const int row_x = safe.x + (safe.width - (kRetryW + kGap + kBackW)) / 2;
    error_retry_rect_ = Rect{row_x, row_y, kRetryW, kButtonH};
    error_back_rect_ = Rect{row_x + kRetryW + kGap, row_y, kBackW, kButtonH};
    GUI.drawActionButton(renderer, error_retry_rect_, tr(STR_RETRY), true);
    GUI.drawActionButton(renderer, error_back_rect_, tr(STR_BACK), false);
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_RETRY), nullptr, nullptr);
    GUI.drawButtonHintsWithStyle(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4, false);
  } else {
    const int row_x = safe.x + (safe.width - kBackW) / 2;
    error_retry_rect_ = Rect{};
    error_back_rect_ = Rect{row_x, row_y, kBackW, kButtonH};
    GUI.drawActionButton(renderer, error_back_rect_, tr(STR_BACK), true);
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), nullptr, nullptr, nullptr);
    GUI.drawButtonHintsWithStyle(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4, false);
  }
}

bool PlusResourcesActivity::handleErrorActions() {
  if (state_ != State::Error) return false;
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    finish();
    return true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm) && retry_job_ != Job::None) {
    retryLastJob();
    return true;
  }
  return true;
}

bool PlusResourcesActivity::handleCustomInput() {
  const bool busy_now = state_ == State::Binding || state_ == State::Fetching || state_ == State::Downloading;
  int tap_x = 0;
  int tap_y = 0;
  const bool tapped = mappedInput.wasScreenTapped(tap_x, tap_y);
  if (state_ == State::Error) {
    if (tapped && hit(error_retry_rect_, tap_x, tap_y)) {
      retryLastJob();
      return true;
    }
    if (tapped && hit(error_back_rect_, tap_x, tap_y)) {
      finish();
      return true;
    }
    return handleErrorActions() || tapped;
  }
  if (bind_guide_) return handleBindGuideInput();
  if (busy_now) return true;
  return false;
}

bool PlusResourcesActivity::paintOverlayBeforePresent() {
  if (state_ == State::Error) {
    drawErrorCard();
    return true;
  }
  if (bind_guide_) {
    drawBindGuide();
    return true;
  }
  if (state_ == State::Binding || state_ == State::Fetching || state_ == State::Downloading) {
    drawWait();
    return true;
  }
  return false;
}

void PlusResourcesActivity::loop() {
  pollWorker();
  if (bind_guide_ && !busy() && static_cast<int32_t>(millis() - next_probe_ms_) >= 0 &&
      static_cast<int32_t>(millis() - probe_deadline_ms_) < 0) {
    startProbe();
  }
  const bool busy_now = state_ == State::Binding || state_ == State::Fetching || state_ == State::Downloading;
  if (busy_now) {
    pollCancelInput();
    const uint32_t now = millis();
    if (now - last_paint_ms_ >= 1000) {
      last_paint_ms_ = now;
      requestUpdate();
    }
    return;
  }
  UiListActivity::loop();
}

void PlusResourcesActivity::debugConfirm() {
  if (state_ == State::Error) {
    retryLastJob();
    return;
  }
  if (bind_guide_) {
    startProbe();
    return;
  }
  if (state_ == State::List) activateIndex(nav.selected);
}

void PlusResourcesActivity::debugCancel() {
  if (bind_guide_) {
    bind_guide_ = false;
    releaseOwnedRadio();
    requestUpdate();
    return;
  }
  if (state_ == State::Binding || state_ == State::Fetching || state_ == State::Downloading) {
    cancel_requested_ = true;
    return;
  }
  finish();
}
