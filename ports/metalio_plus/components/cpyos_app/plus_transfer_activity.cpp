#include "plus_transfer_activity.h"

#include <memory>

#include "activities/Activity.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <WiFi.h>

#include <algorithm>

#include "I18n.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "NetworkStartup.h"
#include "activities/ActivityResult.h"
#include "activities/network/WifiSelectionActivity.h"
#include "plus_transfer_hooks.h"

namespace {
constexpr unsigned long kPollMs = 500;
constexpr int kGap = 6;
constexpr unsigned long kCompleteHoldMs = 6000;
}  // namespace

void PlusTransferActivity::onEnter() {
  Activity::onEnter();
  state = PlusTransferState::WIFI_SELECTION;
  ssid.clear();
  ip.clear();
  lastReceived = lastTotal = 0;
  lastCompleted = 0;
  lastCompleteAt = 0;
  lastPollMs = 0;
  exitRequested = false;
  usbConfirm = false;
  usbPromptAt = 0;
  usbFailed = false;
  usbRect = Rect{};
  requestUpdate();

  if (WiFi.status() != WL_CONNECTED) {
    startActivityForResultWith<WifiSelectionActivity>([this](const ActivityResult& result) {
      onWifiResult(!result.isCancelled);
    });
    return;
  }
  ssid = WiFi.SSID().c_str();
  ip = WiFi.localIP().toString().c_str();
  startServer();
}

void PlusTransferActivity::onWifiResult(bool connected) {
  if (!connected) {
    NetworkStartup::releaseRadio();
    finish();
    return;
  }
  ssid = WiFi.SSID().c_str();
  ip = WiFi.localIP().toString().c_str();
  startServer();
}

void PlusTransferActivity::startServer() {
  state = PlusTransferState::SERVER_STARTING;
  requestUpdate();
  if (plus_transfer::start()) {
    state = PlusTransferState::SERVER_RUNNING;
  } else {
    state = PlusTransferState::ERROR;
  }
  requestUpdate();
}

void PlusTransferActivity::onExit() {
  Activity::onExit();
  plus_transfer::stop();
  NetworkStartup::releaseRadio();
}

void PlusTransferActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    exitRequested = true;
  }

  if (state == PlusTransferState::SERVER_RUNNING) {
    const unsigned long now = millis();
    if (now - lastPollMs >= kPollMs) {
      lastPollMs = now;
      const auto status = plus_transfer::status();
      bool changed = false;
      if (status.received != lastReceived || status.total != lastTotal) {
        lastReceived = status.received;
        lastTotal = status.total;
        changed = true;
      }
      if (status.completed != lastCompleted) {
        lastCompleted = status.completed;
        lastCompleteAt = now;
        changed = true;
      }
      if (lastCompleteAt > 0 && now - lastCompleteAt >= kCompleteHoldMs) {
        lastCompleteAt = 0;
        changed = true;
      }
      if (changed) requestUpdate();
    }
  }

  if (state == PlusTransferState::SERVER_RUNNING && usbRect.width > 0 &&
      mappedInput.wasTapInRect(usbRect.x, usbRect.y, usbRect.width, usbRect.height)) {
    if (!usbConfirm) {
      usbConfirm = true;
      usbPromptAt = millis();
      requestUpdate();
    } else if (millis() - usbPromptAt < 8000) {
      if (!plus_transfer::usbStart()) {
        usbFailed = true;
        state = PlusTransferState::ERROR;
      }
      requestUpdate();
    }
  }
  if (usbConfirm && millis() - usbPromptAt >= 8000) {
    usbConfirm = false;
    requestUpdate();
  }

  if (exitRequested) {
    finish();
  }
}

void PlusTransferActivity::renderRunning() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int subHeaderY = metrics.topPadding + metrics.headerHeight;
  const int subHeaderBottom = subHeaderY + metrics.tabBarHeight;
  const int contentBottom = pageHeight - metrics.buttonHintsHeight - kGap;
  constexpr int kUsbCapsuleH = 56;
  const int clipBottom = contentBottom - kUsbCapsuleH - 10;

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_FILE_TRANSFER));
  GUI.drawSubHeader(renderer, Rect{0, subHeaderY, pageWidth, metrics.tabBarHeight}, ssid.c_str(),
                    (std::string(tr(STR_IP_ADDRESS_PREFIX)) + ip).c_str());

  {
    const GfxRenderer::ClipScope clip(renderer, 0, subHeaderBottom, pageWidth,
                                      std::max(0, clipBottom - subHeaderBottom));
    const int line10 = renderer.getLineHeight(UI_10_FONT_ID);
    const int line12 = renderer.getLineHeight(UI_12_FONT_ID);
    const int textWidth = pageWidth - metrics.contentSidePadding * 2;
    int y = subHeaderBottom + kGap;

    renderer.drawText(UI_12_FONT_ID, metrics.contentSidePadding, y, tr(STR_CALIBRE_SETUP), true,
                      EpdFontFamily::BOLD);
    y += line12 + kGap;

    const char* instructions[] = {tr(STR_CALIBRE_INSTRUCTION_1), tr(STR_CALIBRE_INSTRUCTION_2),
                                  tr(STR_CALIBRE_INSTRUCTION_3), tr(STR_CALIBRE_INSTRUCTION_4)};
    for (const char* instruction : instructions) {
      renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, y, instruction);
      y += line10 + kGap;
    }

    y += kGap;
    renderer.drawText(UI_12_FONT_ID, metrics.contentSidePadding, y, tr(STR_CALIBRE_STATUS), true,
                      EpdFontFamily::BOLD);
    y += line12 + kGap;

    if (lastTotal > 0 && lastReceived <= lastTotal) {
      std::string label = tr(STR_CALIBRE_RECEIVING);
      label = renderer.truncatedText(UI_10_FONT_ID, label.c_str(), textWidth, EpdFontFamily::REGULAR);
      renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, y, label.c_str());
      GUI.drawProgressBar(
          renderer,
          Rect{metrics.contentSidePadding, y + line10 + kGap, textWidth, metrics.progressBarHeight},
          static_cast<size_t>(lastReceived), static_cast<size_t>(lastTotal));
    } else if (lastCompleteAt > 0 && millis() - lastCompleteAt < kCompleteHoldMs) {
      std::string msg = tr(STR_CALIBRE_RECEIVED);
      msg = renderer.truncatedText(UI_10_FONT_ID, msg.c_str(), textWidth, EpdFontFamily::REGULAR);
      renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, y, msg.c_str());
    }
  }

  const int usbW = std::min(pageWidth - metrics.contentSidePadding * 2, 360);
  const int usbX = (pageWidth - usbW) / 2;
  const int usbY = contentBottom - kUsbCapsuleH;
  renderer.drawRoundedRect(usbX, usbY, usbW, kUsbCapsuleH, 2, kUsbCapsuleH / 2, true);
  const int usbTextH = renderer.getLineHeight(UI_10_FONT_ID);
  renderer.drawCenteredText(UI_10_FONT_ID, usbY + (kUsbCapsuleH - usbTextH) / 2,
                            usbConfirm ? tr(STR_CONFIRM) : tr(STR_USB_DRIVE), true, EpdFontFamily::BOLD);
  usbRect = Rect{usbX, usbY, usbW, kUsbCapsuleH};

  const auto labels = mappedInput.mapLabels(tr(STR_EXIT), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void PlusTransferActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  renderer.clearScreen();

  if (state == PlusTransferState::SERVER_RUNNING) {
    renderRunning();
  } else {
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                   tr(STR_FILE_TRANSFER));
    const int centre = renderer.getScreenHeight() / 2;
    if (state == PlusTransferState::ERROR) {
      renderer.drawCenteredText(UI_12_FONT_ID, centre,
                                usbFailed ? tr(STR_USB_DRIVE_START_ERROR) : tr(STR_CONNECTION_FAILED), true,
                                EpdFontFamily::BOLD);
    } else {
      renderer.drawCenteredText(UI_12_FONT_ID, centre, tr(STR_CALIBRE_STARTING));
    }
  }
  renderer.displayBuffer();
}
