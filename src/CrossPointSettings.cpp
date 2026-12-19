#include "CrossPointSettings.h"
#include <FaultLog.h>

#include <BoardConfig.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <ObfuscationUtils.h>
#include <Serialization.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <limits>
#include <string>

#include "I18nKeys.h"
#include "ReaderFontSizes.h"
#include "ReaderLineSpacing.h"
#include "SettingsList.h"
#include "fontIds.h"
#include "util/ParagraphIndentMigration.h"
#include "util/PluginLocations.h"

// Resolved here (not in the header) so I18nKeys.h — auto-generated and
// changed on every translation edit — doesn't pull a recompile of every
// file that includes CrossPointSettings.h.
uint8_t CrossPointSettings::defaultLanguageIndex() {
#if defined(CROSSPOINT_PLUS_PORT)
  // Chinese-market port: a fresh install should come up in Chinese. An
  // existing settings file still wins, so the user's choice is preserved.
  return static_cast<uint8_t>(Language::ZH_CN);
#else
  return static_cast<uint8_t>(Language::EN);
#endif
}

namespace {

constexpr uint8_t SETTINGS_FILE_VERSION = 2;
constexpr char SETTINGS_FILE_BIN[] = "/.crosspoint/settings.bin";
constexpr char SETTINGS_FILE_BAK[] = "/.crosspoint/settings.bin.bak";
constexpr char LANG_FILE_BIN[] = "/.crosspoint/language.bin";
constexpr char LANG_FILE_BAK[] = "/.crosspoint/language.bin.bak";
constexpr uint8_t FAKE_BOLD_VERSION = 1;
constexpr std::array<uint8_t, 3> LEGACY_FAKE_BOLD_MIGRATION = {
    CrossPointSettings::SYNTHETIC_BOLD_OFF,
    CrossPointSettings::SYNTHETIC_BOLD_STANDARD,
    CrossPointSettings::SYNTHETIC_BOLD_HEAVY,
};
static_assert(LEGACY_FAKE_BOLD_MIGRATION[0] == CrossPointSettings::SYNTHETIC_BOLD_OFF);
static_assert(LEGACY_FAKE_BOLD_MIGRATION[1] == CrossPointSettings::SYNTHETIC_BOLD_STANDARD);
static_assert(LEGACY_FAKE_BOLD_MIGRATION[2] == CrossPointSettings::SYNTHETIC_BOLD_HEAVY);

constexpr CrossPointSettings::ContentProfile contentProfileForLanguage(const Language language) {
  return language == Language::ZH_CN ? CrossPointSettings::ContentProfile::China
                                     : CrossPointSettings::ContentProfile::Global;
}

static_assert(contentProfileForLanguage(Language::ZH_CN) == CrossPointSettings::ContentProfile::China);
static_assert(contentProfileForLanguage(Language::EN) == CrossPointSettings::ContentProfile::Global);

constexpr uint8_t migrateLegacySoundFeedback(const bool enabled) {
  return enabled ? CrossPointSettings::SOUND_FEEDBACK_MEDIUM : CrossPointSettings::SOUND_FEEDBACK_OFF;
}
static_assert(migrateLegacySoundFeedback(false) == CrossPointSettings::SOUND_FEEDBACK_OFF);
static_assert(migrateLegacySoundFeedback(true) == CrossPointSettings::SOUND_FEEDBACK_MEDIUM);

// Map a persisted JSON value onto a 0/1 flag. These flags are booleans, not enum
// slots, so they must not go through the enum-style `clamp` lambda inside
// fromJson(): that one is `val < maxVal ? val : def`, i.e. maxVal is an exclusive
// count and the valid range is 0..maxVal-1. Passing maxVal=1 therefore declared
// a stored 1 out of range and rewrote it to def=0 on every load, which is how
// readerGestureHintSeen ended up 0 in memory while settings.json still said 1.
constexpr uint8_t storedBoolFlag(const uint8_t value) { return value != 0 ? 1 : 0; }
static_assert(storedBoolFlag(0) == 0);
static_assert(storedBoolFlag(1) == 1);
static_assert(storedBoolFlag(2) == 1);
static_assert(storedBoolFlag(255) == 1);

// Stack buffer for "<key>_obf" key construction — avoids a std::string
// allocation per obfuscated setting on every save and load.
constexpr size_t OBF_KEY_BUF = 64;

// Load one fixed-size tap-zone array. Unknown / out-of-range entries fall back
// to the struct default for that slot, and a short array pads from it. Returns
// false when the key is absent (the caller then keeps every default).
template <size_t N>
bool loadTapZoneArray(JsonVariantConst doc, const char* key, uint8_t (&out)[N], const uint8_t (&fallback)[N],
                      const uint8_t count) {
  const JsonArrayConst arr = doc[key];
  if (arr.isNull()) return false;
  for (size_t i = 0; i < N; ++i) out[i] = fallback[i];
  const size_t stored = arr.size();
  for (size_t i = 0; i < N && i < stored; ++i) {
    const uint8_t value = arr[i] | fallback[i];
    out[i] = value < count ? value : fallback[i];
  }
  return true;
}

// Null-terminated copy into a fixed-size settings field.
void copyToField(char* dest, const char* src, const size_t maxLen) {
  strncpy(dest, src, maxLen - 1);
  dest[maxLen - 1] = '\0';
}

// Convert the legacy aggregate status-bar mode into the split settings used now.
void applyLegacyStatusBarSettings(CrossPointSettings& settings) {
  switch (static_cast<CrossPointSettings::STATUS_BAR_MODE>(settings.statusBar)) {
    case CrossPointSettings::NONE:
      settings.statusBarChapterPageCount = 0;
      settings.statusBarBookProgressPercentage = 0;
      settings.statusBarProgressBar = CrossPointSettings::HIDE_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::HIDE_TITLE;
      settings.statusBarBattery = 0;
      break;
    case CrossPointSettings::NO_PROGRESS:
      settings.statusBarChapterPageCount = 0;
      settings.statusBarBookProgressPercentage = 0;
      settings.statusBarProgressBar = CrossPointSettings::HIDE_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::CHAPTER_TITLE;
      settings.statusBarBattery = 1;
      break;
    case CrossPointSettings::BOOK_PROGRESS_BAR:
      settings.statusBarChapterPageCount = 1;
      settings.statusBarBookProgressPercentage = 0;
      settings.statusBarProgressBar = CrossPointSettings::BOOK_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::CHAPTER_TITLE;
      settings.statusBarBattery = 1;
      break;
    case CrossPointSettings::ONLY_BOOK_PROGRESS_BAR:
      settings.statusBarChapterPageCount = 1;
      settings.statusBarBookProgressPercentage = 0;
      settings.statusBarProgressBar = CrossPointSettings::BOOK_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::HIDE_TITLE;
      settings.statusBarBattery = 0;
      break;
    case CrossPointSettings::CHAPTER_PROGRESS_BAR:
      settings.statusBarChapterPageCount = 0;
      settings.statusBarBookProgressPercentage = 1;
      settings.statusBarProgressBar = CrossPointSettings::CHAPTER_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::CHAPTER_TITLE;
      settings.statusBarBattery = 1;
      break;
    case CrossPointSettings::FULL:
    default:
      settings.statusBarChapterPageCount = 1;
      settings.statusBarBookProgressPercentage = 1;
      settings.statusBarProgressBar = CrossPointSettings::HIDE_PROGRESS;
      settings.statusBarTitle = CrossPointSettings::CHAPTER_TITLE;
      settings.statusBarBattery = 1;
      break;
  }
}

// Convert legacy front button layout into explicit logical->hardware mapping.
void applyLegacyFrontButtonLayout(CrossPointSettings& settings) {
  switch (static_cast<CrossPointSettings::FRONT_BUTTON_LAYOUT>(settings.frontButtonLayout)) {
    case CrossPointSettings::LEFT_RIGHT_BACK_CONFIRM:
      settings.frontButtonBack = CrossPointSettings::FRONT_HW_LEFT;
      settings.frontButtonConfirm = CrossPointSettings::FRONT_HW_RIGHT;
      settings.frontButtonLeft = CrossPointSettings::FRONT_HW_BACK;
      settings.frontButtonRight = CrossPointSettings::FRONT_HW_CONFIRM;
      break;
    case CrossPointSettings::LEFT_BACK_CONFIRM_RIGHT:
      settings.frontButtonBack = CrossPointSettings::FRONT_HW_CONFIRM;
      settings.frontButtonConfirm = CrossPointSettings::FRONT_HW_LEFT;
      settings.frontButtonLeft = CrossPointSettings::FRONT_HW_BACK;
      settings.frontButtonRight = CrossPointSettings::FRONT_HW_RIGHT;
      break;
    case CrossPointSettings::BACK_CONFIRM_RIGHT_LEFT:
      settings.frontButtonBack = CrossPointSettings::FRONT_HW_BACK;
      settings.frontButtonConfirm = CrossPointSettings::FRONT_HW_CONFIRM;
      settings.frontButtonLeft = CrossPointSettings::FRONT_HW_RIGHT;
      settings.frontButtonRight = CrossPointSettings::FRONT_HW_LEFT;
      break;
    case CrossPointSettings::BACK_CONFIRM_LEFT_RIGHT:
    default:
      settings.frontButtonBack = CrossPointSettings::FRONT_HW_BACK;
      settings.frontButtonConfirm = CrossPointSettings::FRONT_HW_CONFIRM;
      settings.frontButtonLeft = CrossPointSettings::FRONT_HW_LEFT;
      settings.frontButtonRight = CrossPointSettings::FRONT_HW_RIGHT;
      break;
  }
}

bool isSettingAvailableForPersistence(const SettingInfo& setting) {
#if !defined(SIMULATOR)
  // Settings load before Frontlight.begin(), so persistence must use the board profile, not the runtime probe.
  if (setting.valuePtr == &CrossPointSettings::frontlightBrightness ||
      setting.valuePtr == &CrossPointSettings::frontlightOn ||
      setting.valuePtr == &CrossPointSettings::frontlightRestoreOnWake) {
    return BoardConfig::hasPwmFrontlight() || BoardConfig::hasI2cFrontlight();
  }
#if FREEINK_CAP_WARMLIGHT
  if (setting.valuePtr == &CrossPointSettings::frontlightWarmth) {
    return BoardConfig::hasColorTemperatureFrontlight();
  }
#endif
#endif
  return isSettingAvailableOnBoard(setting);
}

}  // namespace

void CrossPointSettings::applyLanguageSelection(const uint8_t languageIndex) {
  language = languageIndex;
  contentProfile = contentProfileForLanguage(static_cast<Language>(languageIndex));
}

void CrossPointSettings::validateFrontButtonMapping(CrossPointSettings& settings) {
  const uint8_t mapping[] = {settings.frontButtonBack, settings.frontButtonConfirm, settings.frontButtonLeft,
                             settings.frontButtonRight};
  for (size_t i = 0; i < 4; i++) {
    for (size_t j = i + 1; j < 4; j++) {
      if (mapping[i] == mapping[j]) {
        settings.frontButtonBack = FRONT_HW_BACK;
        settings.frontButtonConfirm = FRONT_HW_CONFIRM;
        settings.frontButtonLeft = FRONT_HW_LEFT;
        settings.frontButtonRight = FRONT_HW_RIGHT;
        return;
      }
    }
  }
}

static uint8_t deepStyleFromLegacySleepScreen(const uint8_t legacy) {
  using CS = CrossPointSettings;
  switch (legacy) {
    case CS::CUSTOM:
      return CS::DEEP_SLEEP_CUSTOM_IMAGE;
    case CS::COVER:
    case CS::COVER_CUSTOM:
      return CS::DEEP_SLEEP_COVER;
    case CS::BLANK:
      return CS::DEEP_SLEEP_BLANK;
    case CS::QUICK_RESUME:
      return CS::DEEP_SLEEP_QUICK_RESUME;
    case CS::TRANSPARENT:
      return CS::DEEP_SLEEP_TRANSPARENT;
    case CS::DARK:
    case CS::LIGHT:
    default:
      return CS::DEEP_SLEEP_NIGHT;
  }
}

uint8_t CrossPointSettings::sleepTimeoutEnumToMinutes(const uint8_t legacyValue) {
  switch (legacyValue) {
    case SLEEP_1_MIN:
      return 1;
    case SLEEP_5_MIN:
      return 5;
    case SLEEP_15_MIN:
      return 15;
    case SLEEP_30_MIN:
      return 30;
    case SLEEP_10_MIN:
    default:
      return 10;
  }
}

void CrossPointSettings::toJson(JsonDocument& doc) const {
  const CrossPointSettings& s = *this;

  for (const auto& info : getBaseSettingsList()) {
    if (!isSettingAvailableForPersistence(info)) continue;
    if (!info.key) continue;
    // Dynamic entries (KOReader etc.) are stored in their own files — skip.
    if (!info.valuePtr && !info.signedValuePtr && !info.stringOffset) continue;

    if (info.stringOffset) {
      const char* strPtr = (const char*)&s + info.stringOffset;
      if (info.obfuscated) {
        char obfKey[OBF_KEY_BUF];
        snprintf(obfKey, sizeof(obfKey), "%s_obf", info.key);
        doc[obfKey] = obfuscation::obfuscateToBase64(strPtr);
      } else {
        doc[info.key] = strPtr;
      }
    } else if (info.signedValuePtr) {
      doc[info.key] = s.*(info.signedValuePtr);
    } else {
      doc[info.key] = s.*(info.valuePtr);
    }
  }

  doc["fakeBoldVersion"] = FAKE_BOLD_VERSION;
  // Not in SettingsList (signed fine adjustment paired with firstLineIndent).
  if (firstLineIndentPx != 0) {
    doc["firstLineIndentPx"] = firstLineIndentPx;
  }
  if (verticalText != 0) {
    doc["verticalText"] = verticalText;
  }
  // Reader text panel toggle (TextSettingsActivity Layout tab), not a
  // SettingsList entry, so it is persisted here like verticalText.
  if (verticalBottomAlign != 0) {
    doc["verticalBottomAlign"] = verticalBottomAlign;
  }
  // Front button remap — managed by RemapFrontButtons sub-activity, not in SettingsList.
  doc["readerGestureHintSeen"] = readerGestureHintSeen;
  doc["pdfWifiHintSeen"] = pdfWifiHintSeen;
  // The reader's Text sheet exposes these two switches on every board, but the
  // SettingsList rows only exist under the Read Pico guard. Persist them here so
  // a toggle survives a reboot on the other panels too (measured on the Plus:
  // the switch read back 否 after `reboot` because nothing ever wrote the key).
  doc["fastPageTurn"] = fastPageTurn;
  doc["pdfSmartLineMerge"] = pdfSmartLineMerge;
  doc["pageTurnEffect"] = pageTurnEffect;
  doc["frontButtonBack"] = frontButtonBack;
  doc["frontButtonConfirm"] = frontButtonConfirm;
  doc["frontButtonLeft"] = frontButtonLeft;
  doc["frontButtonRight"] = frontButtonRight;
  doc["bluetoothEnabled"] = bluetoothEnabled;
  JsonArray storedBleMap = doc["bleKeyMap"].to<JsonArray>();
  doc["bleMapVersion"] = 1;
  for (const auto& entry : bleKeyMap) {
    if (bleinput::isEmpty(entry)) continue;
    JsonObject object = storedBleMap.add<JsonObject>();
    object["k"] = entry.keyKind;
    object["v"] = entry.keyValue;
    object["b"] = entry.button;
  }
  // Apps use stable IDs beyond the uint8_t-only SettingsList, so persist the mask manually.
  doc["hiddenAppsMask"] = hiddenAppsMask;
  doc["appsCatalogVersion"] = appsCatalogVersion;
  doc["buddyClaimed"] = buddyClaimed;
  // Reader tap zones. The arrays are not SettingsList entries (they are edited
  // by TapZoneSettingsActivity), so persist them here. tapZoneVersion marks the
  // layout schema; a stored LEGACY mode keeps the grid dormant.
  doc["tapZoneVersion"] = TAP_ZONE_SETTINGS_VERSION;
  doc["tapZoneMode"] = tapZoneMode;
  doc["tapZonesCustomized"] = tapZonesCustomized;
  JsonArray tapZonesArray = doc["tapZones"].to<JsonArray>();
  for (const uint8_t zone : tapZones) tapZonesArray.add(zone);
  JsonArray tapZonesLongArray = doc["tapZonesLong"].to<JsonArray>();
  for (const uint8_t action : tapZonesLong) tapZonesLongArray.add(action);
  JsonArray miniZonesArray = doc["miniZones"].to<JsonArray>();
  for (const uint8_t action : miniZones) miniZonesArray.add(action);
  // Font family and size — both use dynamic getter/setters in SettingsList (the
  // option lists depend on the SD font registry), so the generic loop skips them.
  doc["fontFamily"] = fontFamily;
  doc["fontSize"] = fontPointSize;
  // SD card font family name — not in SettingsList, save manually
  if (sdFontFamilyName[0] != '\0') {
    doc["sdFontFamilyName"] = sdFontFamilyName;
  }
  doc["sdFontFlashPreload"] = sdFontFlashPreload;
  // Dictionary folder name — uses dynamic getter/setter in SettingsList, save manually
  if (dictionaryName[0] != '\0') {
    doc["dictionaryName"] = dictionaryName;
  }
  doc["otaNightlyEnabled"] = otaNightlyEnabled;
  // Hardware variant probes are persisted through SettingsList; the revision
  // that produced them is not a row, so save it here.
  doc["frontlightProbeRev"] = frontlightProbeRev;
#if defined(CROSSPOINT_PLUS_PORT)
  doc["shortPwrBtnDefaultRev"] = 2;
#endif
  // Home-button gestures are added dynamically to getSettingsList() (not the
  // base list), so they must be persisted manually here.
  if (BoardConfig::hasHomeKey()) {
    doc["homeButtonTapAction"] = homeButtonTapAction;
    doc["homeButtonDoubleTapAction"] = homeButtonDoubleTapAction;
    doc["homeButtonLongPressAction"] = homeButtonLongPressAction;
  }

  // Language -- managed by LanguageSelectActivity, not in SettingsList.
  // Stored as ISO code string ("EN", "DE", ...) for stability across enum reorders.
  doc["language"] = (language < getLanguageCount()) ? LANGUAGE_CODES[language] : "EN";
  doc["contentProfile"] = static_cast<uint8_t>(contentProfile);
  doc["onboardingVersion"] = onboardingVersion;
  // Keep the legacy marker current so rollback to a split-SKU firmware retains
  // the selected service region.
  doc["langSku"] = contentProfile == ContentProfile::China ? "cn" : "global";

  // A uint16_t mask, so it does not fit the uint8_t generic loop. Omitted while
  // unconfigured, so the default keeps following the UI language.
  if (keyboardLayouts != 0) {
    doc["keyboardLayouts"] = keyboardLayouts;
  }
}

bool CrossPointSettings::fromJson(JsonVariantConst doc) {
  CrossPointSettings& s = *this;
  bool needsResave = false;

  // Fine first-line-indent adjustment (paired with firstLineIndent above).
  firstLineIndentPx = static_cast<int8_t>(std::clamp(doc["firstLineIndentPx"] | 0, -12, 12));
  verticalText = static_cast<uint8_t>(std::clamp(doc["verticalText"] | 0, 0, 1));
  verticalBottomAlign = static_cast<uint8_t>(std::clamp(doc["verticalBottomAlign"] | 0, 0, 1));

  auto clamp = [](uint8_t val, uint8_t maxVal, uint8_t def) -> uint8_t { return val < maxVal ? val : def; };

#if CROSSPOINT_CAP_SOUND_FEEDBACK
  if (doc["soundFeedbackLevel"].isNull() && !doc["soundFeedbackEnabled"].isNull()) {
    soundFeedbackLevel = migrateLegacySoundFeedback(doc["soundFeedbackEnabled"].as<uint8_t>() != 0);
    needsResave = true;
  }
#endif
#if CROSSPOINT_CAP_BUZZER_FEEDBACK
  // The first builds stored a theme list (0 Crisp, 1 Soft, 2 Deep, 3 Whisper
  // 300 us, 4-8 whisper pulses). Map it onto the continuous pitch/strength
  // pair so an existing choice survives the switch to the slider.
  if (doc["buzzerStrength"].isNull() && !doc["buzzerFeedbackTheme"].isNull()) {
    static constexpr uint8_t kOldPitch[9] = {2, 1, 0, 1, 1, 1, 1, 1, 1};
    static constexpr uint8_t kOldStrength[9] = {80, 62, 70, 50, 6, 4, 3, 1, 0};
    const uint8_t old = doc["buzzerFeedbackTheme"] | static_cast<uint8_t>(1);
    const uint8_t idx = old < 9 ? old : 1;
    buzzerPitch = kOldPitch[idx];
    buzzerStrength = kOldStrength[idx];
    needsResave = true;
  }
#endif

  // Plugin System did not exist in older settings files. Preserve the behavior
  // of users who already have SD plugins installed, while keeping the new
  // default disabled on clean installs.
  if (doc["pluginsEnabled"].isNull()) {
    pluginsEnabled = PluginLocations::anyPluginInstalledOnDisk() ? 1 : 0;
    needsResave = true;
  }

  // Legacy migration: motion page turn used to be two entries (tiltPageTurn,
  // briefly joined by shakePageTurn). Map either onto the merged setting.
  if (doc["motionPageTurn"].isNull()) {
    const uint8_t legacyTilt = doc["tiltPageTurn"] | static_cast<uint8_t>(MOTION_OFF);
    const uint8_t legacyShake = doc["shakePageTurn"] | static_cast<uint8_t>(MOTION_OFF);
    if (legacyShake == 1) {
      motionPageTurn = MOTION_SHAKE;
    } else if (legacyShake == 2) {
      motionPageTurn = MOTION_SHAKE_REVERSED;
    } else if (legacyTilt == 1) {
      motionPageTurn = MOTION_TILT;
    } else if (legacyTilt == 2) {
      motionPageTurn = MOTION_TILT_REVERSED;
    }
    if (legacyTilt != MOTION_OFF || legacyShake != MOTION_OFF) {
      needsResave = true;
    }
  }

  // Legacy migration: the refresh cadence used to be a numeric page-count
  // enum (0=1p, 1=5p, 2=10p, 3=15p, 4=30p, 5=never) under the
  // "refreshFrequency" key. Map onto the named tiers, nearest cadence wins
  // (5p→Clear, 10p→Standard). The renamed key keeps the old encoding from
  // ever being misread as a tier index.
  if (doc["refreshProfile"].isNull() && !doc["refreshFrequency"].isNull()) {
    const uint8_t legacyRefresh = doc["refreshFrequency"] | static_cast<uint8_t>(REFRESH_STANDARD);
    switch (legacyRefresh) {
      case 0:
      case 1:
        refreshFrequency = REFRESH_CLEAR;
        break;
      case 2:
      case 3:
        refreshFrequency = REFRESH_STANDARD;
        break;
      case 4:
        refreshFrequency = REFRESH_RELAXED;
        break;
      case 5:
        refreshFrequency = REFRESH_NEVER;
        break;
      default:
        refreshFrequency = REFRESH_STANDARD;
        break;
    }
    needsResave = true;
  }

  // 2026-10-29: the cadence became a toggle plus a page count. Files written
  // before that only carry the tier (or the legacy counter); map the tier so an
  // existing "Never" stays off and 15/30 keep their page count.
  if (doc["periodicFullRefresh"].isNull()) {
    const uint8_t tier = doc["refreshProfile"] | static_cast<uint8_t>(REFRESH_STANDARD);
    periodicFullRefresh = tier == REFRESH_NEVER ? 0 : 1;
    readerRefreshPages = tier == REFRESH_CLEAR ? 5 : (tier == REFRESH_RELAXED ? 30 : 15);
    needsResave = true;
  }
  if (readerRefreshPages < 5) readerRefreshPages = 5;
  if (readerRefreshPages > 120) readerRefreshPages = 120;
  readerRefreshPages = static_cast<uint8_t>(((readerRefreshPages + 2) / 5) * 5);

  // Legacy migration: the aggregate statusBar field predates the split fields.
  if (doc["statusBarChapterPageCount"].isNull()) {
    statusBar = clamp(doc["statusBar"] | static_cast<uint8_t>(FULL), STATUS_BAR_MODE_COUNT, FULL);
    applyLegacyStatusBarSettings(s);
    needsResave = true;
  }

  for (const auto& info : getBaseSettingsList()) {
    if (!isSettingAvailableForPersistence(info)) continue;
    if (!info.key) continue;
    // Dynamic entries (KOReader etc.) are stored in their own files — skip.
    if (!info.valuePtr && !info.signedValuePtr && !info.stringOffset) continue;

    if (info.stringOffset) {
      // destPtr starts out holding the struct-initializer default; it stays that
      // way unless the document actually carries a value for this key.
      char* destPtr = (char*)&s + info.stringOffset;
      if (info.stringMaxLen == 0) {
        LOG_ERR("CPS", "Misconfigured SettingInfo: stringMaxLen is 0 for key '%s'", info.key);
        destPtr[0] = '\0';
        needsResave = true;
        continue;
      }

      bool loaded = false;
      if (info.obfuscated) {
        char obfKey[OBF_KEY_BUF];
        snprintf(obfKey, sizeof(obfKey), "%s_obf", info.key);
        bool ok = false;
        bool tooLong = false;
        const std::string decoded =
            obfuscation::deobfuscateFromBase64(doc[obfKey] | "", info.stringMaxLen - 1, &ok, &tooLong);
        if (tooLong) {
          LOG_ERR("CPS", "Oversized obfuscated value for key '%s'", info.key);
          needsResave = true;
        }
        if (ok && !decoded.empty()) {
          copyToField(destPtr, decoded.c_str(), info.stringMaxLen);
          loaded = true;
        }
      }
      if (!loaded) {
        // Read as const char*, never `| std::string(...)`: ArduinoJson's
        // std::string converter drags a per-TU copy of the serializer into
        // flash. See the note in PersistableStore.h.
        const char* raw = doc[info.key].is<const char*>() ? doc[info.key].as<const char*>() : nullptr;
        if (raw) {
          // Obfuscated field recovered from a legacy plaintext value -> resave.
          if (info.obfuscated && strcmp(raw, destPtr) != 0) needsResave = true;
          copyToField(destPtr, raw, info.stringMaxLen);
        }
      }
    } else if (info.signedValuePtr) {
      const int8_t fieldDefault = s.*(info.signedValuePtr);
      int value = doc[info.key] | static_cast<int>(fieldDefault);
      if (value < info.valueRange.min || value > info.valueRange.max) value = fieldDefault;
      s.*(info.signedValuePtr) = static_cast<int8_t>(value);
    } else {
      const uint8_t fieldDefault = s.*(info.valuePtr);  // struct-initializer default, read before we overwrite it
      uint8_t v = doc[info.key] | fieldDefault;
      if (info.type == SettingType::ENUM) {
        const uint8_t count = info.valuePtr == &CrossPointSettings::uiTheme
                                  ? static_cast<uint8_t>(UI_THEME_COUNT)
                                  : static_cast<uint8_t>(info.enumLabels().size());
        v = clamp(v, count, fieldDefault);
      } else if (info.type == SettingType::TOGGLE) {
        v = clamp(v, (uint8_t)2, fieldDefault);
      } else if (info.type == SettingType::VALUE) {
        if (v < info.valueRange.min)
          v = info.valueRange.min;
        else if (v > info.valueRange.max)
          v = info.valueRange.max;
      }
      s.*(info.valuePtr) = v;
    }
  }

  // Sleep model migration (2026-11): the old sleepScreen enum mixed content
  // and polarity. DARK/LIGHT both become the night scene; polarity now comes
  // from screenInverted (dark mode). COVER_CUSTOM falls back to COVER. The old
  // key is never written again, but it stays readable for one upgrade.
  if (doc["deepSleepStyle"].isNull() && !doc["sleepScreen"].isNull()) {
    const uint8_t legacy = doc["sleepScreen"] | static_cast<uint8_t>(LIGHT);
    deepSleepStyle = deepStyleFromLegacySleepScreen(legacy);
    needsResave = true;
  }
  // Existing Read Pico saves predate the standby overlay. Treat the old
  // "Ignore" default as the new standby default; an explicit user choice of
  // Ignore can be restored in Settings afterwards.
#if FREEINK_DEVICE_READPICO && !defined(CROSSPOINT_PLUS_PORT)
  if (doc["standbyStyle"].isNull() && shortPwrBtn == static_cast<uint8_t>(SHORT_PWRBTN::IGNORE)) {
    shortPwrBtn = static_cast<uint8_t>(SHORT_PWRBTN::STANDBY);
    needsResave = true;
  }
#elif defined(CROSSPOINT_PLUS_PORT)
  // A build that treated the Plus as non-ReadPico migrated saved Ignore
  // defaults to STANDBY and then reset them back to Ignore under revision 1,
  // leaving short power presses inert. Restore the shared Read Pico default
  // for those saves; later explicit choices are stamped with revision 2.
  const uint8_t shortPwrBtnRev = doc["shortPwrBtnDefaultRev"] | static_cast<uint8_t>(0);
  if (shortPwrBtnRev == 1 && shortPwrBtn == static_cast<uint8_t>(SHORT_PWRBTN::IGNORE)) {
    shortPwrBtn = static_cast<uint8_t>(SHORT_PWRBTN::STANDBY);
    needsResave = true;
  }
#endif

  if ((doc["fakeBoldVersion"] | static_cast<uint8_t>(0)) < FAKE_BOLD_VERSION) {
    if (doc["fakeBold"].is<uint8_t>()) {
      const uint8_t legacyFakeBold = doc["fakeBold"].as<uint8_t>();
      if (legacyFakeBold < LEGACY_FAKE_BOLD_MIGRATION.size()) {
        fakeBold = LEGACY_FAKE_BOLD_MIGRATION[legacyFakeBold];
      }
    }
    needsResave = true;
  }
  const auto indentSpaces = doc["paragraphIndentSpaces"];
  const bool hasSavedWidth = indentSpaces.is<int>();
  const int savedWidth = hasSavedWidth ? indentSpaces.as<int>() : 0;
  paragraphIndentSpaces = migrateParagraphIndentSpaces(hasSavedWidth, savedWidth);
  if (!hasSavedWidth || savedWidth < 0 || savedWidth > 5) needsResave = true;

  // Older files stored one combined touch mode under "touchReaderControls":
  // 0=off, 1=tap, 2=swipe, 3=inverted tap. Split it into the master toggle
  // plus the per-direction gesture pair (the generic loop above already folded
  // out-of-range toggle values back to the On default).
  if (doc["pageTurnGesture"].isNull() && doc["previousPageGesture"].isNull() &&
      doc["touchReaderControls"].is<uint8_t>()) {
    const uint8_t mode = doc["touchReaderControls"].as<uint8_t>();
    if (mode >= 1 && mode <= 3) {
      touchReaderControls = TOUCH_READER_ON;
      pageTurnGesture = mode == 1 ? TAP_ONLY : mode == 2 ? SWIPE_ONLY : INVERTED_TAP;
      previousPageGesture = pageTurnGesture;
      needsResave = true;
    }
  }

  // Reader tap zones. Saves written before this feature carry none of the keys:
  // keep LEGACY mode with the stock grid, so their reading surface is
  // byte-for-byte the old outer-thirds behaviour. A stored grid is validated
  // slot by slot (unknown values fall back to that slot's default). A save that
  // explicitly asks for CUSTOM without a grid is seeded from its gestures.
  const bool hasStoredTapZoneMode = !doc["tapZoneMode"].isNull();
  tapZoneMode = clamp(doc["tapZoneMode"] | static_cast<uint8_t>(TAP_ZONE_MODE_LEGACY), TAP_ZONE_MODE_COUNT,
                      static_cast<uint8_t>(TAP_ZONE_MODE_LEGACY));
  tapZonesCustomized = storedBoolFlag(doc["tapZonesCustomized"] | static_cast<uint8_t>(0));
  const bool hasTapZones = loadTapZoneArray(doc, "tapZones", tapZones, tapzones::kDefaultZones, tapzones::ACTION_COUNT);
  loadTapZoneArray(doc, "tapZonesLong", tapZonesLong, tapzones::kDefaultLongZones, tapzones::LONG_ACTION_COUNT);
  loadTapZoneArray(doc, "miniZones", miniZones, tapzones::kDefaultMiniZones, tapzones::ACTION_COUNT);
  // Saves written before tapZoneMode existed never recorded the selected mode.
  // A customized grid is the only evidence that the user chose CUSTOM, so
  // restore it instead of silently reverting to the legacy thirds at boot.
  if (!hasStoredTapZoneMode && tapZonesCustomized && hasTapZones && tapZoneMode == TAP_ZONE_MODE_LEGACY) {
    tapZoneMode = TAP_ZONE_MODE_CUSTOM;
    needsResave = true;
  }
  if (!hasTapZones && tapZoneMode == TAP_ZONE_MODE_CUSTOM) {
    const auto allowsTap = [](const uint8_t gesture) {
      return gesture == TAP_AND_SWIPE || gesture == TAP_ONLY || gesture == INVERTED_TAP;
    };
    tapzones::seedZones(tapZones, allowsTap(previousPageGesture), allowsTap(pageTurnGesture),
                        showReaderMenu == READER_MENU_TAP);
    needsResave = true;
  }

  if (doc["sleepTimeoutMinutes"].isNull() && !doc["sleepTimeout"].isNull()) {
    const uint8_t legacyValue =
        clamp(doc["sleepTimeout"] | (uint8_t)SLEEP_10_MIN, SLEEP_TIMEOUT_COUNT, (uint8_t)SLEEP_10_MIN);
    sleepTimeoutMinutes = sleepTimeoutEnumToMinutes(legacyValue);
    needsResave = true;
  }
  // Front button remap — managed by RemapFrontButtons sub-activity, not in SettingsList.
  // Boolean, so use storedBoolFlag() rather than the enum-style `clamp` above:
  // `clamp(value, 1, 0)` treats 1 as out of range and is why the one-shot hint
  // returned after every reboot.
  readerGestureHintSeen = storedBoolFlag(doc["readerGestureHintSeen"] | static_cast<uint8_t>(0));
  pdfWifiHintSeen = storedBoolFlag(doc["pdfWifiHintSeen"] | static_cast<uint8_t>(0));
  fastPageTurn = storedBoolFlag(doc["fastPageTurn"] | static_cast<uint8_t>(0));
  // Absent key means the DEFAULT, which is on -- see the field comment. Writing a
  // literal 0 here would quietly make the feature opt-in again for every existing
  // settings.json written before the key existed.
  pdfSmartLineMerge = storedBoolFlag(doc["pdfSmartLineMerge"] | kPdfSmartLineMergeDefault);
  pageTurnEffect = storedBoolFlag(doc["pageTurnEffect"] | static_cast<uint8_t>(0));
  frontButtonBack = clamp(doc["frontButtonBack"] | (uint8_t)FRONT_HW_BACK, FRONT_BUTTON_HARDWARE_COUNT, FRONT_HW_BACK);
  frontButtonConfirm =
      clamp(doc["frontButtonConfirm"] | (uint8_t)FRONT_HW_CONFIRM, FRONT_BUTTON_HARDWARE_COUNT, FRONT_HW_CONFIRM);
  frontButtonLeft = clamp(doc["frontButtonLeft"] | (uint8_t)FRONT_HW_LEFT, FRONT_BUTTON_HARDWARE_COUNT, FRONT_HW_LEFT);
  frontButtonRight =
      clamp(doc["frontButtonRight"] | (uint8_t)FRONT_HW_RIGHT, FRONT_BUTTON_HARDWARE_COUNT, FRONT_HW_RIGHT);
  validateFrontButtonMapping(s);
  bluetoothEnabled = clamp(doc["bluetoothEnabled"] | static_cast<uint8_t>(0), static_cast<uint8_t>(2), 0);
  bleKeyMap = {};
  const JsonArrayConst storedBleMap = doc["bleKeyMap"];
  if (storedBleMap.isNull()) {
    // No saved map at all (fresh install / pre-BLE upgrade): seed the standard
    // page-turn binds.
    bleKeyMap = bleinput::defaultMap();
  } else {
    for (const JsonObjectConst object : storedBleMap) {
      bleinput::appendValidated(bleKeyMap, object["k"] | static_cast<uint8_t>(0xFF),
                                object["v"] | static_cast<uint8_t>(0), object["b"] | static_cast<uint8_t>(0xFF));
    }
    // Older builds always wrote the array, often empty even when the user never
    // edited it. Without the version marker an empty map means "never
    // configured", so seed the defaults; once bleMapVersion exists an empty
    // map is an explicit user choice and stays empty.
    bool haveEntry = false;
    for (const auto& entry : bleKeyMap) {
      if (!bleinput::isEmpty(entry)) { haveEntry = true; break; }
    }
    if (!haveEntry && doc["bleMapVersion"].isNull()) {
      bleKeyMap = bleinput::defaultMap();
    }
  }
  hiddenAppsMask =
      doc["hiddenAppsMask"].isNull() ? appVisibility::DEFAULT_HIDDEN_APPS_MASK : doc["hiddenAppsMask"].as<uint32_t>();
  const uint8_t storedAppsCatalogVersion = doc["appsCatalogVersion"] | static_cast<uint8_t>(0);
  // Buddy was added at catalog version 1. Hide it exactly once during the
  // upgrade, then preserve the user's visibility choice on later boots.
  if (storedAppsCatalogVersion < APPS_CATALOG_VERSION) {
    hiddenAppsMask |= appVisibility::appBit(appVisibility::AppId::Buddy);
    needsResave = true;
  }
  appsCatalogVersion = APPS_CATALOG_VERSION;
  buddyClaimed = clamp(doc["buddyClaimed"] | static_cast<uint8_t>(0), static_cast<uint8_t>(2), static_cast<uint8_t>(0));

  // Reader font size — an actual point size since 1.5. Files written by 1.4 and
  // earlier hold the old SMALL/MEDIUM/LARGE/EXTRA_LARGE slot in 0..3; no font is
  // renderable at those sizes, so the range is unambiguous and folds to the
  // point sizes those slots used to mean. Drop this once 1.4 upgrades are done.
  uint8_t storedFontSize = doc["fontSize"] | DEFAULT_FONT_POINT_SIZE;
  if (storedFontSize <= LEGACY_FONT_SIZE_MAX) {
    storedFontSize = 12 + storedFontSize * 2;  // 0,1,2,3 -> 12,14,16,18
    needsResave = true;
  }
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
  // A settings file can come from a larger panel (or an older ladder). Bring
  // the stored point size into this board's derived range once at load, so the
  // panel and the reader never disagree about what size "34" means.
  const uint8_t deviceFontSize = readerClampPointSizeToDevice(storedFontSize);
  if (deviceFontSize != storedFontSize) needsResave = true;
  fontPointSize = deviceFontSize;
#else
  fontPointSize = storedFontSize;
#endif

  // Font family — uses dynamic getter/setter in SettingsList so the generic loop skips it.
  const uint8_t storedFontFamily = doc["fontFamily"] | (uint8_t)0;
  fontFamily = clamp(storedFontFamily, BUILTIN_FONT_COUNT, 0);
  // Home-button gestures are persisted manually (see toJson), not via the
  // base settings list loop.
  if (BoardConfig::hasHomeKey()) {
    homeButtonTapAction = clamp(static_cast<uint8_t>(doc["homeButtonTapAction"] | homeButtonTapAction),
                                static_cast<uint8_t>(HomeButtonAction::Count), homeButtonTapAction);
    homeButtonDoubleTapAction =
        clamp(static_cast<uint8_t>(doc["homeButtonDoubleTapAction"] | homeButtonDoubleTapAction),
              static_cast<uint8_t>(HomeButtonAction::Count), homeButtonDoubleTapAction);
    homeButtonLongPressAction =
        clamp(static_cast<uint8_t>(doc["homeButtonLongPressAction"] | homeButtonLongPressAction),
              static_cast<uint8_t>(HomeButtonAction::Count), homeButtonLongPressAction);
  }
  if (BoardConfig::hasHomeKey() && doc["homeButtonLongPressAction"].isNull() &&
      !doc["longPressMenuFunction"].isNull()) {
    static constexpr HomeButtonAction LEGACY[] = {HomeButtonAction::Sync, HomeButtonAction::Ignore,
                                                  HomeButtonAction::Bookmark, HomeButtonAction::Dictionary,
                                                  HomeButtonAction::ReaderMenu};
    if (s.longPressMenuFunction < sizeof(LEGACY) / sizeof(LEGACY[0])) {
      s.homeButtonLongPressAction = static_cast<uint8_t>(LEGACY[s.longPressMenuFunction]);
      needsResave = true;
    }
  }

  // SD card font family name — not in SettingsList, load manually
  const char* sfn = doc["sdFontFamilyName"] | "";
  strncpy(sdFontFamilyName, sfn, sizeof(sdFontFamilyName) - 1);
  sdFontFamilyName[sizeof(sdFontFamilyName) - 1] = '\0';
  sdFontFlashPreload =
      clamp(static_cast<uint8_t>(doc["sdFontFlashPreload"] | 0), static_cast<uint8_t>(2), static_cast<uint8_t>(0));
  if (storedFontFamily == LEGACY_OPENDYSLEXIC && sdFontFamilyName[0] == '\0') {
    fontFamily = NOTOSERIF;
    strncpy(sdFontFamilyName, "OpenDyslexic", sizeof(sdFontFamilyName) - 1);
    sdFontFamilyName[sizeof(sdFontFamilyName) - 1] = '\0';
    needsResave = true;
  } else if (storedFontFamily >= BUILTIN_FONT_COUNT) {
    needsResave = true;
  }
  if (sdFontFamilyName[0] == '\0' && fontFamily != NOTOSANS) {
    fontFamily = NOTOSANS;
    needsResave = true;
  }
  // Dictionary folder name — uses dynamic getter/setter in SettingsList, load manually
  copyToField(dictionaryName, doc["dictionaryName"] | "", sizeof(dictionaryName));
  otaNightlyEnabled =
      clamp(static_cast<uint8_t>(doc["otaNightlyEnabled"] | 0), static_cast<uint8_t>(2), static_cast<uint8_t>(0));

  // Language -- stored as code string for stability across enum reorders.
  if (doc["language"].is<const char*>()) {
    language = static_cast<uint8_t>(I18n::languageFromCode(doc["language"].as<const char*>()));
  }

  // Migrate the split-build region marker before enforcing the current rule
  // that UI language and service region move together.
  const char* langSku = doc["langSku"] | "";
  const uint8_t storedProfile = doc["contentProfile"].is<uint8_t>() ? doc["contentProfile"].as<uint8_t>() : UINT8_MAX;
  if (storedProfile <= static_cast<uint8_t>(ContentProfile::China)) {
    contentProfile = static_cast<ContentProfile>(storedProfile);
  } else {
    if (strcmp(langSku, "cn") == 0) {
      contentProfile = ContentProfile::China;
    } else if (strcmp(langSku, "global") == 0) {
      contentProfile = ContentProfile::Global;
    } else {
      contentProfile =
          static_cast<Language>(language) == Language::ZH_CN ? ContentProfile::China : ContentProfile::Global;
    }
    needsResave = true;
  }
  if (!I18n::isLanguageAvailable(static_cast<Language>(language))) {
    language = defaultLanguageIndex();
    needsResave = true;
  }
  if (contentProfile != contentProfileForLanguage(static_cast<Language>(language))) {
    applyLanguageSelection(language);
    needsResave = true;
  }
  onboardingVersion = doc["onboardingVersion"].is<uint8_t>() ? doc["onboardingVersion"].as<uint8_t>() : 0;

  // Absent means unconfigured, which is the default.
  if (doc["keyboardLayouts"].is<uint16_t>()) {
    keyboardLayouts = doc["keyboardLayouts"].as<uint16_t>();
  }

  // Frontlight probe revision. Rev 1 probes ran at 50 % brightness with an
  // 8 mA threshold; at the vendor's 10 % PWM ceiling that never saw a real
  // pair and persisted "absent", which hid the frontlight control. Re-arm the
  // one-shot probe instead of trusting a result the old algorithm produced.
  frontlightProbeRev = static_cast<uint8_t>(doc["frontlightProbeRev"] | 0);
  if (frontlightProbeRev < 2) {
    frontlightProbeRev = 2;
    frontlightPresent = 1;
    frontlightProbed = 0;
    needsResave = true;
  }

  if (needsResave) {
    LOG_DBG("CPS", "Resaving settings to update format");
    requestResave();
  }

  LOG_DBG("CPS", "Settings loaded from file");

  return true;
}

bool CrossPointSettings::loadFromFile() {
  if (Storage.exists(getFilePath()) && PersistableStore<CrossPointSettings>::loadFromFile()) {
    migrateLanguageBinaryFile();
    return true;
  }

  if (Storage.exists(SETTINGS_FILE_BIN) && loadFromBinaryFile()) {
    migrateLanguageBinaryFile();
    if (saveToFile()) {
      Storage.rename(SETTINGS_FILE_BIN, SETTINGS_FILE_BAK);
      LOG_DBG("CPS", "Migrated settings.bin to settings.json");
      return true;
    }
    LOG_ERR("CPS", "Failed to save migrated settings to JSON");
    return false;
  }

  // No settings file: an old standalone language selection can still be migrated.
  return migrateLanguageBinaryFile();
}

bool CrossPointSettings::migrateLanguageBinaryFile() {
  // V1_LANGUAGES / V1_LANGUAGE_COUNT are emitted by gen_i18n.py with the
  // frozen enum order from the original binary format.
  if (!Storage.exists(LANG_FILE_BIN)) return false;

  HalFile file;
  if (!Storage.openFileForRead("CPS", LANG_FILE_BIN, file)) return false;

  uint8_t version = 0;
  uint8_t oldIndex = 0;
  if (!serialization::readPod(file, version) || version != 1 || !serialization::readPod(file, oldIndex) ||
      oldIndex >= V1_LANGUAGE_COUNT) {
    LOG_ERR("CPS", "Invalid or truncated language.bin");
    return false;
  }

  applyLanguageSelection(static_cast<uint8_t>(V1_LANGUAGES[oldIndex]));
  Storage.rename(LANG_FILE_BIN, LANG_FILE_BAK);
  saveToFile();
  LOG_DBG("CPS", "Migrated language.bin into settings.json");
  return true;
}

bool CrossPointSettings::loadFromBinaryFile() {
  HalFile inputFile;
  if (!Storage.openFileForRead("CPS", SETTINGS_FILE_BIN, inputFile)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(storeMutex);

  uint8_t version = 0;
  if (!serialization::readPod(inputFile, version) || version != SETTINGS_FILE_VERSION) {
    LOG_ERR("CPS", "Deserialization failed: Unknown version %u", version);
    fault::raise(fault::Code::StateVersionUnknown, version);
    return false;
  }

  uint8_t fileSettingsCount = 0;
  constexpr size_t LEGACY_SETTING_COUNT = 28;
  std::array<uint8_t, LEGACY_SETTING_COUNT> values{};
  if (!serialization::readPod(inputFile, fileSettingsCount) || fileSettingsCount > values.size()) {
    LOG_ERR("CPS", "Deserialization failed: Invalid settings count %u", fileSettingsCount);
    fault::raise(fault::Code::StateVersionUnknown, fileSettingsCount);
    return false;
  }
  for (uint8_t i = 0; i < fileSettingsCount; i++) {
    if (!serialization::readPod(inputFile, values[i])) {
      LOG_ERR("CPS", "Deserialization failed: Truncated setting %u", i);
      return false;
    }
  }

  auto value = [&](const size_t index, const uint8_t current) {
    return index < fileSettingsCount ? values[index] : current;
  };
  auto validated = [&](const size_t index, const uint8_t current, const uint8_t maxValue) {
    const uint8_t next = value(index, current);
    return next < maxValue ? next : current;
  };

  sleepScreen = validated(0, sleepScreen, SLEEP_SCREEN_MODE_COUNT);
  deepSleepStyle = deepStyleFromLegacySleepScreen(sleepScreen);
  extraParagraphSpacing = value(1, extraParagraphSpacing);
  shortPwrBtn = validated(2, shortPwrBtn, SHORT_PWRBTN_COUNT);
  statusBar = validated(3, statusBar, STATUS_BAR_MODE_COUNT);
  orientation = validated(4, orientation, ORIENTATION_COUNT);
  frontButtonLayout = validated(5, frontButtonLayout, FRONT_BUTTON_LAYOUT_COUNT);
  sideButtonLayout = validated(6, sideButtonLayout, SIDE_BUTTON_LAYOUT_COUNT);
  if (fileSettingsCount > 7) {
    const uint8_t legacyFontFamily = values[7];
    if (legacyFontFamily < BUILTIN_FONT_COUNT) {
      fontFamily = legacyFontFamily;
    } else if (legacyFontFamily == LEGACY_OPENDYSLEXIC) {
      fontFamily = NOTOSERIF;
      copyToField(sdFontFamilyName, "OpenDyslexic", sizeof(sdFontFamilyName));
    }
  }
  if (fileSettingsCount > 8) {
    const uint8_t legacyFontSize = validated(8, 1, LEGACY_FONT_SIZE_MAX + 1);
    fontPointSize = 12 + legacyFontSize * 2;
  }
  lineSpacing = validated(9, lineSpacing, LINE_COMPRESSION_COUNT);
  paragraphAlignment = validated(10, paragraphAlignment, PARAGRAPH_ALIGNMENT_COUNT);
  if (fileSettingsCount > 11) {
    sleepTimeoutMinutes = sleepTimeoutEnumToMinutes(validated(11, SLEEP_10_MIN, SLEEP_TIMEOUT_COUNT));
  }
  refreshFrequency = validated(12, refreshFrequency, REFRESH_FREQUENCY_COUNT);
  screenMargin = value(13, screenMargin);
  sleepScreenCoverMode = validated(14, sleepScreenCoverMode, SLEEP_SCREEN_COVER_MODE_COUNT);
  textAntiAliasing = value(15, textAntiAliasing);
  hideBatteryPercentage = validated(16, hideBatteryPercentage, HIDE_BATTERY_PERCENTAGE_COUNT);
  longPressButtonBehavior = validated(17, longPressButtonBehavior, LONG_PRESS_BUTTON_BEHAVIOR_COUNT);
  hyphenationEnabled = value(18, hyphenationEnabled);
  sleepScreenCoverFilter = validated(19, sleepScreenCoverFilter, SLEEP_SCREEN_COVER_FILTER_COUNT);
  uiTheme = value(20, uiTheme);
  if (uiTheme >= UI_THEME_COUNT) uiTheme = CPY;  // 2026-10-16: legacy theme ids all migrate to CPY
  frontButtonBack = validated(21, frontButtonBack, FRONT_BUTTON_HARDWARE_COUNT);
  frontButtonConfirm = validated(22, frontButtonConfirm, FRONT_BUTTON_HARDWARE_COUNT);
  frontButtonLeft = validated(23, frontButtonLeft, FRONT_BUTTON_HARDWARE_COUNT);
  frontButtonRight = validated(24, frontButtonRight, FRONT_BUTTON_HARDWARE_COUNT);
  fadingFix = value(25, fadingFix);
  embeddedStyle = value(26, embeddedStyle);
  frontButtonFollowOrientation = value(27, frontButtonFollowOrientation);

  if (fileSettingsCount >= 25) {
    validateFrontButtonMapping(*this);
  } else {
    applyLegacyFrontButtonLayout(*this);
  }
  applyLegacyStatusBarSettings(*this);

  LOG_DBG("CPS", "Settings loaded from binary file");
  return true;
}

CrossPointSettings::StatusBarSpec CrossPointSettings::statusBarSpec() const {
  StatusBarSpec spec;
  spec.showChapterPageCount = statusBarChapterPageCount != 0;
  spec.showBookProgressPercent = statusBarBookProgressPercentage != 0;
  spec.titleMode = statusBarTitle;
  spec.showBattery = statusBarBattery != 0;
  spec.showBatteryPercent = hideBatteryPercentage == HIDE_NEVER;
  spec.clockMode = statusBarClock;
  spec.clock12h = clockFormat == 1;
  spec.progressBarMode = statusBarProgressBar;
  spec.progressBarHeightPx =
      statusBarProgressBar != HIDE_PROGRESS ? static_cast<uint8_t>((statusBarProgressBarThickness + 1) * 2) : 0;
  spec.xtcMode = xtcStatusBarMode;
  return spec;
}

ReaderRenderSpec CrossPointSettings::readerRenderSpec(const uint16_t viewportWidth,
                                                      const uint16_t viewportHeight) const {
  ReaderRenderSpec spec;
  spec.fontId = getReaderFontId();
  spec.lineCompression = getReaderLineCompression();
  spec.extraParagraphSpacing = extraParagraphSpacing;
  spec.firstLineIndent = firstLineIndent;
  spec.firstLineIndentPx = firstLineIndentPx;
  spec.verticalText = verticalText;
  spec.paragraphIndentSpaces = paragraphIndentSpaces;
  spec.characterSpacing = getCharacterSpacing();
  spec.wordSpacingPercent = wordSpacing;
  spec.paragraphAlignment = paragraphAlignment;
  // Vertical layout has no "bottom" to align to: the parser lays columns out in
  // a rotated frame and PageLine::yPos is the position along the writing
  // direction, so shifting it would slide whole columns. Ignore the toggle there
  // (the Layout tab hides the row in vertical mode) rather than touching the
  // vertical render path.
  spec.verticalBottomAlign = verticalBottomAlign != 0 && verticalText == 0;
  spec.viewportWidth = viewportWidth;
  spec.viewportHeight = viewportHeight;
  spec.hyphenationEnabled = hyphenationEnabled != 0;
  spec.embeddedStyle = embeddedStyle != 0;
  // Black & White shares Display's layout, so switching between them keeps the
  // section cache; only the page render treats it differently.
  spec.imageRendering =
      imageRendering == IMAGES_DISPLAY_BW ? static_cast<uint8_t>(IMAGES_DISPLAY) : imageRendering;
  spec.focusReadingEnabled = focusReadingEnabled != 0;
  return spec;
}

float CrossPointSettings::getReaderLineCompression() const {
  // SD card and vector fonts get a wider scale than the built-ins: their
  // faces carry their own (often generous) natural line height, so the old
  // Bookerly-tuned 1.1/1.2 steps were visually near-indistinguishable. At
  // 12pt in portrait (~760px viewport) this scale spans ~26/24/19/15 lines
  // per page — each step reads as a clearly different density.
  float factor = 1.0f;
  if (sdFontFamilyName[0] != '\0') {
    switch (lineSpacing) {
      case TIGHT:
        factor = 0.95f;
        break;
      case WIDE:
        factor = 1.3f;
        break;
      case EXTRA_WIDE:
        factor = 1.6f;
        break;
      case NORMAL:
      default:
        factor = 1.0f;
        break;
    }
  } else {
    switch (fontFamily) {
      case NOTOSANS:
        switch (lineSpacing) {
          case TIGHT:
            factor = 0.90f;
            break;
          case WIDE:
            factor = 1.0f;
            break;
          case EXTRA_WIDE:
            factor = 1.05f;
            break;
          case NORMAL:
          default:
            factor = 0.95f;
            break;
        }
        break;
      case NOTOSERIF:
      default:
        switch (lineSpacing) {
          case TIGHT:
            factor = 0.95f;
            break;
          case WIDE:
            factor = 1.1f;
            break;
          case EXTRA_WIDE:
            factor = 1.2f;
            break;
          case NORMAL:
          default:
            factor = 1.0f;
            break;
        }
        break;
    }
  }
  // An explicit percentage wins over the level/family factors; 0 keeps them.
  return reader_line_spacing::resolve(factor, readerLineSpacingPercent);
}

unsigned long CrossPointSettings::getSleepTimeoutMs() const {
  if (sleepTimeoutMinutes >= SLEEP_TIMEOUT_NEVER_MINUTES) return 0UL;
  const uint8_t minutes =
      std::clamp(sleepTimeoutMinutes, MIN_SLEEP_TIMEOUT_MINUTES, static_cast<uint8_t>(SLEEP_TIMEOUT_NEVER_MINUTES - 1));
  return static_cast<unsigned long>(minutes) * 60UL * 1000UL;
}

unsigned long CrossPointSettings::getIdleShutdownMs() const {
  // 0 = disabled. The SettingsList range caps this at 180; clamp anyway so a
  // hand-edited settings.json cannot ask for a multi-hour overflow.
  const uint8_t minutes = idleShutdownMinutes > 180 ? 180 : idleShutdownMinutes;
  return static_cast<unsigned long>(minutes) * 60UL * 1000UL;
}

uint64_t CrossPointSettings::getDailyGoalMs() const {
  switch (dailyGoalTarget) {
    case DAILY_GOAL_15_MIN:
      return 15ULL * 60ULL * 1000ULL;
    case DAILY_GOAL_30_MIN:
    default:
      return 30ULL * 60ULL * 1000ULL;
    case DAILY_GOAL_45_MIN:
      return 45ULL * 60ULL * 1000ULL;
    case DAILY_GOAL_60_MIN:
      return 60ULL * 60ULL * 1000ULL;
  }
}

int CrossPointSettings::getRefreshFrequency() const {
  if (!periodicFullRefresh) {
    // The counter counts down from here and never reaches the threshold, so no
    // page is ever promoted by the cadence. Chapter starts still ask for a clean
    // through the same counter; ReaderRefresh demotes those too while this is off.
    return std::numeric_limits<int>::max();
  }
  return readerRefreshPages > 0 ? readerRefreshPages : 15;
}

uint8_t CrossPointSettings::getUiRefreshInterval() const {
  // The UI counter counts pushes (a settings flip and a standby face tick each
  // count once). The UI sweep is never disabled: a local clean over the dirty
  // union is what a sweep now costs, and skipping it entirely would let the
  // chrome drift. Scale it from the reader interval, clamped to the historic
  // range (Standard = 15 pages -> 6 pushes).
  // Independent of the reader toggle: the UI sweep with local clean on is a rect
  // clean, not a flash, and the chrome still needs a periodic reset. Standard
  // (15 pages) keeps the historic 6 pushes.
  const int pushes = (static_cast<int>(readerRefreshPages) * 2 + 4) / 5;
  if (pushes < 2) return 2;
  if (pushes > 16) return 16;
  return static_cast<uint8_t>(pushes);
}

void CrossPointSettings::clearSdFontFamily() {
  sdFontFamilyName[0] = '\0';
  sdFontFlashPreload = 0;
  fontFamily = NOTOSANS;
#ifndef CROSSMUX_UI_PROFILE_HIGH_DPI
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
  fontPointSize = readerClampPointSizeToDevice(fontPointSize);
#else
  fontPointSize =
      snapToNearestPointSize(BUILTIN_READER_POINT_SIZES, std::size(BUILTIN_READER_POINT_SIZES), fontPointSize);
#endif
#endif
  saveToFile();
}

void CrossPointSettings::useBuiltinReaderFontAt(const uint8_t pointSize) {
  sdFontFamilyName[0] = '\0';
  sdFontFlashPreload = 0;
  fontFamily = NOTOSANS;
  // Stored sizes can come from an older family (e.g. 15pt) that is not on the
  // current built-in ladder, or from a larger panel. Snap once here so a
  // fallback never asks the pack for a face it will not register.
  fontPointSize = readerClampPointSizeToDevice(pointSize);
}

int CrossPointSettings::getReaderFontId() const {
  // A book that carries a loadable embedded font overrides the settings font for
  // its reading session (A5). Cleared on reader exit, so this is book-scoped.
  if (readerFontOverrideId != 0) return readerFontOverrideId;

  // Check SD card font first
  if (sdFontFamilyName[0] != '\0' && sdFontIdResolver) {
    int id = sdFontIdResolver(sdFontResolverCtx, sdFontFamilyName, fontPointSize);
    if (id != 0) return id;
    // Fall through to built-in if SD font not found
  }

  // A built-in family only exists at BUILTIN_READER_POINT_SIZES, so a size
  // carried over from an SD family may not be one of them. ensureLoaded()
  // normally persists the snap; snap again here (without allocating — this runs
  // in the page render loop) so rendering is correct even before it has run.
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
  const uint8_t pt = readerClampPointSizeToDevice(fontPointSize);
#else
  const uint8_t pt =
      snapToNearestPointSize(BUILTIN_READER_POINT_SIZES, std::size(BUILTIN_READER_POINT_SIZES), fontPointSize);
#endif
#if !defined(CROSSPOINT_SYSTEM_FONT_PACK)
  // The bitmap profile has one built-in reader size; the pack registers every
  // size, so the size setting must keep working there.
  if (UiHighDpiProfile::enabled) return UiHighDpiProfile::reader12FontId;
#endif
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
  // The pack registers one face per point size under this id, including the
  // sizes above 18pt that the old bitmap profile never exposed. The family
  // setting only chooses an SD face; the pack's single family is used here.
  return CJK_READER_SIZE_FONT_ID(pt);
#else
  const bool sans = (fontFamily == NOTOSANS);
  switch (pt) {
    case 12:
      return sans ? NOTOSANS_12_FONT_ID : NOTOSERIF_12_FONT_ID;
    case 16:
      return sans ? NOTOSANS_16_FONT_ID : NOTOSERIF_16_FONT_ID;
    case 18:
      return sans ? NOTOSANS_18_FONT_ID : NOTOSERIF_18_FONT_ID;
    case 14:
    default:
      return sans ? NOTOSANS_14_FONT_ID : NOTOSERIF_14_FONT_ID;
  }
#endif
}
