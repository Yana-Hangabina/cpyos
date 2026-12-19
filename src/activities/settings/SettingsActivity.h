#pragma once
#include <I18n.h>
#include "components/InlineConfirm.h"

#include <array>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "activities/UiTabListActivity.h"
#include "components/OptionPopup.h"

enum class SettingType { TOGGLE, ENUM, ACTION, VALUE, STRING };

enum class SettingAction {
  None,
  RemapFrontButtons,
  Bluetooth,
  CustomiseStatusBar,
  ReadingStatsSettings,
  AppVisibility,
  Apps,
  ClockSettings,
  KOReaderSync,
  OPDSBrowser,
  Network,
  ClearCache,
  RestoreSystemSettings,
  CheckForUpdates,
  SdFirmwareUpdate,
  PlusResources,
  ScreenRepair,
  UsbDownloadMode,
  Language,
  DownloadFonts,
  DownloadFontExtras,
  ManageDictionaries,
  VocabularyHistory,
  TextSettings,
  About,
  Plugins,
  KeyboardLayouts,
  HomeButton,
  TapZones,
  StandbyImage,
  LightSleepImage,
  DeepSleepImage,
  // readpico_pdf (XIP) only: install/update the MuPDF engine from an SD image
  // without reflashing (row and dispatch guarded by CROSSPOINT_PDF_XIP).
  PdfEngine,
  // Metalio E-INK4 Plus only: the BH1098G Bluetooth audio page (row guarded by
  // CROSSPOINT_PLUS_PORT in SettingsList.h).
  BluetoothAudio,
  // Metalio E-INK4 Plus only: read-only 4G status (signal/IP).
  CellularStatus,
  // Metalio E-INK4 Plus only: read-only charger/battery status.
  ChargingStatus,
  // Opens the "Fonts & Dictionaries" hub (text settings, font downloads, font
  // extensions, dictionaries, vocabulary). The five rows it replaces were the
  // largest cluster in the Reader tab and mixed typography, asset downloads and
  // a lookup history in one flat list.
  FontsHub,
  // Opens the "Updates" hub (OTA check, SD-card firmware, PDF engine, Plus
  // device resources) so the infrequent maintenance actions stop occupying
  // individual rows in the System tab.
  UpdatesHub,
  // Opens the "Web plugins" page (enable switch + the JS plugin catalog). The
  // web plugin system only runs in the browser served by the device, so its
  // door belongs to Network & Transfer, not to Apps & Maintenance where it used
  // to read as another kind of "plugin" next to the native ELF packages.
  WebPluginsHub,
  // Read-only state report (docs/plans §25.2 G4): one screen a field user can
  // photograph to answer "what state is this device in". Present in release
  // builds on every target; it is a page, not a status badge.
  Diagnostics,
};

struct SettingInfo {
  StrId nameId;
  SettingType type;
  uint8_t CrossPointSettings::* valuePtr = nullptr;
  int8_t CrossPointSettings::* signedValuePtr = nullptr;
  std::vector<StrId> enumValues;
  std::span<const StrId> staticEnumValues;
  std::vector<std::string> enumStringValues;  // runtime alternative to StrId enumValues (for SD card fonts etc.)
  SettingAction action = SettingAction::None;

  struct ValueRange {
    int16_t min;
    int16_t max;
    int16_t step;
  };
  ValueRange valueRange = {};

  const char* key = nullptr;             // JSON API key (nullptr for ACTION types)
  StrId category = StrId::STR_NONE_OPT;  // Category for web UI grouping
  bool obfuscated = false;               // Save/load via base64 obfuscation (passwords)
  bool inTextSettings = false;           // Surfaced in the Text Settings screen; hidden from the flat Reader list
  bool inReadingStatsSettings = false;   // Surfaced in Reading Stats Settings; hidden from the flat Reader list
  bool managedEnumPicker = false;        // Always open a picker; the dynamic setter owns the change lifecycle
  bool webHidden = false;                // Persisted normally, but omitted from the generic Web Settings API

  // Direct char[] string fields (for settings stored in CrossPointSettings)
  size_t stringOffset = 0;
  size_t stringMaxLen = 0;

  // Dynamic accessors (for settings stored outside CrossPointSettings, e.g. KOReaderCredentialStore)
  std::function<uint8_t()> valueGetter;
  std::function<void(uint8_t)> valueSetter;
  std::function<std::string()> stringGetter;
  std::function<void(const std::string&)> stringSetter;

  SettingInfo& withObfuscated() {
    obfuscated = true;
    return *this;
  }

  SettingInfo& withTextSettings() {
    inTextSettings = true;
    return *this;
  }

  SettingInfo& withReadingStatsSettings() {
    inReadingStatsSettings = true;
    return *this;
  }

  SettingInfo& withManagedEnumPicker() {
    managedEnumPicker = true;
    return *this;
  }

  SettingInfo& withWebHidden() {
    webHidden = true;
    return *this;
  }

  std::span<const StrId> enumLabels() const {
    return staticEnumValues.empty() ? std::span<const StrId>(enumValues) : staticEnumValues;
  }

  static SettingInfo Toggle(StrId nameId, uint8_t CrossPointSettings::* ptr, const char* key = nullptr,
                            StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::TOGGLE;
    s.valuePtr = ptr;
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo Enum(StrId nameId, uint8_t CrossPointSettings::* ptr, std::vector<StrId> values,
                          const char* key = nullptr, StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::ENUM;
    s.valuePtr = ptr;
    s.enumValues = std::move(values);
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo StaticEnum(StrId nameId, uint8_t CrossPointSettings::* ptr, std::span<const StrId> values,
                                const char* key = nullptr, StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::ENUM;
    s.valuePtr = ptr;
    s.staticEnumValues = values;
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo Action(StrId nameId, SettingAction action) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::ACTION;
    s.action = action;
    return s;
  }

  static SettingInfo Value(StrId nameId, uint8_t CrossPointSettings::* ptr, const ValueRange valueRange,
                           const char* key = nullptr, StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::VALUE;
    s.valuePtr = ptr;
    s.valueRange = valueRange;
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo SignedValue(StrId nameId, int8_t CrossPointSettings::* ptr, const ValueRange valueRange,
                                 const char* key = nullptr, StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::VALUE;
    s.signedValuePtr = ptr;
    s.valueRange = valueRange;
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo String(StrId nameId, const char* ptr, size_t maxLen, const char* key = nullptr,
                            StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::STRING;
    s.stringOffset = (size_t)ptr - (size_t)&SETTINGS;
    s.stringMaxLen = maxLen;
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo DynamicEnum(StrId nameId, std::vector<StrId> values, std::function<uint8_t()> getter,
                                 std::function<void(uint8_t)> setter, const char* key = nullptr,
                                 StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::ENUM;
    s.enumValues = std::move(values);
    s.valueGetter = std::move(getter);
    s.valueSetter = std::move(setter);
    s.key = key;
    s.category = category;
    return s;
  }

  static SettingInfo DynamicString(StrId nameId, std::function<std::string()> getter,
                                   std::function<void(const std::string&)> setter, const char* key = nullptr,
                                   StrId category = StrId::STR_NONE_OPT) {
    SettingInfo s;
    s.nameId = nameId;
    s.type = SettingType::STRING;
    s.stringGetter = std::move(getter);
    s.stringSetter = std::move(setter);
    s.key = key;
    s.category = category;
    return s;
  }
};

class SettingsActivity final : public UiTabListActivity {
 public:
  // The settings tabs render as shelf-style capsules (design frame 06).
  bool cpyCapsuleTabs() const override { return true; }
  bool usesCpyListCard() const override { return false; }

  // Serial screenshot hook: a picker longer than its five-row window, opened at
  // the last entry so the scrollbar thumb touches the bottom of its track.
  void debugShowPopupDemo() override;
  // Serial coverage hooks: switch category, list the action rows of the active
  // category, and open one by ordinal. Used by exp/plus_ui_sweep.py so every
  // settings sub-page is exercised without row-coordinate guessing.
  void debugSetTab(int tab) override;
  void debugActivateAction(int ordinal) override;
  void debugListActions() override;

 private:
  InlineConfirm confirm_;
  int selectedCategoryIndex = 0;  // Currently selected category
  int initialCategory_ = 0;       // Entry tab: the My card opens a category directly
  bool subpage_ = false;          // Opened from My/Search: back header + pop, no root tab
  int settingsCount = 0;

  // Per-category settings derived from shared list + device-only actions
  std::vector<SettingInfo> displaySettings;
  std::vector<SettingInfo> readerSettings;
  std::vector<SettingInfo> controlsSettings;
  std::vector<SettingInfo> systemSettings;
  const std::vector<SettingInfo>* currentSettings = nullptr;

  bool preserveQuickResumeTimeoutOn = false;
  bool quickResumeTimeoutAutoEnabled = false;

  OptionPopup optionPopup;

  // Row structure (label/actionValue) for *currentSettings, rebuilt only when
  // the active category or a category's setting list changes
  // (rebuildRowItems(), called from selectCategory()/rebuildSettingsLists())
  // — not on every repaint. rowValues_ holds the live per-row value text,
  // refreshed every buildScreen() call by assigning into the existing
  // strings (no vector growth).
  std::vector<std::string> rowValues_;
  std::vector<freeink::ui::ListItem> rowItems_;
  // List row -> index into *currentSettings; -1 marks a group header row.
  // Group headers make the list no longer 1:1 with the setting vector, so
  // every action/selection path goes through this map.
  std::vector<int16_t> rowSettingIndex_;
  void rebuildRowItems();
  int settingIndexAtRow(int row) const;
  int firstSelectableRing() const;
  int lastSelectableRing() const;
  int nextSelectableRing(int from, int direction) const;
  // Geometry captured in buildScreen() for the per-group card rings drawn in
  // drawFooter() after the list pass.
  int16_t listTop_ = 0;
  int16_t listBottom_ = 0;
  int16_t listRowH_ = 0;

  static constexpr int categoryCount = 4;
  static constexpr StrId categoryNames[categoryCount] = {StrId::STR_CAT_DISPLAY, StrId::STR_CAT_READER,
                                                         StrId::STR_CAT_CONTROLS, StrId::STR_CAT_SYSTEM};

  // Inline stepper boxes on numeric rows (design 07): registered after the tab
  // action so the ACTION_USER chain stays contiguous.
  static constexpr freeink::ui::ActionId ACTION_STEP_MINUS = ACTION_TAB_USER;
  static constexpr freeink::ui::ActionId ACTION_STEP_PLUS = ACTION_TAB_USER + 1;
  static void stepActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  void onStepAction(const freeink::ui::ActionEvent& event);
  // VALUE rows whose tap currently just steps the number. Rows that open a
  // dedicated picker (sleep timeout, buzzer strength) keep their chevron.
  static bool isStepperRow(const SettingInfo& setting);
  // Renderer/font re-wiring a value change needs (UI scale); shared by the
  // Confirm step and the stepper boxes so both paths behave identically.
  void applyValueSettingSideEffects(const SettingInfo& setting);

  // --- UiTabListActivity contract ---
  int listCount() const override;
  int tabCount() const override { return categoryCount; }
  int activeTab() const override { return selectedCategoryIndex; }
  const char* tabLabel(int index) const override { return I18N.get(categoryNames[index]); }
  void buildScreen(UiScreen& screen) override;
  void buildTabBar(UiScreen& screen, bool boldLabels = false) override;
  void activateIndex(int index) override;
  freeink::ui::ListNav& activeNav() override;
  void onRowAction(const freeink::ui::ActionEvent& event) override;
  void navigateButtons() override;
  void onTabAction(int index) override;
  void stepTab(int direction) override;
  bool handleButtons() override;
  bool handleCustomInput() override;
  bool paintOverlayBeforePresent() override;

  static std::string settingValueText(const SettingInfo& setting);
  void selectCategory(int categoryIndex);

  void toggleCurrentSetting();
  void openOtaUpdate();
  void openSleepTimeoutPicker();
  void openBuzzerStrengthPicker();
  unsigned long lastBuzzerPreviewMs_ = 0;
  void openReadingBackgroundMenu();
  void openReadingBackgroundPicker();
  void openSleepImagePicker(const char* destPath, uint8_t CrossPointSettings::* stylePtr, uint8_t customValue);
  void confirmRestoreSystemSettings();
  void confirmUsbDownloadMode();
  void releaseListsForMemoryHungryChild();
  void rebuildSettingsLists();
  // SETTINGS.saveToFile() with a visible failure: the change silently reverts on
  // the next boot otherwise, and the user has no way to know the card write failed.
  bool saveSettingsChecked();
  void syncQuickResumeTimeoutForSleepScreen(bool sleepScreenChanged, bool quickResumeTimeoutChanged);

  void drawChrome() override;
  void drawFooter() override;

 public:
  explicit SettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, int initialCategory = 0,
                            bool subpage = false);
  void onEnter() override;
  void onExit() override;
  bool wantsBandUpdates() const override { return true; }
  void render(RenderLock&&) override;
  // A category page opened from My (or settings search) is a child screen: it
  // keeps the four-category strip but wears a back header and pops to its
  // parent. Only the main-tab entry (goToSettings) is a root tab.
  MainTab mainTab() const override { return subpage_ ? MainTab::None : MainTab::Settings; }
  bool mainTabBackReturnsToTabs() const override { return !subpage_; }
  void selectMainTabContentEdge(MainTabContentEdge edge) override;
};
