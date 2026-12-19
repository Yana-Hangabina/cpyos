#pragma once

#include <BoardConfig.h>
#include <HalClock.h>
#include <HalFrontlight.h>
#include <HalTiltSensor.h>
#include <I18n.h>
#include <Logging.h>
#include <SdCardFontRegistry.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "HomeButtonSettings.h"
#include "KOReaderCredentialStore.h"
#include "ReaderFontSizes.h"
#include "ReaderLineSpacing.h"
#include "SdCardFontSystem.h"
#include "activities/settings/SettingsActivity.h"
#include "components/UITheme.h"
#include "util/DictionaryRegistry.h"

// Build the font family setting dynamically. SD-card rows follow whichever
// built-in rows are visible in this firmware.
inline SettingInfo buildFontFamilySetting(const SdCardFontRegistry* registry) {
  std::vector<StrId> enumValues;
#ifdef ENABLE_CHINESE_VERSION
  if (!registry || !registry->findFamily(SdCardFontSystem::COMPLETE_CHINESE_NOTO_SANS_FAMILY)) {
    enumValues.push_back(StrId::STR_NOTO_SANS);
  }
#else
  enumValues = {StrId::STR_NOTO_SERIF, StrId::STR_NOTO_SANS};
#endif
  const int builtinOptionCount = static_cast<int>(enumValues.size());

  SettingInfo s;
  s.nameId = StrId::STR_FONT_FAMILY;
  s.type = SettingType::ENUM;
  s.key = "fontFamily";
  s.category = StrId::STR_CAT_READER;
  s.inTextSettings = true;  // matches the static font-family entry it replaces

  if (registry && registry->getFamilyCount() > 0) {
    const auto& families = registry->getFamilies();
    s.enumStringValues.reserve(builtinOptionCount + families.size());
    for (const StrId value : enumValues) s.enumStringValues.push_back(I18N.get(value));
    // 矢量字体（.ttf/.otf/.ttc）是运行时光栅化的，任意字号都能显示；其余是预烤好的
    // .cpfont 字集。给矢量家族加个标记，让字体选择器一眼看出哪个是哪种。
    //
    // 这只影响显示：持久化的是选项下标，而且下面 valueGetter 是按 families[i].name
    // 匹配的，不是按这个字符串 —— 所以追加标记不可能改变存进去的值。
    // / Vector families (.ttf/.otf/.ttc) are rasterized at runtime and can be shown at any
    // size; the rest are pre-rasterized .cpfont sets. Tag the vector ones so the picker says
    // which is which. Display only -- what gets persisted is the option index, and
    // valueGetter below matches on families[i].name rather than on this string, so
    // appending a marker cannot change the stored value.
    std::transform(families.begin(), families.end(), std::back_inserter(s.enumStringValues),
                   [](const SdCardFontFamilyInfo& f) {
                     // Tag follows the file's real extension (TTF/OTF/TTC); the
                     // generic vector tag is only a fallback. An .otf is not a TTF.
                     const char* tag = f.formatTag();
                     return f.vector ? f.name + "  " + (tag ? tag : I18N.get(StrId::STR_VECTOR_FONT_TAG)) : f.name;
                   });
  } else {
    s.enumValues = std::move(enumValues);
  }

  // The global SdCardFontSystem owns the registry for the lifetime of every
  // settings consumer, so referencing it avoids duplicating every family name.
  s.valueGetter = [registry, builtinOptionCount]() -> uint8_t {
    // If an SD card font is selected, find its index
    if (registry && SETTINGS.sdFontFamilyName[0] != '\0') {
      const auto& families = registry->getFamilies();
      for (int i = 0; i < static_cast<int>(families.size()); i++) {
        if (families[i].name == SETTINGS.sdFontFamilyName) {
          return static_cast<uint8_t>(builtinOptionCount + i);
        }
      }
      // SD font name not found in registry — fall through to built-in
    }
#ifdef ENABLE_CHINESE_VERSION
    return 0;
#else
    return SETTINGS.fontFamily < CrossPointSettings::BUILTIN_FONT_COUNT ? SETTINGS.fontFamily : 0;
#endif
  };

  s.valueSetter = [registry, builtinOptionCount](uint8_t v) {
    if (v < builtinOptionCount) {
#ifdef ENABLE_CHINESE_VERSION
      SETTINGS.fontFamily = CrossPointSettings::NOTOSANS;
#else
      SETTINGS.fontFamily = v;
#endif
      SETTINGS.sdFontFamilyName[0] = '\0';
      SETTINGS.sdFontFlashPreload = 0;
    } else if (registry) {
      int sdIdx = v - builtinOptionCount;
      const auto& families = registry->getFamilies();
      if (sdIdx < static_cast<int>(families.size())) {
        strncpy(SETTINGS.sdFontFamilyName, families[sdIdx].name.c_str(), sizeof(SETTINGS.sdFontFamilyName) - 1);
        SETTINGS.sdFontFamilyName[sizeof(SETTINGS.sdFontFamilyName) - 1] = '\0';
        SETTINGS.sdFontFlashPreload = 0;
      }
    }
  };

  return s;
}

// Build the font size setting dynamically: the options are the point sizes the
// active family actually ships, so an SD family built at 10/12/14 offers three
// sizes and a family built at 8..18 offers six. The selected point size persists
// in SETTINGS.fontPointSize (saved/loaded manually in CrossPointSettings::
// toJson/fromJson — the generic loop skips dynamic entries), while the ENUM
// contract shared with the web UI stays index-based.
inline SettingInfo buildFontSizeSetting(const SdCardFontRegistry* registry) {
  // Captured by copy: getSettingsList() returns by value and the lambdas outlive
  // this call, so they must not reference the registry.
  const std::vector<uint8_t> sizes = readerFontPointSizes(registry, SETTINGS.sdFontFamilyName);

  // "pt" is deliberately not translated — see the matching note in
  // TextSettingsActivity::rebuildSizeList().
  std::vector<std::string> labels;
  labels.reserve(sizes.size());
  for (const uint8_t pt : sizes) {
    const bool native = readerFontPointSizeIsNative(registry, SETTINGS.sdFontFamilyName, pt);
    labels.push_back(std::to_string(pt) + " pt" + (native ? "" : tr(STR_FONT_SYSTEM_SUFFIX)));
  }

  SettingInfo s;
  s.nameId = StrId::STR_FONT_SIZE;
  s.type = SettingType::ENUM;
  s.enumStringValues = std::move(labels);
  s.key = "fontSize";
  s.category = StrId::STR_CAT_READER;
  s.inTextSettings = true;  // matches the static font-size entry it replaces

  s.valueGetter = [sizes]() -> uint8_t {
    const uint8_t pt = snapToNearestPointSize(sizes, SETTINGS.fontPointSize);
    for (int i = 0; i < static_cast<int>(sizes.size()); i++) {
      if (sizes[i] == pt) return static_cast<uint8_t>(i);
    }
    return 0;
  };

  s.valueSetter = [sizes, registry](uint8_t v) {
    if (v >= sizes.size()) return;
    const uint8_t pt = sizes[v];
    if (registry && !readerFontPointSizeIsNative(registry, SETTINGS.sdFontFamilyName, pt)) {
      // A fixed .cpfont ships no such bitmap; keep the requested size and move
      // the body to the built-in scalable face instead of snapping down.
      SETTINGS.useBuiltinReaderFontAt(pt);
    } else {
      SETTINGS.fontPointSize = pt;
    }
  };

  return s;
}

// Build the dictionary selection setting dynamically from the folders discovered
// under /dictionaries. "None" plus one option per dictionary; the selected folder
// name persists in SETTINGS.dictionaryName (saved/loaded manually in
// CrossPointSettings::toJson/fromJson — the generic loop skips dynamic entries).
inline SettingInfo buildDictionarySetting(const std::vector<DictionaryEntry>& dictionaries) {
  std::vector<std::string> folderNames;
  folderNames.reserve(dictionaries.size());
  std::transform(dictionaries.begin(), dictionaries.end(), std::back_inserter(folderNames),
                 [](const DictionaryEntry& d) { return d.name; });

  SettingInfo s;
  s.nameId = StrId::STR_DICTIONARY;
  s.key = "dictionaryName";  // web settings API; persisted by name, not by the generic loop
  s.type = SettingType::ENUM;
  s.enumStringValues.reserve(folderNames.size() + 1);
  s.enumStringValues.push_back(I18N.get(StrId::STR_NONE_OPT));
  s.enumStringValues.insert(s.enumStringValues.end(), folderNames.begin(), folderNames.end());
  s.category = StrId::STR_CAT_READER;

  s.valueGetter = [folderNames]() -> uint8_t {
    for (size_t i = 0; i < folderNames.size(); i++) {
      // Compare within the settings field capacity: an over-long folder name is
      // stored truncated, and must still match its list entry.
      if (strncmp(folderNames[i].c_str(), SETTINGS.dictionaryName, sizeof(SETTINGS.dictionaryName) - 1) == 0) {
        return static_cast<uint8_t>(i + 1);
      }
    }
    return 0;  // "None", also when the stored folder no longer exists
  };

  s.valueSetter = [folderNames](uint8_t v) {
    if (v == 0 || v > folderNames.size()) {
      SETTINGS.dictionaryName[0] = '\0';
      return;
    }
    strncpy(SETTINGS.dictionaryName, folderNames[v - 1].c_str(), sizeof(SETTINGS.dictionaryName) - 1);
    SETTINGS.dictionaryName[sizeof(SETTINGS.dictionaryName) - 1] = '\0';
  };

  return s;
}

inline std::vector<StrId> buildLongPressMenuValues() {
  static constexpr StrId VALUES[] = {StrId::STR_KOSYNC, StrId::STR_DISABLED, StrId::STR_BOOKMARK_OPTION,
                                     StrId::STR_DICTIONARY, StrId::STR_READER_MENU};
  const size_t count = BoardConfig::hasHomeKey() ? std::size(VALUES) : std::size(VALUES) - 1;
  return {VALUES, VALUES + count};
}

// Shared settings list used by both the device settings UI and the web settings API.
// Each entry has a key (for JSON API) and category (for grouping).
// ACTION-type entries and entries without a key are device-only.
//
// --- Table invariants (upstream c7996b9f / 35dccb87 / e9635421) ---------------
// This is the one copy of the table that stays resident for the whole session, so
// the vector below is reserved exactly: growing it would reallocate at double
// capacity (a second ~16 KB block on the ESP32-C3, where SettingInfo is 144 B and
// usable RAM is ~380 KB) and, because the firmware is built with -fno-exceptions,
// an allocation failure there calls abort().
//
//  1. No append below may carry more than kMaxSettingsBatchRows entries. Four
//     SettingInfo temporaries is the most the C3 stack may hold at once; recheck
//     the ELF frames if SettingInfo grows. test/settings_api/test_settings_api_keys.py
//     counts every batch and rejects one that is over the cap.
//  2. entryCount below must equal the number of rows appended, capability guards
//     included. SettingInfo holds std::function/vector members, so the rows cannot
//     be evaluated in a constant expression and the count cannot be a
//     static_assert over the rows themselves. It is pinned in two places instead:
//     the SettingsApiKeys host test re-preprocesses this file for every capability
//     combination and compiles static_assert(entryCount == <counted rows>), and the
//     exactness tripwire after the last batch turns a mismatch into a boot-time
//     error on any board the test matrix does not model. Add a row => move the
//     count in the same edit, and say in the guard why the number moved.
// -----------------------------------------------------------------------------
inline constexpr size_t kMaxSettingsBatchRows = 4;

inline const std::vector<SettingInfo>& getBaseSettingsList() {
  static const std::vector<SettingInfo> baseList = [] {
    // Enum settings are persisted as numeric values. Assign these labels by enum
    // value so a reordered menu or enum cannot silently swap their behavior.
    // Standby/light/deep sleep content styles. Polarity is not an option here:
    // the global dark mode (screenInverted) decides it for every style.
    const std::vector<StrId> standbyStyleValues = {
        StrId::STR_FACE_DUCK_SLEEP,
        StrId::STR_FACE_SLOPPY_CLOCK,
        StrId::STR_FACE_CHINESE_CALENDAR,
        StrId::STR_CUSTOM_IMAGE,
    };
    const std::vector<StrId> lightSleepStyleValues = {
        StrId::STR_LIGHT_SLEEP_DUCK_STATIC,
        StrId::STR_LIGHT_SLEEP_FOLLOW,
        StrId::STR_CUSTOM_IMAGE,
    };
    const std::vector<StrId> deepSleepStyleValues = {
        StrId::STR_DEEP_SLEEP_NIGHT,
        StrId::STR_CUSTOM_IMAGE,
        StrId::STR_COVER,
        StrId::STR_QUICK_RESUME,
        StrId::STR_TRANSPARENT,
        StrId::STR_NONE_OPT,
        StrId::STR_COVER_TRANSPARENT,
    };

    std::vector<StrId> statusBarClockValues(CrossPointSettings::STATUS_BAR_CLOCK_MODE_COUNT);
    statusBarClockValues[CrossPointSettings::STATUS_BAR_CLOCK_HIDE] = StrId::STR_HIDE;
    statusBarClockValues[CrossPointSettings::STATUS_BAR_CLOCK_RIGHT] = StrId::STR_DIR_RIGHT;
    statusBarClockValues[CrossPointSettings::STATUS_BAR_CLOCK_LEFT] = StrId::STR_DIR_LEFT;

    std::vector<SettingInfo> v;
    // Rows appended by the batches below (see invariant 2 above the function).
    // 109 is every unconditional row (the diagnostics ACTION row included);
    // guards add one row per row they enable:
    //   !CROSSPOINT_PORT_NO_DEEP_SLEEP_SCREENS  deep-sleep style + image rows
    //   FREEINK_CAP_FRONTLIGHT          restore light on wake
    //   CROSSPOINT_FONT_PACK_EMBEDDED   UI font scale
    //   CROSSPOINT_CAP_SOUND_FEEDBACK   sound feedback
    //   FREEINK_CAP_HAPTIC              haptic feedback
    //   FREEINK_CAP_WARMLIGHT           frontlight warmth
    //   FREEINK_DEVICE_READPICO         page turn effect + fast page turn
    //   CROSSPOINT_CAP_BUZZER_FEEDBACK  buzzer source + pitch + strength
    //   CROSSPOINT_PLUS_PORT            Bluetooth audio action
    constexpr size_t entryCount = 109
#if !defined(CROSSPOINT_PORT_NO_DEEP_SLEEP_SCREENS)
                                  + 2
#endif
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
                                  + 1
#endif
#if FREEINK_CAP_FRONTLIGHT
                                  + 1
#endif
#if defined(CROSSPOINT_FONT_PACK_EMBEDDED)
                                  + 1
#endif
#if CROSSPOINT_CAP_SOUND_FEEDBACK
                                  + 1
#endif
#if FREEINK_CAP_HAPTIC
                                  + 1
#endif
#if FREEINK_CAP_WARMLIGHT
                                  + 1
#endif
#if FREEINK_DEVICE_READPICO && !defined(CROSSPOINT_PORT_NO_WATER_TURN)
                                  + 2
#endif
#if CROSSPOINT_CAP_BUZZER_FEEDBACK
                                  + 3
#endif
#if defined(CROSSMUX_UI_PROFILE_HIGH_DPI)
                                  + 1
#endif
#if defined(CROSSPOINT_PLUS_PORT)
                                  + 1
#endif
        ;
    // Four-entry batches bound C3 stack use; recheck ELF frames when SettingInfo grows.
    v.reserve(entryCount + 8);
    // clang-format off
    // Display rows are ordered by the group they land in (see groupForSetting in
    // SettingsActivity): "interface" scale/layout first, then screen/refresh,
    // then sleep/standby. Within a group the list keeps this physical order, so
    // the most-used rows sit at the top of their card.
    v.insert(v.end(), {
        // --- Display: sleep & standby ---
        SettingInfo::Enum(StrId::STR_STANDBY_STYLE, &CrossPointSettings::standbyStyle, standbyStyleValues,
                          "standbyStyle", StrId::STR_CAT_DISPLAY),
        SettingInfo::Toggle(StrId::STR_STANDBY_TITLE, &CrossPointSettings::standbyShortcutEnabled,
                            "standbyShortcutEnabled", StrId::STR_CAT_DISPLAY),
        SettingInfo::Enum(StrId::STR_LIGHT_SLEEP_STYLE, &CrossPointSettings::lightSleepStyle, lightSleepStyleValues,
                          "lightSleepStyle", StrId::STR_CAT_DISPLAY),
#if !defined(CROSSPOINT_PORT_NO_DEEP_SLEEP_SCREENS)
        SettingInfo::Enum(StrId::STR_DEEP_SLEEP_STYLE, &CrossPointSettings::deepSleepStyle, deepSleepStyleValues,
                          "deepSleepStyle", StrId::STR_CAT_DISPLAY),
#endif
    });
    v.insert(v.end(), {
        // Badge on the sleep face; kept next to the styles it annotates.
        SettingInfo::Toggle(StrId::STR_SLEEP_STATE_BADGE, &CrossPointSettings::sleepStateBadge,
                            "sleepStateBadge", StrId::STR_CAT_DISPLAY),
        // Idle power-off on the standby face (0 = never). Replaces deep sleep on
        // targets that have no hardware deep-sleep path (Read Pico / Plus).
        SettingInfo::Value(StrId::STR_IDLE_POWER_OFF, &CrossPointSettings::idleShutdownMinutes, {0, 180, 15},
                           "idleShutdownMinutes", StrId::STR_CAT_DISPLAY),
    });
    v.insert(v.end(), {
        // Only meaningful while the deep-sleep style is a cover; hidden otherwise
        // by rebuildSettingsLists().
        SettingInfo::Enum(StrId::STR_SLEEP_COVER_MODE, &CrossPointSettings::sleepScreenCoverMode,
                          {StrId::STR_FIT, StrId::STR_CROP}, "sleepScreenCoverMode", StrId::STR_CAT_DISPLAY),
        SettingInfo::Enum(StrId::STR_SLEEP_COVER_FILTER, &CrossPointSettings::sleepScreenCoverFilter,
                          {StrId::STR_NONE_OPT, StrId::STR_FILTER_CONTRAST, StrId::STR_INVERTED},
                          "sleepScreenCoverFilter", StrId::STR_CAT_DISPLAY),
    });
    v.insert(v.end(), {
        // Kept in the shared list for the Web Settings API. The device UI inserts
        // the visible row right below its style row, and only while that style
        // is "custom image" — otherwise it would be a row that opens a picker
        // for an image nothing displays.
        SettingInfo::Action(StrId::STR_STANDBY_IMAGE, SettingAction::StandbyImage),
        SettingInfo::Action(StrId::STR_LIGHT_SLEEP_IMAGE, SettingAction::LightSleepImage),
#if !defined(CROSSPOINT_PORT_NO_DEEP_SLEEP_SCREENS)
        SettingInfo::Action(StrId::STR_DEEP_SLEEP_IMAGE, SettingAction::DeepSleepImage),
#endif
    });
    v.insert(v.end(), {
        // --- Display: screen & refresh ---
        // Night mode = inverted output polarity everywhere (ActivityManager
        // applies it to every activity), so it lives in the Display category.
        SettingInfo::Toggle(StrId::STR_NIGHT_MODE, &CrossPointSettings::screenInverted, "screenInverted",
                            StrId::STR_CAT_DISPLAY),
        SettingInfo::Enum(StrId::STR_HIDE_BATTERY, &CrossPointSettings::hideBatteryPercentage,
                          {StrId::STR_NEVER, StrId::STR_IN_READER, StrId::STR_ALWAYS}, "hideBatteryPercentage",
                          StrId::STR_CAT_DISPLAY),
        // Two controls instead of one tier list: whether the reader pays a
        // whole-screen GC16 on a page count at all, and the count when it does.
        // Off by default; the differential path alone kept the residue at the
        // "thin paper" level for 60 pages on hardware (2026-10-29).
        SettingInfo::Toggle(StrId::STR_PERIODIC_REFRESH, &CrossPointSettings::periodicFullRefresh,
                            "periodicFullRefresh", StrId::STR_CAT_DISPLAY),
    });
    v.insert(v.end(), {
        SettingInfo::Value(StrId::STR_REFRESH_INTERVAL, &CrossPointSettings::readerRefreshPages, {5, 120, 5},
                           "readerRefreshPages", StrId::STR_CAT_DISPLAY),
        SettingInfo::Toggle(StrId::STR_SUNLIGHT_FADING_FIX, &CrossPointSettings::fadingFix, "fadingFix",
                            StrId::STR_CAT_DISPLAY),
    });
    v.insert(v.end(), {
        SettingInfo::Toggle(StrId::STR_SHOW_BUTTON_HINTS, &CrossPointSettings::showButtonHints, "showButtonHints",
                            StrId::STR_CAT_DISPLAY),
#if FREEINK_CAP_FRONTLIGHT
        SettingInfo::Toggle(StrId::STR_RESTORE_LIGHT_ON_WAKE, &CrossPointSettings::frontlightRestoreOnWake,
                            "frontlightRestoreOnWake", StrId::STR_CAT_DISPLAY),
#endif
    });
    v.insert(v.end(), {
        // --- Display: interface & layout ---
        // The three "how big is the UI" knobs, in coarse-to-fine order: whole
        // viewport, text roles, row rhythm. They used to be split across the
        // layout group and the catch-all "other" card.
#if defined(CROSSMUX_UI_PROFILE_HIGH_DPI)
        SettingInfo::Value(StrId::STR_UI_SCALE, &CrossPointSettings::uiScalePercent, {100, 125, 5}, "uiScalePercent",
                           StrId::STR_CAT_DISPLAY),
#endif
#if defined(CROSSPOINT_FONT_PACK_EMBEDDED)
        SettingInfo::Enum(StrId::STR_UI_FONT_SCALE, &CrossPointSettings::uiFontScale,
                          {StrId::STR_FONT_SCALE_COMPACT, StrId::STR_FONT_SCALE_STANDARD,
                           StrId::STR_FONT_SCALE_LARGE, StrId::STR_FONT_SCALE_XLARGE},
                          "uiFontScale", StrId::STR_CAT_DISPLAY),
#endif
        // CPY-only row rhythm; hidden under INX in rebuildSettingsLists.
        SettingInfo::Enum(StrId::STR_UI_DENSITY, &CrossPointSettings::uiDensity,
                          {StrId::STR_DENSITY_COMFORTABLE, StrId::STR_DENSITY_COMPACT}, "uiDensity",
                          StrId::STR_CAT_DISPLAY),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_INX_RECENT_LAYOUT, &CrossPointSettings::inxRecentLayout,
                          {StrId::STR_LAYOUT_FLOW, StrId::STR_LAYOUT_GRID, StrId::STR_LAYOUT_LIST,
                           StrId::STR_LAYOUT_ICONS, StrId::STR_COVER},
                          "inxRecentLayout", StrId::STR_CAT_DISPLAY),
        SettingInfo::Enum(StrId::STR_INX_LIBRARY_LAYOUT, &CrossPointSettings::inxLibraryLayout,
                          {StrId::STR_LAYOUT_ICONS, StrId::STR_LAYOUT_LIST}, "inxLibraryLayout",
                          StrId::STR_CAT_DISPLAY),
        SettingInfo::Enum(StrId::STR_INX_APPS_LAYOUT, &CrossPointSettings::inxAppsLayout,
                          {StrId::STR_LAYOUT_ICONS, StrId::STR_LAYOUT_LIST}, "inxAppsLayout", StrId::STR_CAT_DISPLAY),
        SettingInfo::Enum(StrId::STR_INX_TAB_POSITION, &CrossPointSettings::inxTabPosition,
                          {StrId::STR_TOP, StrId::STR_BOTTOM}, "inxTabPosition", StrId::STR_CAT_DISPLAY),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_NETWORK_TYPE, &CrossPointSettings::networkType,
                          {StrId::STR_NETWORK_WIFI, StrId::STR_NETWORK_4G}, "networkType",
                          StrId::STR_CAT_SYSTEM),
    });
    v.insert(v.end(), {
        // --- Reader ---
        // Built-in font-family entry. Replaced per-call with a registry-aware
        // version when SD fonts are installed.
        SettingInfo::Enum(StrId::STR_FONT_FAMILY, &CrossPointSettings::fontFamily,
                          {StrId::STR_NOTO_SERIF, StrId::STR_NOTO_SANS}, "fontFamily", StrId::STR_CAT_READER)
            .withTextSettings(),
        // Placeholder: the selectable sizes depend on the active font family, so
        // this entry is always replaced by buildFontSizeSetting() below. It only
        // fixes the setting's position in the Reader category.
        SettingInfo::Enum(StrId::STR_FONT_SIZE, nullptr, {}, "fontSize", StrId::STR_CAT_READER).withTextSettings(),
        SettingInfo::Enum(StrId::STR_LINE_SPACING, &CrossPointSettings::lineSpacing,
                          {StrId::STR_TIGHT, StrId::STR_NORMAL, StrId::STR_WIDE, StrId::STR_EXTRA_WIDE}, "lineSpacing",
                          StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Value(StrId::STR_WORD_SPACING, &CrossPointSettings::wordSpacing,
                           {CrossPointSettings::WORD_SPACING_MIN, CrossPointSettings::WORD_SPACING_MAX,
                            CrossPointSettings::WORD_SPACING_STEP},
                           "wordSpacing", StrId::STR_CAT_READER)
            .withTextSettings(),
    });
    v.insert(v.end(), {
        // Advanced override for the four levels above: an exact percentage of
        // the font's natural line height. 0 (the default) keeps the level and
        // per-family factors, so this row is inert until the user opts in.
        // It lives in the Text Settings Layout tab next to the level it
        // overrides; showing it in the flat Reader list split the pair across
        // two screens and left it under the catch-all group.
        SettingInfo::Value(StrId::STR_LINE_SPACING_PERCENT, &CrossPointSettings::readerLineSpacingPercent,
                           {reader_line_spacing::PERCENT_MIN, reader_line_spacing::PERCENT_MAX,
                            reader_line_spacing::PERCENT_STEP},
                           "readerLineSpacingPercent", StrId::STR_CAT_READER)
            .withTextSettings(),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_CHARACTER_SPACING, &CrossPointSettings::characterSpacing,
                          {StrId::STR_SPACING_MINUS_2, StrId::STR_SPACING_MINUS_1, StrId::STR_SPACING_ZERO,
                           StrId::STR_SPACING_PLUS_1, StrId::STR_SPACING_PLUS_2},
                          "characterSpacing", StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Value(StrId::STR_SCREEN_MARGIN, &CrossPointSettings::screenMargin,
                           {CrossPointSettings::SCREEN_MARGIN_MIN, CrossPointSettings::SCREEN_MARGIN_MAX,
                            CrossPointSettings::SCREEN_MARGIN_STEP},
                           "screenMargin", StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Enum(StrId::STR_PARA_ALIGNMENT, &CrossPointSettings::paragraphAlignment,
                          {StrId::STR_JUSTIFY, StrId::STR_ALIGN_LEFT, StrId::STR_CENTER, StrId::STR_ALIGN_RIGHT,
                           StrId::STR_BOOK_S_STYLE},
                          "paragraphAlignment", StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Toggle(StrId::STR_EMBEDDED_STYLE, &CrossPointSettings::embeddedStyle, "embeddedStyle",
                            StrId::STR_CAT_READER)
            .withTextSettings(),
    });
#if FREEINK_DEVICE_READPICO && !defined(CROSSPOINT_PORT_NO_WATER_TURN)
    // 水波纹翻页是 Read Pico epdiy LCD 路径的能力（EpdiyLcd/src/e0470_page_turn）；
    // 其余面板没有这个引擎，条目整个不出现，避免"选了没反应"。
    // / The water-ripple turn is a capability of Read Pico's epdiy LCD path
    // (EpdiyLcd/src/e0470_page_turn); other panels lack the engine, so the entry
    // is absent entirely rather than inert.
    //
    // Deliberately NOT .withTextSettings(): that flag hides an entry from the main
    // Settings list (SettingsActivity skips inTextSettings rows) and shows it only in
    // the in-reader text-settings screen, which is right for per-book typography like
    // font size but wrong here. This is a device capability the user sets once, and
    // two people looking for it in the Settings menu and the reader category both
    // failed to find it while it lived behind that flag.
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_PAGE_TURN_EFFECT, &CrossPointSettings::pageTurnEffect,
                          {StrId::STR_TURN_EFFECT_DIRECT, StrId::STR_TURN_EFFECT_WATER}, "pageTurnEffect",
                          StrId::STR_CAT_READER),
    });
#endif
#if defined(CROSSMUX_UI_PROFILE_HIGH_DPI)
    // Fast page turn is the reader's canvas policy switch: on, the page is
    // drawn 1-bit and pushed with the single-phase DU waveform; off, text and
    // images use the 16-level canvas. Both high-DPI panels have grayscale, so
    // the entry is shared (it used to sit behind Read Pico's water-turn gate,
    // which kept the Metalio Plus on the slow path with no way to change it).
    v.insert(v.end(), {
        SettingInfo::Toggle(StrId::STR_FAST_PAGE_TURN, &CrossPointSettings::fastPageTurn, "fastPageTurn",
                            StrId::STR_CAT_READER),
    });
#endif
    // 翻页方向（左右对调）。枚举而不是开关：两个选项各自有名字，"从左到右 / 从右到左"
    // 比"开 / 关"更能说明对调后是什么样子 —— 同样按 imageScaling 的写法。
    // 放在阅读分类而不是控制分类：它是"这本书怎么翻"的阅读行为，和它旁边的阅读菜单样式
    // 同类；控制分类里那些是手势类型本身。
    // / Page-turn direction (mirrored). The two option labels name the gesture that
    // turns to the NEXT page (swipe left/tap right vs swipe right/tap left), because
    // "left to right / right to left" was read as a reading direction and contradicted
    // the actual left-hand mirror. Sits in the reader category rather than controls
    // because it is a reading behaviour, like the reader-menu style next to it.
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_PAGE_TURN_DIRECTION, &CrossPointSettings::pageTurnDirection,
                          {StrId::STR_PAGE_TURN_LTR, StrId::STR_PAGE_TURN_RTL}, "pageTurnDirection",
                          StrId::STR_CAT_READER),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_FAKE_BOLD, &CrossPointSettings::fakeBold,
                          {StrId::STR_STATE_OFF, StrId::STR_FAKE_BOLD_LIGHT, StrId::STR_FAKE_BOLD_STANDARD,
                           StrId::STR_FAKE_BOLD_HEAVY},
                          "fakeBold", StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Toggle(StrId::STR_FOCUS_READING, &CrossPointSettings::focusReadingEnabled, "focusReadingEnabled",
                            StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Toggle(StrId::STR_READING_BACKGROUND, &CrossPointSettings::readingBackgroundEnabled,
                            "readingBackgroundEnabled", StrId::STR_CAT_READER),
        SettingInfo::Toggle(StrId::STR_READING_GUIDE_LINE, &CrossPointSettings::readingGuideLineEnabled,
                            "readingGuideLineEnabled", StrId::STR_CAT_READER)
            .withTextSettings(),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_READING_GUIDE_LINE_STYLE, &CrossPointSettings::readingGuideLineStyle,
                          {StrId::STR_SOLID_LINE, StrId::STR_SHORT_DASH, StrId::STR_MEDIUM_DASH, StrId::STR_LONG_DASH,
                           StrId::STR_DOTTED_LINE, StrId::STR_WAVY_LINE},
                          "readingGuideLineStyle", StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::SignedValue(
            StrId::STR_READING_GUIDE_LINE_OFFSET, &CrossPointSettings::readingGuideLineOffset,
            {CrossPointSettings::READING_GUIDE_LINE_OFFSET_MIN, CrossPointSettings::READING_GUIDE_LINE_OFFSET_MAX, 1},
            "readingGuideLineOffset", StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Toggle(StrId::STR_HYPHENATION, &CrossPointSettings::hyphenationEnabled, "hyphenationEnabled",
                            StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Enum(
            StrId::STR_ORIENTATION, &CrossPointSettings::orientation,
            {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW, StrId::STR_ORIENTATION_INVERTED, StrId::STR_LANDSCAPE_CCW},
            "orientation", StrId::STR_CAT_READER),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_EXTRA_SPACING, &CrossPointSettings::extraParagraphSpacing,
                          {StrId::STR_EXTRA_SPACING_OFF, StrId::STR_EXTRA_SPACING_0_5, StrId::STR_EXTRA_SPACING_0_75,
                           StrId::STR_EXTRA_SPACING_1, StrId::STR_EXTRA_SPACING_1_25, StrId::STR_EXTRA_SPACING_1_5},
                          "extraParagraphSpacing", StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Enum(StrId::STR_FIRST_LINE_INDENT, &CrossPointSettings::firstLineIndent,
                          {StrId::STR_FIRST_LINE_INDENT_AUTO, StrId::STR_FIRST_LINE_INDENT_INDENT,
                           StrId::STR_FIRST_LINE_INDENT_NO_INDENT},
                          "firstLineIndent", StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Value(StrId::STR_PARAGRAPH_INDENTATION, &CrossPointSettings::paragraphIndentSpaces, {0, 5, 1},
                           "paragraphIndentSpaces", StrId::STR_CAT_READER)
            .withTextSettings(),
        SettingInfo::Toggle(StrId::STR_TEXT_AA, &CrossPointSettings::textAntiAliasing, "textAntiAliasing",
                            StrId::STR_CAT_READER)
            .withTextSettings(),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_IMAGES, &CrossPointSettings::imageRendering,
                          {StrId::STR_IMAGES_DISPLAY, StrId::STR_IMAGES_PLACEHOLDER, StrId::STR_IMAGES_SUPPRESS,
                           StrId::STR_IMAGES_DISPLAY_BW},
                          "imageRendering", StrId::STR_CAT_READER),
        SettingInfo::Enum(StrId::STR_IMAGE_SCALING, &CrossPointSettings::imageScaling,
                          {StrId::STR_IMAGE_SCALING_NEAREST, StrId::STR_IMAGE_SCALING_BILINEAR}, "imageScaling",
                          StrId::STR_CAT_READER),
        SettingInfo::Enum(StrId::STR_READER_MENU_STYLE, &CrossPointSettings::readerMenuStyle,
                          {StrId::STR_MENU_STYLE_LIST, StrId::STR_MENU_STYLE_TOOLBAR}, "readerMenuStyle",
                          StrId::STR_CAT_READER),
        SettingInfo::Toggle(StrId::STR_SAVE_VOCABULARY_LOOKUPS, &CrossPointSettings::vocabularyHistoryEnabled,
                            "vocabularyHistoryEnabled", StrId::STR_CAT_READER),
    });
    v.insert(v.end(), {
        // Kept for the shared list/API; the device UI appends its own row inside
        // the Fonts & Dictionaries page next to the toggle it belongs to.
        SettingInfo::Action(StrId::STR_VIEW_VOCABULARY, SettingAction::VocabularyHistory),
    });
    v.insert(v.end(), {
        // --- Controls ---
        SettingInfo::Enum(StrId::STR_SIDE_BTN_LAYOUT, &CrossPointSettings::sideButtonLayout,
                          {StrId::STR_PREV_NEXT, StrId::STR_NEXT_PREV, StrId::STR_DISABLED, StrId::STR_NEXT_NEXT,
                           StrId::STR_PREV_PREV},
                          "sideButtonLayout", StrId::STR_CAT_CONTROLS),
        SettingInfo::Toggle(StrId::STR_TOUCH_READER_CONTROLS, &CrossPointSettings::touchReaderControls,
                            "touchReaderControls", StrId::STR_CAT_CONTROLS),
        SettingInfo::Enum(StrId::STR_NEXT_PAGE_GESTURE, &CrossPointSettings::pageTurnGesture,
                          {StrId::STR_TAP_AND_SWIPE, StrId::STR_TAP_ONLY, StrId::STR_SWIPE_ONLY,
                           StrId::STR_INVERTED_TAP, StrId::STR_DISABLED},
                          "pageTurnGesture", StrId::STR_CAT_CONTROLS),
        SettingInfo::Enum(StrId::STR_PREV_PAGE_GESTURE, &CrossPointSettings::previousPageGesture,
                          {StrId::STR_TAP_AND_SWIPE, StrId::STR_TAP_ONLY, StrId::STR_SWIPE_ONLY,
                           StrId::STR_INVERTED_TAP, StrId::STR_DISABLED},
                          "previousPageGesture", StrId::STR_CAT_CONTROLS),
    });
    v.insert(v.end(), {
        // Persisted under the legacy "tapForReaderMenu" key: old saves map
        // 0 = Off, 1 = Tap.
        SettingInfo::Enum(StrId::STR_SHOW_READER_MENU, &CrossPointSettings::showReaderMenu,
                          {StrId::STR_STATE_OFF, StrId::STR_STATE_TAP, StrId::STR_STATE_SWIPE_UP}, "tapForReaderMenu",
                          StrId::STR_CAT_CONTROLS),
        SettingInfo::Toggle(StrId::STR_FRONT_BTN_FOLLOW_ORIENTATION, &CrossPointSettings::frontButtonFollowOrientation,
                            "frontButtonFollowOrientation", StrId::STR_CAT_CONTROLS),
        SettingInfo::Toggle(StrId::STR_SIDE_BTN_FOLLOW_ORIENTATION, &CrossPointSettings::sideButtonFollowOrientation,
                            "sideButtonFollowOrientation", StrId::STR_CAT_CONTROLS),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_LONG_PRESS_BEHAVIOR, &CrossPointSettings::longPressButtonBehavior,
                          {StrId::STR_LONG_PRESS_BEHAVIOR_OFF, StrId::STR_LONG_PRESS_BEHAVIOR_SKIP,
                           StrId::STR_LONG_PRESS_BEHAVIOR_ORIENTATION},
                          "longPressButtonBehavior", StrId::STR_CAT_CONTROLS),
        SettingInfo::Enum(StrId::STR_LONG_PRESS_MENU, &CrossPointSettings::longPressMenuFunction,
                          buildLongPressMenuValues(), "longPressMenuFunction", StrId::STR_CAT_CONTROLS),
    });
    v.insert(v.end(), {
        // Erased below unless the board is an X4 Pro.
        SettingInfo::Toggle(StrId::STR_DBL_CLICK_PWR_LIGHT, &CrossPointSettings::doubleClickPwrLight,
                            "doubleClickPwrLight", StrId::STR_CAT_CONTROLS),
#if FREEINK_CAP_TOUCH
        SettingInfo::Enum(StrId::STR_SHORT_PWR_BTN, &CrossPointSettings::shortPwrBtn,
                          {StrId::STR_IGNORE, StrId::STR_SLEEP, StrId::STR_PAGE_TURN, StrId::STR_FORCE_REFRESH,
                           StrId::STR_FOOTNOTES, StrId::STR_CONFIRM, StrId::STR_STANDBY_ACTION},
                          "shortPwrBtn", StrId::STR_CAT_CONTROLS),
#else
        SettingInfo::Enum(
            StrId::STR_SHORT_PWR_BTN, &CrossPointSettings::shortPwrBtn,
            {StrId::STR_IGNORE, StrId::STR_SLEEP, StrId::STR_PAGE_TURN, StrId::STR_FORCE_REFRESH, StrId::STR_FOOTNOTES},
            "shortPwrBtn", StrId::STR_CAT_CONTROLS),
#endif
        // Hidden from the UI without an IMU; it stays in the base list so the
        // saved value survives a failed probe.
        SettingInfo::Enum(StrId::STR_MOTION_PAGE_TURN, &CrossPointSettings::motionPageTurn,
                          {StrId::STR_STATE_OFF, StrId::STR_MOTION_TILT, StrId::STR_MOTION_TILT_REVERSED,
                           StrId::STR_MOTION_SHAKE, StrId::STR_MOTION_SHAKE_REVERSED},
                          "motionPageTurn", StrId::STR_CAT_CONTROLS),
    });
    v.insert(v.end(), {
        SettingInfo::Toggle(StrId::STR_PWR_BTN_FOOTNOTE_BACK, &CrossPointSettings::pwrBtnFootnoteBack,
                            "pwrBtnFootnoteBack", StrId::STR_CAT_CONTROLS),
    });
    v.insert(v.end(), {
        SettingInfo::Toggle(StrId::STR_BACK_SHORT_TO_FILE_BROWSER, &CrossPointSettings::backShortToFileBrowser,
                            "backShortToFileBrowser", StrId::STR_CAT_CONTROLS),
    });
#if defined(CROSSPOINT_PLUS_PORT)
    v.insert(v.end(), {
        // Metalio E-INK4 Plus only: the BH1098G Bluetooth audio module on UART1
        // (AT-command scan / pair). The port's cpyos_ui component defines
        // CROSSPOINT_PLUS_PORT, so Read Pico never sees this row. Like the
        // standby-image actions it carries no category here: SettingsActivity
        // appends the visible ACTION row to the Controls tab (the base entry
        // keeps it in the shared list for the settings API).
        SettingInfo::Action(StrId::STR_BT_AUDIO, SettingAction::BluetoothAudio),
    });
#endif
    v.insert(v.end(), {
        // --- System ---
        SettingInfo::Value(
            StrId::STR_TIME_TO_SLEEP, &CrossPointSettings::sleepTimeoutMinutes,
            {CrossPointSettings::MIN_SLEEP_TIMEOUT_MINUTES, CrossPointSettings::MAX_SLEEP_TIMEOUT_MINUTES, 1},
            "sleepTimeoutMinutes", StrId::STR_CAT_SYSTEM),
        SettingInfo::Value(StrId::STR_WIFI_IDLE_TIMEOUT, &CrossPointSettings::wifiIdleTimeoutSeconds,
                           {CrossPointSettings::WIFI_IDLE_TIMEOUT_MIN_SECONDS,
                            CrossPointSettings::WIFI_IDLE_TIMEOUT_MAX_SECONDS,
                            CrossPointSettings::WIFI_IDLE_TIMEOUT_STEP_SECONDS},
                           "wifiIdleTimeoutSeconds", StrId::STR_CAT_SYSTEM),
        SettingInfo::Toggle(StrId::STR_SHOW_HIDDEN_FILES, &CrossPointSettings::showHiddenFiles, "showHiddenFiles",
                            StrId::STR_CAT_SYSTEM),
    });
    v.insert(v.end(), {
        // Read-only state report. Category-less like the standby-image actions:
        // SettingsActivity appends the visible row to the System tab (Apps &
        // Maintenance), and the base entry is what keeps this ACTION in the one
        // shared table. Its label reuses STR_STATUS ("Status" / "状态") on
        // purpose: the embedded English i18n blob has six bytes of headroom, so
        // naming it was not an option (AGENTS 67.12).
        SettingInfo::Action(StrId::STR_STATUS, SettingAction::Diagnostics),
    });
    v.insert(v.end(), {
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
        // Home's once-a-day check-in reminder. Category-less on purpose: this
        // is a JJWXC-app preference, not a system setting, and the app's sign-in
        // calendar already owns the visible switch (plus the popup checkbox).
        // The base row stays for persistence and the Web Settings API.
        SettingInfo::Toggle(StrId::STR_JJWXC_REMIND_DAILY, &CrossPointSettings::jjwxcSignInReminder,
                            "jjwxcSignInReminder"),
#endif
#if CROSSPOINT_CAP_SOUND_FEEDBACK
        SettingInfo::Enum(StrId::STR_SOUND_FEEDBACK, &CrossPointSettings::soundFeedbackLevel,
                          {StrId::STR_STATE_OFF, StrId::STR_SOUND_FEEDBACK_LOW, StrId::STR_SOUND_FEEDBACK_MEDIUM,
                           StrId::STR_SOUND_FEEDBACK_HIGH},
                          "soundFeedbackLevel", StrId::STR_CAT_SYSTEM),
#endif
#if FREEINK_CAP_HAPTIC
        SettingInfo::Enum(StrId::STR_HAPTIC_FEEDBACK, &CrossPointSettings::hapticFeedbackLevel,
                          {StrId::STR_STATE_OFF, StrId::STR_SOUND_FEEDBACK_LOW, StrId::STR_SOUND_FEEDBACK_MEDIUM,
                           StrId::STR_SOUND_FEEDBACK_HIGH},
                          "hapticFeedbackLevel", StrId::STR_CAT_SYSTEM),
#endif
    });
    // Separate batch: with all three capabilities enabled this group plus the one
    // above was a single seven-row append, over kMaxSettingsBatchRows.
#if CROSSPOINT_CAP_BUZZER_FEEDBACK
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_BUZZER_FEEDBACK, &CrossPointSettings::buzzerFeedbackSource,
                          {StrId::STR_STATE_OFF, StrId::STR_BUZZER_SOURCE_KEYS, StrId::STR_BUZZER_SOURCE_SCREEN,
                           StrId::STR_BUZZER_SOURCE_BOTH},
                          "buzzerFeedbackSource", StrId::STR_CAT_SYSTEM),
        SettingInfo::Enum(StrId::STR_BUZZER_PITCH, &CrossPointSettings::buzzerPitch,
                          {StrId::STR_BUZZER_THEME_DEEP, StrId::STR_BUZZER_THEME_SOFT, StrId::STR_BUZZER_THEME_CRISP},
                          "buzzerPitch", StrId::STR_CAT_SYSTEM),
        SettingInfo::Value(StrId::STR_BUZZER_STRENGTH, &CrossPointSettings::buzzerStrength, {0, 100, 1},
                           "buzzerStrength", StrId::STR_CAT_SYSTEM),
    });
#endif
    v.insert(v.end(), {
        SettingInfo::Toggle(StrId::STR_LIBRARY_USE_METADATA, &CrossPointSettings::libraryUseMetadata,
                            "libraryUseMetadata", StrId::STR_CAT_SYSTEM),
        SettingInfo::Toggle(StrId::STR_REMOVE_READ_FROM_RECENTS, &CrossPointSettings::removeReadBooksFromRecents,
                            "removeReadBooksFromRecents", StrId::STR_CAT_SYSTEM),
        SettingInfo::Toggle(StrId::STR_MOVE_FINISHED_TO_READ, &CrossPointSettings::moveFinishedToReadFolder,
                            "moveFinishedToReadFolder", StrId::STR_CAT_SYSTEM),
        // Reading Analytics suite
        SettingInfo::Enum(StrId::STR_DAILY_GOAL, &CrossPointSettings::dailyGoalTarget,
                          {StrId::STR_MIN_15, StrId::STR_MIN_30, StrId::STR_MIN_45, StrId::STR_MIN_60},
                          "dailyGoalTarget", StrId::STR_CAT_READER)
            .withReadingStatsSettings(),
    });
    v.insert(v.end(), {
        SettingInfo::Toggle(StrId::STR_ENABLE_ACHIEVEMENTS, &CrossPointSettings::achievementsEnabled,
                            "achievementsEnabled", StrId::STR_CAT_READER)
            .withReadingStatsSettings(),
        SettingInfo::Toggle(StrId::STR_ACHIEVEMENT_POPUPS, &CrossPointSettings::achievementPopups, "achievementPopups",
                            StrId::STR_CAT_READER)
            .withReadingStatsSettings(),

        // OPDS download folder: persisted + web-exposed, but category-less so it
        // is hidden from the on-device Settings screen (edited via OPDS UI).
        SettingInfo::String(StrId::STR_OPDS_DOWNLOAD_FOLDER, &SETTINGS.opdsDownloadFolder[0],
                            sizeof(SETTINGS.opdsDownloadFolder), "opdsDownloadFolder"),
        // OPDS download filename format: persisted + web-exposed, category-less so it
        // is hidden from the on-device Settings screen (cycled from the OPDS UI).
        SettingInfo::Enum(StrId::STR_OPDS_FILENAME_FORMAT, &CrossPointSettings::opdsFilenameFormat,
                          {StrId::STR_FMT_AUTHOR_TITLE, StrId::STR_FMT_TITLE_AUTHOR, StrId::STR_FMT_TITLE},
                          "opdsFilenameFormat"),
    });
    v.insert(v.end(), {
        // Frontlight quick-panel state is persisted and web-exposed, but the
        // panel owns its on-device editing UI.
        SettingInfo::Value(StrId::STR_BRIGHTNESS, &CrossPointSettings::frontlightBrightness, {0, 100, 5},
                           "frontlightBrightness"),
#if FREEINK_CAP_WARMLIGHT
        SettingInfo::Value(StrId::STR_WARMTH, &CrossPointSettings::frontlightWarmth, {0, 100, 5}, "frontlightWarmth"),
#endif
        SettingInfo::Toggle(StrId::STR_FRONTLIGHT, &CrossPointSettings::frontlightOn, "frontlightOn"),
    });
    v.insert(v.end(), {
        // Hardware-variant probe results. No category: persisted and web-visible
        // but never rendered as a setting row (detection is automatic).
        SettingInfo::Toggle(StrId::STR_FRONTLIGHT, &CrossPointSettings::frontlightPresent, "frontlightPresent"),
        SettingInfo::Toggle(StrId::STR_FRONTLIGHT, &CrossPointSettings::frontlightProbed, "frontlightProbed"),
        // Speaker volume, changed from the side keys (no settings row).
        SettingInfo::Value(StrId::STR_SOUND_FEEDBACK, &CrossPointSettings::audioVolume, {0, 100, 5}, "audioVolume"),
    });
    v.insert(v.end(), {
        SettingInfo::Toggle(StrId::STR_FRONTLIGHT, &CrossPointSettings::cellularPresent, "cellularPresent"),
        SettingInfo::Toggle(StrId::STR_FRONTLIGHT, &CrossPointSettings::cellularProbed, "cellularProbed"),
    });
    v.insert(v.end(), {
        // --- KOReader Sync (web-only, uses KOReaderCredentialStore) ---
        SettingInfo::DynamicString(
            StrId::STR_KOREADER_USERNAME, [] { return KOREADER_STORE.getUsername(); },
            [](const std::string& v) {
              KOREADER_STORE.setCredentials(v, KOREADER_STORE.getPassword());
              KOREADER_STORE.saveToFile();
            },
            "koUsername", StrId::STR_KOREADER_SYNC),
        SettingInfo::DynamicString(
            StrId::STR_KOREADER_PASSWORD, [] { return KOREADER_STORE.getPassword(); },
            [](const std::string& v) {
              KOREADER_STORE.setCredentials(KOREADER_STORE.getUsername(), v);
              KOREADER_STORE.saveToFile();
            },
            "koPassword", StrId::STR_KOREADER_SYNC)
            .withObfuscated(),
        SettingInfo::DynamicString(
            StrId::STR_SYNC_SERVER_URL, [] { return KOREADER_STORE.getServerUrl(); },
            [](const std::string& v) {
              KOREADER_STORE.setServerUrl(v);
              KOREADER_STORE.saveToFile();
            },
            "koServerUrl", StrId::STR_KOREADER_SYNC),
        SettingInfo::DynamicEnum(
            StrId::STR_DOCUMENT_MATCHING, {StrId::STR_FILENAME, StrId::STR_BINARY},
            [] { return static_cast<uint8_t>(KOREADER_STORE.getMatchMethod()); },
            [](uint8_t v) {
              KOREADER_STORE.setMatchMethod(static_cast<DocumentMatchMethod>(v));
              KOREADER_STORE.saveToFile();
            },
            "koMatchMethod", StrId::STR_KOREADER_SYNC),
    });
    v.insert(v.end(), {
        SettingInfo::DynamicEnum(
            StrId::STR_SEND_METADATA, {StrId::STR_STATE_OFF, StrId::STR_STATE_ON},
            [] { return static_cast<uint8_t>(KOREADER_STORE.getSendMetadata()); },
            [](uint8_t v) {
              KOREADER_STORE.setSendMetadata(v != 0);
              KOREADER_STORE.saveToFile();
            },
            "koSendMetadata", StrId::STR_KOREADER_SYNC),
        SettingInfo::DynamicEnum(
            StrId::STR_SYNC_BEHAVIOR, {StrId::STR_ASK_EVERY_TIME, StrId::STR_SMART_SYNC},
            [] { return static_cast<uint8_t>(KOREADER_STORE.getSyncBehavior()); },
            [](uint8_t v) {
              KOREADER_STORE.setSyncBehavior(static_cast<KOReaderSyncBehavior>(v));
              KOREADER_STORE.saveToFile();
            },
            "koSyncBehavior", StrId::STR_KOREADER_SYNC),
        // Protocol profile of the sync server (appended: existing rows keep
        // their order so stored per-key values and muscle memory survive).
        SettingInfo::DynamicEnum(
            StrId::STR_SERVER_TYPE,
            {StrId::STR_SERVER_TYPE_CROSSPOINT, StrId::STR_SERVER_TYPE_KOSYNC, StrId::STR_SERVER_TYPE_OTHER},
            [] { return static_cast<uint8_t>(KOREADER_STORE.getServerType()); },
            [](uint8_t v) {
              KOREADER_STORE.setServerType(static_cast<KOReaderServerType>(v));
              KOREADER_STORE.saveToFile();
            },
            "koServerType", StrId::STR_KOREADER_SYNC),
    });
    v.insert(v.end(), {
        // --- Status Bar Settings (web-only, uses StatusBarSettingsActivity) ---
        SettingInfo::Toggle(StrId::STR_CHAPTER_PAGE_COUNT, &CrossPointSettings::statusBarChapterPageCount,
                            "statusBarChapterPageCount", StrId::STR_CUSTOMISE_STATUS_BAR),
        SettingInfo::Enum(StrId::STR_CLOCK_UPDATE, &CrossPointSettings::statusBarClockUpdate,
                          {StrId::STR_CLOCK_UPDATE_PAGE_TURN, StrId::STR_CLOCK_UPDATE_MINUTE}, "statusBarClockUpdate",
                          StrId::STR_CUSTOMISE_STATUS_BAR),
    });
    v.insert(v.end(), {
        SettingInfo::Toggle(StrId::STR_BOOK_PROGRESS_PERCENTAGE, &CrossPointSettings::statusBarBookProgressPercentage,
                            "statusBarBookProgressPercentage", StrId::STR_CUSTOMISE_STATUS_BAR),
        SettingInfo::Enum(StrId::STR_PROGRESS_BAR, &CrossPointSettings::statusBarProgressBar,
                          {StrId::STR_BOOK, StrId::STR_CHAPTER, StrId::STR_HIDE}, "statusBarProgressBar",
                          StrId::STR_CUSTOMISE_STATUS_BAR),
        SettingInfo::Enum(StrId::STR_PROGRESS_BAR_THICKNESS, &CrossPointSettings::statusBarProgressBarThickness,
                          {StrId::STR_PROGRESS_BAR_THIN, StrId::STR_PROGRESS_BAR_MEDIUM, StrId::STR_PROGRESS_BAR_THICK},
                          "statusBarProgressBarThickness", StrId::STR_CUSTOMISE_STATUS_BAR),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_TITLE, &CrossPointSettings::statusBarTitle,
                          {StrId::STR_BOOK, StrId::STR_CHAPTER, StrId::STR_HIDE}, "statusBarTitle",
                          StrId::STR_CUSTOMISE_STATUS_BAR),
        SettingInfo::Toggle(StrId::STR_BATTERY, &CrossPointSettings::statusBarBattery, "statusBarBattery",
                            StrId::STR_CUSTOMISE_STATUS_BAR),
        SettingInfo::Enum(StrId::STR_XTC_STATUS_BAR, &CrossPointSettings::xtcStatusBarMode,
                          {StrId::STR_HIDE, StrId::STR_BOTTOM, StrId::STR_TOP}, "xtcStatusBarMode",
                          StrId::STR_CUSTOMISE_STATUS_BAR),
        // Clock entries (web settings; device UI groups them under Date & Time).
        // Range 0..104 = quarter-hour steps from UTC-12:00 to UTC+14:00, biased by 48.
        SettingInfo::Enum(StrId::STR_CLOCK, &CrossPointSettings::statusBarClock, std::move(statusBarClockValues),
                          "statusBarClock", StrId::STR_CUSTOMISE_STATUS_BAR),
    });
    v.insert(v.end(), {
        SettingInfo::Value(StrId::STR_CLOCK_UTC_OFFSET, &CrossPointSettings::clockUtcOffsetQ, {0, 104, 1},
                           "clockUtcOffsetQ", StrId::STR_CAT_SYSTEM),
        SettingInfo::Enum(StrId::STR_CLOCK_FORMAT, &CrossPointSettings::clockFormat,
                          {StrId::STR_CLOCK_FORMAT_24H, StrId::STR_CLOCK_FORMAT_12H}, "clockFormat",
                          StrId::STR_CAT_SYSTEM),
        SettingInfo::Toggle(StrId::STR_AUTO_TIME, &CrossPointSettings::clockAutoSync, "clockAutoSync",
                            StrId::STR_CAT_SYSTEM),
        // Index into the append-only table in src/util/Timezones.cpp; 255 = unset.
        SettingInfo::Value(StrId::STR_TIMEZONE, &CrossPointSettings::clockTimezone, {0, 255, 1}, "clockTimezone",
                           StrId::STR_CUSTOMISE_STATUS_BAR),
    });
    v.insert(v.end(), {
        SettingInfo::Enum(StrId::STR_CLOCK_DST, &CrossPointSettings::clockDst,
                          {StrId::STR_CLOCK_DST_AUTO, StrId::STR_STATE_ON, StrId::STR_STATE_OFF}, "clockDst",
                          StrId::STR_CUSTOMISE_STATUS_BAR),
        SettingInfo::Toggle(StrId::STR_CLOCK_IN_HEADER, &CrossPointSettings::clockShowInHeader, "clockShowHeader",
                            StrId::STR_CUSTOMISE_STATUS_BAR),
        // Persistence flag for NTP debounce. Resetting from the web UI forces a re-sync
        // on next WiFi connect, which is useful when crossing time zones.
        SettingInfo::Toggle(StrId::STR_CLOCK_SYNCED, &CrossPointSettings::clockHasBeenSynced, "clockHasBeenSynced",
                            StrId::STR_CUSTOMISE_STATUS_BAR),
    });
    v.insert(v.end(), {
        // Master Plugin System switch. Category-less: the System -> Plugins row
        // owns the popup, and the generic web API must not toggle it behind a
        // running plugin session.
        SettingInfo::Toggle(StrId::STR_PLUGINS, &CrossPointSettings::pluginsEnabled, "pluginsEnabled").withWebHidden(),
    });
    v.insert(v.end(), {
        // KOReader sync custom headers. Category-less: edited on the device's
        // KOReader Sync screen and, for the generic API, as plain rows.
        SettingInfo::DynamicString(
            StrId::STR_KOREADER_CUSTOM_HEADER_1_NAME, [] { return KOREADER_STORE.getCustomHeaders()[0].name; },
            [](const std::string& v) {
              KOREADER_STORE.setCustomHeader(0, v, KOREADER_STORE.getCustomHeaders()[0].value);
              KOREADER_STORE.saveToFile();
            },
            "koHeader1Name", StrId::STR_KOREADER_SYNC),
        SettingInfo::DynamicString(
            StrId::STR_KOREADER_CUSTOM_HEADER_1_VALUE, [] { return KOREADER_STORE.getCustomHeaders()[0].value; },
            [](const std::string& v) {
              KOREADER_STORE.setCustomHeader(0, KOREADER_STORE.getCustomHeaders()[0].name, v);
              KOREADER_STORE.saveToFile();
            },
            "koHeader1Value", StrId::STR_KOREADER_SYNC)
            .withObfuscated(),
    });
    v.insert(v.end(), {
        SettingInfo::DynamicString(
            StrId::STR_KOREADER_CUSTOM_HEADER_2_NAME, [] { return KOREADER_STORE.getCustomHeaders()[1].name; },
            [](const std::string& v) {
              KOREADER_STORE.setCustomHeader(1, v, KOREADER_STORE.getCustomHeaders()[1].value);
              KOREADER_STORE.saveToFile();
            },
            "koHeader2Name", StrId::STR_KOREADER_SYNC),
        SettingInfo::DynamicString(
            StrId::STR_KOREADER_CUSTOM_HEADER_2_VALUE, [] { return KOREADER_STORE.getCustomHeaders()[1].value; },
            [](const std::string& v) {
              KOREADER_STORE.setCustomHeader(1, KOREADER_STORE.getCustomHeaders()[1].name, v);
              KOREADER_STORE.saveToFile();
            },
            "koHeader2Value", StrId::STR_KOREADER_SYNC)
            .withObfuscated(),
    });
    // clang-format on
    // Exactness tripwire for invariant 2 above: reserve() was exact, so a matching
    // row count leaves capacity == size here. A mismatch means a row was added or
    // removed without moving entryCount — the vector then either grew (double
    // capacity) or carries slack. Log it rather than fail: the reservation is a
    // memory optimization, and the compile-time half of the check in
    // test/settings_api/test_settings_api_keys.py is what keeps CI green.
    // Bounded headroom rather than an exact reservation. The exact model below is
    // enumerated by hand per capability, and it had drifted by one row on the
    // shipping readpico build (the touch-only block is not part of the model):
    // every boot logged an [ERR] while nothing was actually wrong, which is how a
    // real drift would end up being ignored. Slack is bounded and small (8 rows
    // of 144 B, only while this table is built), and the alarm now fires only
    // when reality exceeds the model by more than that -- i.e. on a real drift.
    constexpr size_t kRowHeadroom = 8;
    if (v.size() > entryCount + kRowHeadroom) {
      LOG_ERR("SETTINGS", "base settings has %u rows but entryCount reserves %u", static_cast<unsigned>(v.size()),
              static_cast<unsigned>(entryCount));
    }
    // Erasing keeps the list at its initial allocation; inserting into a full
    // vector would reallocate it at double capacity for the process lifetime.
    const auto eraseEntry = [&v](const StrId nameId) {
      v.erase(std::find_if(v.begin(), v.end(), [nameId](const SettingInfo& s) { return s.nameId == nameId; }));
    };
    // Double-click power frontlight shortcut only exists on the X4 Pro.
    if (!BoardConfig::isX4Pro()) eraseEntry(StrId::STR_DBL_CLICK_PWR_LIGHT);
    // entryCount is asserted against every capability combination by the
    // settings API test, so the reservation above is exact; the row erased on
    // non-X4-Pro boards is the one slot left over. Rebuild at the exact final
    // size so this table (the only copy resident for the whole session) carries
    // no slack at all — a SettingInfo is 144 B on the ESP32 targets.
    return std::vector<SettingInfo>(std::make_move_iterator(v.begin()), std::make_move_iterator(v.end()));
  }();

  return baseList;
}

inline bool isSettingAvailableOnBoard(const SettingInfo& setting) {
  // Network type only exists on units where the 4G modem was detected.
  if (setting.valuePtr == &CrossPointSettings::networkType && SETTINGS.cellularPresent == 0) return false;
  if (!BoardConfig::hasTouch() && setting.nameId == StrId::STR_TOUCH_READER_CONTROLS) return false;
  if (!BoardConfig::hasHomeKey() && setting.nameId == StrId::STR_SHOW_READER_MENU) return false;
  // The Home key carries the remaining reading shortcuts on this board, so the
  // long-press menu picker would be a dead row. UI-only: the value stays
  // persisted (and reachable from the web API) for other boards.
  if (BoardConfig::hasHomeKey() && setting.valuePtr == &CrossPointSettings::longPressMenuFunction) return false;
  // Clock rows need the RTC, exactly like ClockSettingsActivity. UI-only: the
  // saved offset/format/timezone survive a board (or a boot) without one.
  if (!halClock.isAvailable()) {
    switch (setting.nameId) {
      case StrId::STR_CLOCK:
      case StrId::STR_CLOCK_UPDATE:
      case StrId::STR_CLOCK_UTC_OFFSET:
      case StrId::STR_CLOCK_FORMAT:
      case StrId::STR_AUTO_TIME:
      case StrId::STR_TIMEZONE:
      case StrId::STR_CLOCK_DST:
      case StrId::STR_CLOCK_IN_HEADER:
      case StrId::STR_CLOCK_SYNCED:
        return false;
      default:
        break;
    }
  }
  const bool frontlightSetting = setting.valuePtr == &CrossPointSettings::frontlightBrightness ||
                                 setting.valuePtr == &CrossPointSettings::frontlightOn ||
                                 setting.valuePtr == &CrossPointSettings::frontlightRestoreOnWake
#if FREEINK_CAP_WARMLIGHT
                                 || setting.valuePtr == &CrossPointSettings::frontlightWarmth
#endif
      ;
#if defined(SIMULATOR)
  if (frontlightSetting) return false;
#else
  if (frontlightSetting && !Frontlight.present()) return false;
#if FREEINK_CAP_WARMLIGHT
  if (setting.valuePtr == &CrossPointSettings::frontlightWarmth && !Frontlight.hasColorTemperature()) return false;
#endif
#endif
  if (!BoardConfig::hasTouch()) return true;
  return setting.nameId != StrId::STR_FRONT_BTN_FOLLOW_ORIENTATION &&
         setting.nameId != StrId::STR_SUNLIGHT_FADING_FIX && setting.nameId != StrId::STR_SHOW_BUTTON_HINTS &&
         setting.nameId != StrId::STR_BACK_SHORT_TO_FILE_BROWSER;
}

// Visits the shared list without copying it. Dynamic font entries are built
// only while their callback runs, keeping the web request's peak heap bounded.
template <typename Callback>
inline void forEachSettingsListEntry(const SdCardFontRegistry* registry, Callback&& callback) {
  for (const auto& setting : getBaseSettingsList()) {
    if (!isSettingAvailableOnBoard(setting)) continue;

    if (setting.nameId == StrId::STR_FONT_FAMILY) {
      const SettingInfo dynamicSetting = buildFontFamilySetting(registry);
      callback(dynamicSetting);
    } else if (setting.nameId == StrId::STR_FONT_SIZE) {
      const SettingInfo dynamicSetting = buildFontSizeSetting(registry);
      callback(dynamicSetting);
    } else {
      callback(setting);
    }
  }
}

// Visits the rows the *device UI* shows, in display order, without building
// any list: board filters, the dynamic font entries and the motion-sensor
// availability are applied here, and the dictionary/home-key rows are left to
// the caller (they belong at the end of their category).
//
// This is what keeps the settings screen from needing two live copies of the
// table. getSettingsList() materialises ~18 KB of SettingInfo (std::function and
// vector members included); the activity used to copy that into four category
// vectors while the temporary was still alive, which is the exact allocation
// that failed on the 0.8.4 field device (largest free block 24 KB). Walking the
// source and appending straight into the category vectors means only the
// categories exist.
template <typename Callback>
inline void forEachDeviceSetting(const SdCardFontRegistry* registry, Callback&& callback) {
  const bool touch = BoardConfig::hasTouch();
  const bool homeKey = BoardConfig::hasHomeKey();
  const bool imu = halTiltSensor.isAvailable();
  forEachSettingsListEntry(registry, [&](const SettingInfo& setting) {
    if (!touch && (setting.nameId == StrId::STR_TOUCH_READER_CONTROLS ||
                   setting.nameId == StrId::STR_NEXT_PAGE_GESTURE ||
                   setting.nameId == StrId::STR_PREV_PAGE_GESTURE)) {
      return;
    }
    if (!homeKey && setting.nameId == StrId::STR_SHOW_READER_MENU) return;
    if (touch && (setting.nameId == StrId::STR_FRONT_BTN_FOLLOW_ORIENTATION ||
                  setting.nameId == StrId::STR_SUNLIGHT_FADING_FIX ||
                  setting.nameId == StrId::STR_BACK_SHORT_TO_FILE_BROWSER)) {
      return;
    }
    // Motion page turn needs an IMU. UI-only: toJson()/fromJson() walk the base
    // list, so it must stay there and keep the saved value across a failed probe.
    if (!imu && setting.nameId == StrId::STR_MOTION_PAGE_TURN) return;
    callback(setting);
  });
}

// The home-key gesture rows, appended after the base rows (same order the old
// monolithic list produced).
inline void appendHomeKeySettings(std::vector<SettingInfo>& out) {
  if (!BoardConfig::hasHomeKey()) return;
  out.reserve(out.size() + 3);
  for (unsigned i = 0; i < 3; ++i) {
    out.push_back(SettingInfo::StaticEnum(home_button::GESTURE_LABELS[i], home_button::FIELDS[i],
                                          home_button::ACTION_LABELS, home_button::KEYS[i], StrId::STR_CAT_CONTROLS));
  }
}

// Device settings need an owned list because they retain category entries and
// may insert a dynamically discovered dictionary entry.
inline std::vector<SettingInfo> getSettingsList(const SdCardFontRegistry* registry = nullptr,
                                                const std::vector<DictionaryEntry>* dictionaries = nullptr) {
  std::vector<SettingInfo> v;
  v.reserve(getBaseSettingsList().size() + 5);
  forEachDeviceSetting(registry, [&](const SettingInfo& setting) { v.push_back(setting); });
  appendHomeKeySettings(v);
  if (dictionaries && !dictionaries->empty()) {
    // Insert at the end of the Reader category (just before the first Controls entry).
    auto it =
        std::find_if(v.begin(), v.end(), [](const SettingInfo& s) { return s.category == StrId::STR_CAT_CONTROLS; });
    v.insert(it, buildDictionarySetting(*dictionaries));
  }
  return v;
}
