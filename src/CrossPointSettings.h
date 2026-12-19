#pragma once

#include <ArduinoJson.h>
#include <BoardConfig.h>
#include <Epub/ReaderRenderSpec.h>
#include <PersistableStore.h>

#include <cstdint>

#include "AppVisibility.h"
#include "BleKeyMapping.h"
#include "InxItemLayout.h"
#include "TapZones.h"
#include "components/UiHighDpiProfile.h"
#include "util/ReadingGuideLine.h"

// I18nKeys.h is intentionally NOT included here. It is auto-generated and
// changes on every translation edit; pulling it into this widely-included
// settings header would force the entire project to recompile on i18n
// changes. The default Language index is resolved by defaultLanguageIndex()
// (declared below, defined in the .cpp where the include is local).
#include "util/HomeButtonInput.h"

class CrossPointSettings : public PersistableStore<CrossPointSettings> {
 private:
  // Private constructor for singleton
  CrossPointSettings() = default;

  friend class PersistableStore<CrossPointSettings>;

 public:
  // Returns the first-boot/fallback Language enum index. Defined out of line so
  // I18nKeys.h stays out of this widely included header.
  static uint8_t defaultLanguageIndex();

  static constexpr uint8_t CURRENT_ONBOARDING_VERSION = 1;
  static constexpr bool requiresOnboarding(const uint8_t completedVersion) {
    return completedVersion != CURRENT_ONBOARDING_VERSION;
  }

  // Access the settings mutex for protecting multi-field reads/writes from other cores.
  // Callers must not re-enter SETTINGS methods that lock storeMutex while holding it.
  std::mutex& getMutex() const { return storeMutex; }

  // LEGACY, migration-only. DARK/LIGHT used to be sleep-screen values; the
  // current model keeps polarity in the global screenInverted (dark mode) and
  // content in deepSleepStyle. Never present this enum in the settings UI.
  enum SLEEP_SCREEN_MODE {
    DARK = 0,
    LIGHT = 1,
    CUSTOM = 2,
    COVER = 3,
    BLANK = 4,
    COVER_CUSTOM = 5,
    QUICK_RESUME = 6,
    TRANSPARENT = 7,
    SLEEP_SCREEN_MODE_COUNT
  };
  enum SLEEP_SCREEN_COVER_MODE { FIT = 0, CROP = 1, SLEEP_SCREEN_COVER_MODE_COUNT };
  enum SLEEP_SCREEN_COVER_FILTER {
    NO_FILTER = 0,
    BLACK_AND_WHITE = 1,
    INVERTED_BLACK_AND_WHITE = 2,
    SLEEP_SCREEN_COVER_FILTER_COUNT
  };
  // Standby content style. Selected in Settings; the standby screen itself no
  // longer cycles faces. DUCK_SLEEP is the default and is also what the reader's
  // power-key standby shows.
  enum STANDBY_STYLE {
    STANDBY_DUCK_SLEEP = 0,
    STANDBY_SLOPPY_CLOCK = 1,
    STANDBY_CALENDAR = 2,
    STANDBY_CUSTOM_IMAGE = 3,
    STANDBY_STYLE_COUNT
  };
  // Light sleep is the 35-second stage of standby. FOLLOW_STANDBY keeps the
  // clock updating; the default is a static duck/water image without a clock.
  enum LIGHT_SLEEP_STYLE {
    LIGHT_SLEEP_DUCK_STATIC = 0,
    LIGHT_SLEEP_FOLLOW_STANDBY = 1,
    LIGHT_SLEEP_CUSTOM_IMAGE = 2,
    LIGHT_SLEEP_STYLE_COUNT
  };
  // Deep sleep content style. Polarity follows the global screenInverted; DARK
  // and LIGHT are not styles. COVER_CUSTOM was a fallback rule and is gone.
  enum DEEP_SLEEP_STYLE {
    DEEP_SLEEP_NIGHT = 0,
    DEEP_SLEEP_CUSTOM_IMAGE = 1,
    DEEP_SLEEP_COVER = 2,
    DEEP_SLEEP_QUICK_RESUME = 3,
    DEEP_SLEEP_TRANSPARENT = 4,
    DEEP_SLEEP_BLANK = 5,
    // The book cover with the transparent sleep overlay composited on top, so a
    // contact banner ("if found, please return") sits on the cover the reader
    // was reading. Overlay files and lookup order are the Current Screen ones.
    DEEP_SLEEP_COVER_TRANSPARENT = 6,
    DEEP_SLEEP_STYLE_COUNT
  };
  enum SLEEP_STATE_BADGE { SLEEP_BADGE_OFF = 0, SLEEP_BADGE_ON = 1, SLEEP_STATE_BADGE_COUNT };

  // Legacy aggregate status-bar modes, retained only for settings.bin migration.
  enum STATUS_BAR_MODE {
    NONE = 0,
    NO_PROGRESS = 1,
    FULL = 2,
    BOOK_PROGRESS_BAR = 3,
    ONLY_BOOK_PROGRESS_BAR = 4,
    CHAPTER_PROGRESS_BAR = 5,
    STATUS_BAR_MODE_COUNT
  };

  enum STATUS_BAR_PROGRESS_BAR {
    BOOK_PROGRESS = 0,
    CHAPTER_PROGRESS = 1,
    HIDE_PROGRESS = 2,
    STATUS_BAR_PROGRESS_BAR_COUNT
  };
  enum STATUS_BAR_PROGRESS_BAR_THICKNESS {
    PROGRESS_BAR_THIN = 0,
    PROGRESS_BAR_NORMAL = 1,
    PROGRESS_BAR_THICK = 2,
    STATUS_BAR_PROGRESS_BAR_THICKNESS_COUNT
  };
  enum STATUS_BAR_TITLE { BOOK_TITLE = 0, CHAPTER_TITLE = 1, HIDE_TITLE = 2, STATUS_BAR_TITLE_COUNT };
  enum XTC_STATUS_BAR_MODE {
    XTC_STATUS_BAR_HIDE = 0,
    XTC_STATUS_BAR_BOTTOM = 1,
    XTC_STATUS_BAR_TOP = 2,
    XTC_STATUS_BAR_MODE_COUNT
  };

  enum STATUS_BAR_CLOCK_MODE {
    STATUS_BAR_CLOCK_HIDE = 0,
    STATUS_BAR_CLOCK_RIGHT = 1,
    STATUS_BAR_CLOCK_LEFT = 2,
    STATUS_BAR_CLOCK_MODE_COUNT
  };

  // Auto follows the timezone's baked DST rule; On/Off override it — the
  // escape hatch for a zone whose law changed before the firmware caught up.
  enum CLOCK_DST_MODE { CLOCK_DST_AUTO = 0, CLOCK_DST_ON = 1, CLOCK_DST_OFF = 2, CLOCK_DST_MODE_COUNT };

  enum ORIENTATION {
    PORTRAIT = 0,       // 480x800 logical coordinates (current default)
    LANDSCAPE_CW = 1,   // 800x480 logical coordinates, rotated 180° (swap top/bottom)
    INVERTED = 2,       // 480x800 logical coordinates, inverted
    LANDSCAPE_CCW = 3,  // 800x480 logical coordinates, native panel orientation
    ORIENTATION_COUNT
  };

  // Front button layout options (legacy)
  // Default: Back, Confirm, Left, Right
  // Swapped: Left, Right, Back, Confirm
  enum FRONT_BUTTON_LAYOUT {
    BACK_CONFIRM_LEFT_RIGHT = 0,
    LEFT_RIGHT_BACK_CONFIRM = 1,
    LEFT_BACK_CONFIRM_RIGHT = 2,
    BACK_CONFIRM_RIGHT_LEFT = 3,
    FRONT_BUTTON_LAYOUT_COUNT
  };

  enum class ContentProfile : uint8_t { Global = 0, China = 1 };

  enum HAPTIC_FEEDBACK_LEVEL {
    HAPTIC_FEEDBACK_OFF = 0,
    HAPTIC_FEEDBACK_LOW,
    HAPTIC_FEEDBACK_MEDIUM,
    HAPTIC_FEEDBACK_HIGH,
    HAPTIC_FEEDBACK_LEVEL_COUNT
  };

  enum SOUND_FEEDBACK_LEVEL {
    SOUND_FEEDBACK_OFF = 0,
    SOUND_FEEDBACK_LOW = 1,
    SOUND_FEEDBACK_MEDIUM = 2,
    SOUND_FEEDBACK_HIGH = 3,
    SOUND_FEEDBACK_LEVEL_COUNT
  };

  // Which input surfaces emit the short buzzer click. The two sources are
  // physically distinct on Read Pico: the CST836U screen and the three
  // capacitive key zones below it.
  enum BUZZER_FEEDBACK_SOURCE {
    BUZZER_FEEDBACK_OFF = 0,
    BUZZER_FEEDBACK_KEYS = 1,
    BUZZER_FEEDBACK_SCREEN = 2,
    BUZZER_FEEDBACK_BOTH = 3,
    BUZZER_FEEDBACK_SOURCE_COUNT
  };

  // Pitch of the PWM tones used in the upper half of the strength range. The
  // lower half is a single full-current pulse and has no pitch (a click).
  enum BUZZER_FEEDBACK_PITCH {
    BUZZER_PITCH_DEEP = 0,
    BUZZER_PITCH_SOFT = 1,
    BUZZER_PITCH_CRISP = 2,
    BUZZER_PITCH_COUNT
  };

  // Front button hardware identifiers (for remapping)
  enum FRONT_BUTTON_HARDWARE {
    FRONT_HW_BACK = 0,
    FRONT_HW_CONFIRM = 1,
    FRONT_HW_LEFT = 2,
    FRONT_HW_RIGHT = 3,
    FRONT_BUTTON_HARDWARE_COUNT
  };

  // Side button layout options
  // Default: Up = Previous, Down = Next. NEXT_NEXT / PREV_PREV assign both
  // buttons to the same direction for one-handed reading.
  enum SIDE_BUTTON_LAYOUT {
    PREV_NEXT = 0,
    NEXT_PREV = 1,
    SIDE_BUTTONS_DISABLED = 2,
    NEXT_NEXT = 3,
    PREV_PREV = 4,
    SIDE_BUTTON_LAYOUT_COUNT
  };

  // Font family options (built-in fonts only; SD card fonts use sdFontFamilyName)
  enum FONT_FAMILY { NOTOSERIF = 0, NOTOSANS = 1, FONT_FAMILY_COUNT };
  static constexpr uint8_t LEGACY_OPENDYSLEXIC = 2;
  static constexpr uint8_t BUILTIN_FONT_COUNT = FONT_FAMILY_COUNT;
  // Reader font size is a point size, not an enum slot — see fontPointSize.
  // Legacy 1.4-and-earlier files stored a 0..3 SMALL/MEDIUM/LARGE/EXTRA_LARGE
  // slot; fromJson() folds that range up (see LEGACY_FONT_SIZE_MAX).
  static constexpr uint8_t LEGACY_FONT_SIZE_MAX = 3;
  // 12pt is 25px at the legacy 150-DPI mapping. Keep it as the out-of-box size
  // even though the system pack can now render larger reader sizes.
  static constexpr uint8_t DEFAULT_FONT_POINT_SIZE = 12;
  enum LINE_COMPRESSION { TIGHT = 0, NORMAL = 1, WIDE = 2, EXTRA_WIDE = 3, LINE_COMPRESSION_COUNT };
  enum SYNTHETIC_BOLD {
    SYNTHETIC_BOLD_OFF = 0,
    SYNTHETIC_BOLD_LIGHT = 1,
    SYNTHETIC_BOLD_STANDARD = 2,
    SYNTHETIC_BOLD_HEAVY = 3,
    SYNTHETIC_BOLD_COUNT
  };
  enum PARAGRAPH_ALIGNMENT {
    JUSTIFIED = 0,
    LEFT_ALIGN = 1,
    CENTER_ALIGN = 2,
    RIGHT_ALIGN = 3,
    BOOK_STYLE = 4,
    PARAGRAPH_ALIGNMENT_COUNT
  };

  static constexpr int8_t READING_GUIDE_LINE_OFFSET_MIN = -30;
  static constexpr int8_t READING_GUIDE_LINE_OFFSET_MAX = 30;
  static constexpr int8_t READING_GUIDE_LINE_OFFSET_DEFAULT = -2;

  // Auto-sleep timeout options (in minutes)
  enum SLEEP_TIMEOUT {
    SLEEP_1_MIN = 0,
    SLEEP_5_MIN = 1,
    SLEEP_10_MIN = 2,
    SLEEP_15_MIN = 3,
    SLEEP_30_MIN = 4,
    SLEEP_TIMEOUT_COUNT
  };

  // E-ink refresh tiers. Named tiers replace the legacy numeric page counts;
  // each tier maps to its own reader page cadence (getRefreshFrequency) and
  // system-UI push interval (getUiRefreshInterval). Stored under the
  // "refreshProfile" key; legacy numeric "refreshFrequency" values migrate in
  // fromJson.
  enum REFRESH_FREQUENCY {
    REFRESH_CLEAR = 0,     // reader: full refresh every page; UI: every 2nd push
    REFRESH_STANDARD = 1,  // reader: every 15 pages; UI: every 6th push (historic defaults)
    REFRESH_RELAXED = 2,   // reader: every 30 pages; UI: every 10th push
    REFRESH_NEVER = 3,     // reader: no periodic full refresh; UI: every 16th push
    REFRESH_FREQUENCY_COUNT
  };

  // Short power button press actions. PWR_CONFIRM is only offered on touch
  // boards (see SettingsList.h).
  enum SHORT_PWRBTN {
    IGNORE = 0,
    SLEEP = 1,
    PAGE_TURN = 2,
    FORCE_REFRESH = 3,
    FOOTNOTES = 4,
    PWR_CONFIRM = 5,
    // Short press enters the standby overlay (and wakes back to the caller).
    // Appended so existing persisted indices keep their meaning.
    STANDBY = 6,
    SHORT_PWRBTN_COUNT
  };

  // Long-press Confirm action while reading an EPUB. The setting cycles through these values.
  // Persisted in settings.json by index: any new function (e.g. dictionary, bookmark) MUST use a
  // value >= 2 and be appended at the END of the enumValues array in SettingsList.h, otherwise the
  // stored indices shift and existing saves are silently misinterpreted.
  enum LONG_PRESS_MENU_FUNCTION {
    LP_MENU_KOSYNC = 0,
    LP_MENU_DISABLED = 1,
    LP_MENU_BOOKMARK = 2,
    LP_MENU_DICTIONARY = 3,
    LP_MENU_READER_MENU = 4,
    LONG_PRESS_MENU_FUNCTION_COUNT
  };

  // Hide battery percentage
  enum HIDE_BATTERY_PERCENTAGE { HIDE_NEVER = 0, HIDE_READER = 1, HIDE_ALWAYS = 2, HIDE_BATTERY_PERCENTAGE_COUNT };

  // Page turn button long press behavior
  enum LONG_PRESS_BUTTON_BEHAVIOR {
    OFF = 0,
    CHAPTER_SKIP = 1,
    ORIENTATION_CHANGE = 2,
    LONG_PRESS_BUTTON_BEHAVIOR_COUNT
  };

  // UI Theme. Renumbered 2026-10-16 when Lyra / Lyra 3-Covers / RoundedRaff /
  // Lyra Carousel / Cover Grid were removed. Legacy stored values >= COUNT
  // (including the old INX=5) clamp to CPY on load, so every device lands on
  // the new default theme; INX stays selectable until it is retired.
  enum UI_THEME { CPY = 0, UI_THEME_COUNT };
  enum INX_TAB_POSITION { INX_TAB_TOP = 0, INX_TAB_BOTTOM = 1, INX_TAB_POSITION_COUNT };

  // Image rendering in EPUB reader
  // Image rendering in EPUB reader. IMAGES_DISPLAY_BW lays images out like
  // IMAGES_DISPLAY and keeps the same section cache, but draws them as a B/W
  // dither in the base pass, so an image page turns like a text page instead of
  // paying the extra grayscale refresh.
  enum IMAGE_RENDERING {
    IMAGES_DISPLAY = 0,
    IMAGES_PLACEHOLDER = 1,
    IMAGES_SUPPRESS = 2,
    IMAGES_DISPLAY_BW = 3,
    IMAGE_RENDERING_COUNT
  };

  // How Select opens the reader menu: the classic full-screen list, or a toolbar
  // overlay (top/bottom bars with Contents / Text / More bottom-sheet panels)
  // painted over the page.
  enum READER_MENU_STYLE { READER_MENU_LIST = 0, READER_MENU_TOOLBAR = 1, READER_MENU_STYLE_COUNT };

  // Motion-based page turning: one setting carries both the action (tilt or
  // shake) and its direction, so the controls list has a single entry.
  enum MOTION_PAGE_TURN {
    MOTION_OFF = 0,
    MOTION_TILT = 1,
    MOTION_TILT_REVERSED = 2,
    MOTION_SHAKE = 3,
    MOTION_SHAKE_REVERSED = 4,
    MOTION_PAGE_TURN_COUNT
  };

  enum TOUCH_READER_CONTROLS { TOUCH_READER_OFF = 0, TOUCH_READER_ON = 1, TOUCH_READER_CONTROLS_COUNT };

  // Per-direction reader page-turn gestures. INVERTED_TAP is tap-only; either
  // direction set to it swaps both directions' shared tap zones (see
  // ReaderUtils::detectTouchPageTurn).
  enum PAGE_TURN_GESTURE {
    TAP_AND_SWIPE = 0,
    TAP_ONLY = 1,
    SWIPE_ONLY = 2,
    INVERTED_TAP = 3,
    PAGE_TURN_GESTURE_DISABLED = 4,
    PAGE_TURN_GESTURE_COUNT
  };

  // Reader tap-zone layout. LEGACY keeps the outer-thirds split exactly as it
  // always worked (left/right thirds page, centre third opens the menu, the
  // per-direction gestures and the mirrored page-turn direction decide the
  // sides). CUSTOM hit-tests the 3x3 grid + six mini zones below through
  // tapzones::Grid; it is opt-in, so a reader who never opens the Tap Zones
  // page keeps the legacy behaviour bit for bit.
  enum TAP_ZONE_MODE { TAP_ZONE_MODE_LEGACY = 0, TAP_ZONE_MODE_CUSTOM = 1, TAP_ZONE_MODE_COUNT };
  // Schema version of the persisted tap-zone keys; bumped only when a stored
  // layout needs migrating.
  static constexpr uint8_t TAP_ZONE_SETTINGS_VERSION = 1;

  // How the reader menu opens on touch boards. Persisted under the legacy
  // "tapForReaderMenu" key: 0/1 keep their old Off/Tap meaning.
  enum SHOW_READER_MENU { READER_MENU_OFF = 0, READER_MENU_TAP = 1, READER_MENU_SWIPE_UP = 2, SHOW_READER_MENU_COUNT };

  // Resampling filter for images drawn inside the reader. Nearest is the
  // historical behaviour (one source pixel per output pixel); bilinear blends
  // neighbours, which costs a little more per pixel but removes the stair-step
  // edges and moire that nearest-neighbour produces on scaled artwork.
  // Reader-scoped on purpose: covers, sleep screens and other chrome keep the
  // cheaper path.
  enum IMAGE_SCALING { IMAGE_SCALING_NEAREST = 0, IMAGE_SCALING_BILINEAR = 1, IMAGE_SCALING_COUNT };

  enum QUICK_RESUME_SLEEP_SCREEN {
    QUICK_RESUME_NEVER = 0,
    QUICK_RESUME_AFTER_TIMEOUT = 1,
    QUICK_RESUME_SLEEP_SCREEN_COUNT
  };

  // Daily reading goal target (used by the Reading Analytics suite to mark
  // goal-met days, streaks and the reading profile).
  enum DAILY_GOAL_TARGET {
    DAILY_GOAL_15_MIN = 0,
    DAILY_GOAL_30_MIN = 1,
    DAILY_GOAL_45_MIN = 2,
    DAILY_GOAL_60_MIN = 3,
    DAILY_GOAL_TARGET_COUNT
  };

  // LEGACY, migration-only: old sleep-screen index (and settings.bin slot).
  // Never written to settings.json and never shown in the UI.
  uint8_t sleepScreen = LIGHT;
  // Sleep/standby content styles. Polarity is global (screenInverted), so a
  // DARK/LIGHT variant is not a style anymore.
  uint8_t standbyStyle = STANDBY_DUCK_SLEEP;
  uint8_t lightSleepStyle = LIGHT_SLEEP_DUCK_STATIC;
  uint8_t deepSleepStyle = DEEP_SLEEP_NIGHT;
  uint8_t sleepStateBadge = SLEEP_BADGE_ON;
  // Night mode: inverted output polarity, applied to every activity per
  // render by ActivityManager. Standby and deep-sleep screens follow it too.
  uint8_t screenInverted = 0;
  // Sleep screen cover mode settings
  uint8_t sleepScreenCoverMode = FIT;
  // Sleep screen cover filter
  uint8_t sleepScreenCoverFilter = NO_FILTER;
  // Status bar settings (statusBar is retained only for settings.bin migration).
  uint8_t statusBar = FULL;
  uint8_t statusBarChapterPageCount = 1;
  uint8_t statusBarBookProgressPercentage = 1;
  uint8_t statusBarProgressBar = HIDE_PROGRESS;
  uint8_t statusBarProgressBarThickness = PROGRESS_BAR_NORMAL;
  uint8_t statusBarTitle = CHAPTER_TITLE;
  uint8_t statusBarBattery = 1;
  uint8_t xtcStatusBarMode = XTC_STATUS_BAR_HIDE;
  // Clock display in the reader status bar.
  uint8_t statusBarClock = STATUS_BAR_CLOCK_HIDE;
  // LEGACY, kept for migration only: quarter-hour UTC offset biased by 48
  // (48 = UTC+0). Superseded by clockTimezone; read once by
  // timezones::activeIndex() when clockTimezone is unset.
  uint8_t clockUtcOffsetQ = 48;
  // Clock display format: 0 = 24-hour, 1 = 12-hour
  uint8_t clockFormat = 0;
  // Opportunistically synchronize the system UTC clock while Wi-Fi is already connected.
  uint8_t clockAutoSync = 1;
  // Text rendering settings
  uint8_t extraParagraphSpacing = 0;
  // Reader-level first-line indent control, one of FirstLineIndent::Auto /
  // Indent / NoIndent (see lib/Epub/Epub/FirstLineIndent.h). The default
  // Auto keeps the book's own CSS text-indent untouched; Indent replaces it
  // with two CJK characters / three Latin spaces; NoIndent forces flush.
  // Independent of extraParagraphSpacing.
  uint8_t firstLineIndent = 0;
  // Fine adjustment applied on top of the first-line indent above, in pixels
  // (-12..+12, even steps). Zero keeps the resolved indent untouched. Lets the
  // user nudge the indent without switching away from Auto (which respects the
  // book's own CSS text-indent) to Indent (two CJK characters).
  int8_t firstLineIndentPx = 0;
  // 0 = horizontal (default), 1 = Chinese vertical layout. Part of the section
  // cache key (see ReaderRenderSpec::verticalText).
  uint8_t verticalText = 0;
  // Index into the timezone table (src/util/Timezones.cpp, append-only).
  // 255 = never chosen; falls back to the legacy UTC offset, then UTC.
  uint8_t clockTimezone = 255;
  // CLOCK_DST_MODE: follow the zone's DST rule, or force it on/off.
  uint8_t clockDst = CLOCK_DST_AUTO;
  // Show the clock opposite the battery in every header band that draws one.
  uint8_t clockShowInHeader = 0;
  // Set once an NTP sync succeeds. Used to skip re-syncing on every WiFi connect.
  // Resetting to 0 (e.g. via the web UI) forces a re-sync on next WiFi connect.
  uint8_t clockHasBeenSynced = 0;
  // Text rendering settings
  uint8_t paragraphIndentSpaces = 3;
  static constexpr uint8_t WORD_SPACING_MIN = 50;
  static constexpr uint8_t WORD_SPACING_MAX = 200;
  static constexpr uint8_t WORD_SPACING_STEP = 25;
  uint8_t wordSpacing = 100;                              // percent of the font's space advance
  static constexpr uint8_t CHARACTER_SPACING_OFFSET = 2;  // stored 0..4 maps to -2..+2 px
  uint8_t characterSpacing = CHARACTER_SPACING_OFFSET;
  int8_t getCharacterSpacing() const { return static_cast<int8_t>(characterSpacing - CHARACTER_SPACING_OFFSET); }
  uint8_t textAntiAliasing = 1;
  uint8_t fakeBold = SYNTHETIC_BOLD_STANDARD;
  uint8_t readingBackgroundEnabled = 0;
  uint8_t readingGuideLineEnabled = 0;
  uint8_t readingGuideLineStyle = static_cast<uint8_t>(readingGuideLine::Style::ShortDash);
  int8_t readingGuideLineOffset = READING_GUIDE_LINE_OFFSET_DEFAULT;
  // Short power button click behaviour. Read Pico defaults to the standby
  // overlay; other boards keep the historical Ignore default until the user
  // chooses an action.
#if FREEINK_DEVICE_READPICO
  uint8_t shortPwrBtn = STANDBY;
#else
  uint8_t shortPwrBtn = IGNORE;
#endif
  // X4 Pro: double-click power toggles the frontlight. Disabling frees the
  // power button for shortPwrBtn actions without the double-click wait.
  uint8_t doubleClickPwrLight = 1;
  uint8_t homeButtonTapAction = static_cast<uint8_t>(HomeButtonAction::Home);
  uint8_t homeButtonDoubleTapAction = static_cast<uint8_t>(HomeButtonAction::ToggleFrontlight);
  uint8_t homeButtonLongPressAction = static_cast<uint8_t>(HomeButtonAction::ReaderMenu);
  // EPUB reading orientation settings
  // 0 = portrait (default), 1 = landscape clockwise, 2 = inverted, 3 = landscape counter-clockwise
  uint8_t orientation = PORTRAIT;
  // Button layouts (front layout retained for migration only)
  uint8_t frontButtonLayout = BACK_CONFIRM_LEFT_RIGHT;
  uint8_t sideButtonLayout = PREV_NEXT;
  uint8_t frontButtonFollowOrientation = 0;
  uint8_t sideButtonFollowOrientation = 0;
  // Append successful dictionary lookups to /Vocabulary.txt (upstream #4294).
  uint8_t vocabularyHistoryEnabled = 0;
  // Front button remap (logical -> hardware)
  // Used by MappedInputManager to translate logical buttons into physical front buttons.
  uint8_t frontButtonBack = FRONT_HW_BACK;
  uint8_t frontButtonConfirm = FRONT_HW_CONFIRM;
  uint8_t frontButtonLeft = FRONT_HW_LEFT;
  uint8_t frontButtonRight = FRONT_HW_RIGHT;
  // BLE HID page-turner settings. The fixed map is 30 bytes and never allocates.
  uint8_t bluetoothEnabled = 0;
  bleinput::KeyMap bleKeyMap{};
  // Reader font settings
  uint8_t fontFamily = NOTOSANS;
  // Point size of the reader font. Only sizes the active family actually ships
  // are selectable; SdCardFontSystem::ensureLoaded() snaps this to the nearest
  // available size (and persists the snap) whenever the family changes.
  uint8_t fontPointSize = DEFAULT_FONT_POINT_SIZE;
  uint8_t lineSpacing = NORMAL;
  // Advanced line-height override as a percentage of the font's natural line
  // height: 0 = off (keep the 4-level + per-family factors), non-zero replaces
  // them with percent/100. See src/ReaderLineSpacing.h. Defaults to off, so an
  // old settings file needs no migration (see fromJson).
  uint8_t readerLineSpacingPercent = 0;
  uint8_t paragraphAlignment = JUSTIFIED;
  // Vertical page bottom alignment (upstream 8418166c). When on, every non-final
  // text-only page redistributes its leftover space between the lines so the
  // first line stays at the top and the last one reaches the content bottom
  // (capped at half a line height per gap). The chapter's final page stays
  // top-aligned. Part of the section cache key. Ignored while verticalText is
  // on: in vertical layout "lines" are right-aligned columns, and this setting
  // must not move them along the writing direction (see readerRenderSpec()).
  uint8_t verticalBottomAlign = 0;
  // Auto-sleep timeout setting (default 10 minutes). Legacy sleepTimeout enum values are migration-only.
  uint8_t sleepTimeoutMinutes = 10;
  // Power off after this many idle minutes on the standby face, 0 = never.
  // Deep sleep has no hardware path on Read Pico (its "off" is the PMU) and is
  // not implemented on the Plus port, so idle power-off replaces it there.
  // Enforced by StandbyActivity; a background worker or an attached USB cable
  // defers it.
  uint8_t idleShutdownMinutes = 0;
  // How long a connected STA may stay idle before NetworkStartup::pollIdle()
  // releases it. 0 = never auto-release; the UI exposes 0/30/.../240 s.
  uint8_t wifiIdleTimeoutSeconds = 60;
  // How the reader keeps the status-bar clock current. A per-minute update is a
  // full-page scan on Read Pico, so the power-conscious default only refreshes it
  // when the page is redrawn anyway.
  enum STATUS_BAR_CLOCK_UPDATE_MODE {
    STATUS_BAR_CLOCK_UPDATE_PAGE_TURN = 0,
    STATUS_BAR_CLOCK_UPDATE_MINUTE = 1,
    STATUS_BAR_CLOCK_UPDATE_MODE_COUNT
  };
  uint8_t statusBarClockUpdate = STATUS_BAR_CLOCK_UPDATE_PAGE_TURN;

  // E-ink refresh cadence, split into two settings (2026-10-29): whether the
  // reader ever pays a whole-screen GC16 on a page count, and how many pages the
  // interval is when it does. Off by default: 60 differential pages on hardware
  // left only the faint "thin paper" residue, so the flash is now opt-in.
  uint8_t periodicFullRefresh = 0;
  uint8_t readerRefreshPages = 15;
  // Legacy tier; migration-only (see fromJson). Kept so old settings files and
  // the web UI keep parsing.
  uint8_t refreshFrequency = REFRESH_STANDARD;
  // 翻页效果（仅 Read Pico 提供入口）：0 = 直接刷新，1 = 水波纹错相揭页。
  // / Page turn effect (Read Pico only): 0 = instant refresh, 1 = water-ripple reveal.
  uint8_t pageTurnEffect = 0;
  // Reader canvas policy (both grayscale panels): 1 = draw the page in B/W and
  // push it with the single-phase DU waveform; 0 = the 16-level canvas. Fast
  // turns cost text anti-aliasing and add ghosting (the scheduled GC16 clean
  // still runs).
  uint8_t fastPageTurn = 0;
  uint8_t hyphenationEnabled = 0;
  // PDF reader only: rejoin hard-wrapped OCR lines and collapse blank runs
  // before reflow (src/pdf/PdfLineMerge.h). Default off; it is a per-book
  // readability toggle, not a global typographic preference.
  // PDF reflow only. Default ON: the reported symptom is pages of ragged
  // one-line "paragraphs" and runs of blanks, and an option that is off leaves
  // that in place for every reader until they find the switch. Safe because the
  // merge is conservative where it matters -- a short line (poetry, table of
  // contents) still counts as a break, a sentence-final 。/.?! still stops the
  // merge, and a one-block-per-paragraph extraction comes out byte-identical
  // (test/pdf_line_merge pins all three, with mutation runs).  De-hyphenation is
  // separately OFF in pdf_merge::Options, which is what makes this default safe:
  // joining lines cannot fabricate a word, whereas gluing `and-` + `extraordinarily`
  // did (docs/engineering/pdf-xip.md). The reader turns the option off per book from
  // the PDF typography panel, row "智能合并断行".
  // The fromJson fallback uses this same constant: a key that is simply absent
  // from an older settings.json must mean "default", not "off".
  static constexpr uint8_t kPdfSmartLineMergeDefault = 1;
  uint8_t pdfSmartLineMerge = kPdfSmartLineMergeDefault;

  // Reader screen margin settings
  static constexpr uint8_t SCREEN_MARGIN_MIN = 5;
  static constexpr uint8_t SCREEN_MARGIN_MAX = 40;
  static constexpr uint8_t SCREEN_MARGIN_STEP = 5;
  uint8_t screenMargin = UiHighDpiProfile::enabled ? 25 : SCREEN_MARGIN_MIN;
  // OPDS download destination folder ("" = SD root). Global; edited from the
  // OPDS server list. Persisted via a category-less SettingInfo::String in
  // SettingsList.h, so it stays out of the on-device Settings screen.
  char opdsDownloadFolder[64] = "";
  // On-disk filename format for OPDS downloads (0=Author-Title default, 1=Title-Author,
  // 2=Title). See OpdsFilenameFormat. Persisted via a category-less SettingInfo::Enum,
  // edited from the OPDS server list; hidden from the on-device Settings screen.
  uint8_t opdsFilenameFormat = 0;
  // Hide battery percentage
  uint8_t hideBatteryPercentage = HIDE_NEVER;
  // Long-press page turn button behavior
  uint8_t longPressButtonBehavior = OFF;
  // Long-press Confirm function in EPUB reader (cycles through LONG_PRESS_MENU_FUNCTION values).
  // Defaults to Disabled so shortcut-based bookmark toggling remains opt-in.
  uint8_t longPressMenuFunction = LP_MENU_DISABLED;
  // UI Theme
  uint8_t uiTheme = CPY;
  // CPY row rhythm: 0 = comfortable, 1 = compact (more rows per screen; the
  // chrome — title band, tab bar, keyboard — keeps its size). INX ignores it.
  uint8_t uiDensity = 0;
  // One unified UI/content type scale. 0=compact, 1=standard, 2=large,
  // 3=extra large. Only targets with the external system font pack expose the
  // setting; other targets keep their built-in sizes. Defaults preserve each
  // panel's current look: ReadPico's 12/14/16 UI (large) and C3's 8/10/12
  // (compact).
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  uint8_t uiFontScale = 2;
#else
  uint8_t uiFontScale = 0;
#endif
  // UI scale for the logical viewport: 100 keeps the theme's authored size.
  // Values are percent (100..125, step 5); a 75% downscale is parked until the font faces are rebuilt cleanly at runtime (the probe showed mixed-size glyphs after a 125->75 change); the renderer maps design units to
  // native pixels and Typography selects the matching native font faces.
  uint8_t uiScalePercent = 100;
  // Show front-button hints along the bottom edge on non-touch devices.
  uint8_t showButtonHints = 1;
  // Dead storage: the INX layout variants are retired, but the field stays
  // at its index so every later stored setting keeps its position.
  uint8_t inxRecentLayout = 0;
  uint8_t inxLibraryLayout = static_cast<uint8_t>(InxItemLayout::Icons);
  uint8_t inxAppsLayout = static_cast<uint8_t>(InxItemLayout::Icons);
  uint8_t inxTabPosition = BoardConfig::hasTouch() ? INX_TAB_BOTTOM : INX_TAB_TOP;
  // Show and enable the Standby shortcut on the home screen.
  uint8_t standbyShortcutEnabled = 0;
  // Sunlight fading compensation
  uint8_t fadingFix = 0;
  // Power button return from footnotes (1 = enabled, 0 = disabled)
  uint8_t pwrBtnFootnoteBack = 1;
  // Use book's embedded CSS styles for EPUB rendering (1 = enabled, 0 = disabled)
  uint8_t embeddedStyle = 1;
  // Focus Reading - emphasizes the first part of words with bold
  uint8_t focusReadingEnabled = 0;
#if defined(CROSSPOINT_PLUS_PORT)
  // CPYOS's signature reader chrome is the toolbar sheet (Contents / Text /
  // Bookmarks / More over the live page). The shared default is the legacy
  // full-screen list, which is what this port shipped first and reads as the
  // wrong panel: a fresh install should match the product screenshots, and the
  // setting still lets anyone switch back.
  uint8_t readerMenuStyle = READER_MENU_TOOLBAR;
#else
  uint8_t readerMenuStyle = READER_MENU_LIST;
#endif
  // Image resampling inside the reader (see IMAGE_SCALING). Applies to inline
  // book images only; reader chrome and other activities are untouched.
  uint8_t imageScaling = IMAGE_SCALING_NEAREST;
  // SD card font family name (empty = use built-in fontFamily)
  char sdFontFamilyName[32] = "";
  // Prefer the internal Flash cache for the selected SD reader font.
  uint8_t sdFontFlashPreload = 0;
  // Dictionary folder name under /dictionaries (empty = no dictionary)
  char dictionaryName[32] = "";
  // Master switch for SD-card plugin discovery/execution. Clean installs keep
  // it disabled; the settings migration enables it once for users who already
  // have plugin folders on the card so a firmware update never silently
  // disables an existing setup.
  uint8_t pluginsEnabled = 0;
  // Show hidden files/directories (starting with '.') in the file browser (0 = hidden, 1 = show)
  uint8_t showHiddenFiles = 0;
  // Physical-button audio feedback level. Surfaced only by capable builds.
#if CROSSPOINT_CAP_SOUND_FEEDBACK
  uint8_t soundFeedbackLevel = SOUND_FEEDBACK_MEDIUM;
#else
  uint8_t soundFeedbackLevel = SOUND_FEEDBACK_OFF;
#endif
  // Speaker volume (0..100) for UI cues and the future voice client. Changed by
  // the side volume keys outside the reader (vendor behaviour); not a settings
  // row, so it needs no new i18n key.
  uint8_t audioVolume = 80;
  // Network transport chosen at boot (official firmware semantics: setting +
  // reboot, never an automatic switch). 4G requires a detected modem.
  static constexpr uint8_t NETWORK_WIFI = 0;
  static constexpr uint8_t NETWORK_CELLULAR = 1;
  uint8_t networkType = NETWORK_WIFI;
#if FREEINK_CAP_HAPTIC
  uint8_t hapticFeedbackLevel = HAPTIC_FEEDBACK_MEDIUM;
#endif
#if CROSSPOINT_CAP_BUZZER_FEEDBACK
  // On by default: strength 5 is a 35 us click, and the whole point of the
  // feature is feedback the user does not have to discover.
  uint8_t buzzerFeedbackSource = BUZZER_FEEDBACK_BOTH;
  uint8_t buzzerPitch = BUZZER_PITCH_SOFT;
  // 0-50 = single pulse 5-300 us; 51-100 = PWM tone at buzzerPitch, 10-30%
  // duty. One continuous control instead of a list of presets.
  uint8_t buzzerStrength = 5;
#endif
  // Show the title and author read from inside each book rather than its
  // filename. Users can disable this to make index rebuilds skip EPUB parsing.
  uint8_t libraryUseMetadata = 1;
  // Remove a book from the Recent Books list when its End-of-Book screen is reached (0 = off, 1 = on)
  uint8_t removeReadBooksFromRecents = 0;
  // Move epub to /Read/ folder on SD card when finished (0 = disabled, 1 = enabled)
  uint8_t moveFinishedToReadFolder = 0;
  // Short press Back goes to file browser instead of home (0 = disabled, 1 = enabled)
  uint8_t backShortToFileBrowser = 0;
  // Apps menu visibility. Set bits hide stable app IDs.
  static constexpr uint8_t APPS_CATALOG_VERSION = 1;
  uint32_t hiddenAppsMask = appVisibility::DEFAULT_HIDDEN_APPS_MASK;
  uint8_t appsCatalogVersion = APPS_CATALOG_VERSION;
  uint8_t buddyClaimed = 0;
  // Image rendering mode in EPUB reader
  uint8_t imageRendering = IMAGES_DISPLAY;
  // Motion-based page turning (tilt or shake); needs an IMU.
  uint8_t motionPageTurn = MOTION_OFF;
  // Master reader-touch toggle on boards with a touch controller.
  uint8_t touchReaderControls = TOUCH_READER_ON;
  // One-shot first-run map of the reader's tap zones. Persisted so it appears
  // exactly once per device; there is deliberately no "show again" entry.
  uint8_t readerGestureHintSeen = 0;
  // One-shot notice that the PDF reader turns the radio off while it is open
  // (it never needs the network, and the Wi-Fi stack is what fragments the
  // PSRAM that page rendering depends on).  Separate from the gesture hint:
  // that one is about touch, this one is about a side effect on connectivity.
  uint8_t pdfWifiHintSeen = 0;
  // Which gestures turn the page in each direction (PAGE_TURN_GESTURE).
  // Default to tap-or-swipe: a plain tap on the left/right third is the most
  // discoverable page turn on a touch panel. Users who mis-tap can switch
  // either direction back to swipe-only in the reader settings.
  uint8_t pageTurnGesture = TAP_AND_SWIPE;
  uint8_t previousPageGesture = TAP_AND_SWIPE;
  // 翻页方向：左右对调阅读器的点击区与滑动方向，给左手握持的用户。0 = 正常，
  // 1 = 对调（点左边翻下一页、往右滑翻下一页）。
  //
  // 只作用于阅读器：这是拿着书看时才有的握持问题，设置页和其它 App 不受影响。
  // 与 rtlBook（日漫竖排那种由右往左读的书）做 XOR，所以两者叠加时互相抵消，
  // 而不是各转一次变成没转。
  // / Page-turn direction: mirror the reader's tap zones and swipe directions for
  // users who hold the device in the other hand. 0 = normal, 1 = mirrored (tapping
  // the left side advances, swiping right advances).
  //
  // Reader-only on purpose: this is a holding-the-book problem, so settings pages
  // and other apps are untouched. XORed with rtlBook (right-to-left books such as
  // vertical Japanese), so the two cancel rather than each flipping the result.
  uint8_t pageTurnDirection = 0;
  // Reader tap-zone layout (TAP_ZONE_MODE). LEGACY is the default so an
  // existing reader sees no change at all; CUSTOM uses the grid below.
  uint8_t tapZoneMode = TAP_ZONE_MODE_LEGACY;
  // Set once the custom grid has been edited (or explicitly reset). Switching
  // to CUSTOM the first time seeds the grid from the legacy configuration;
  // after that the user's grid survives a trip back to LEGACY.
  uint8_t tapZonesCustomized = 0;
  // Short action of the 3x3 grid (tapzones::Action, row-major). The default
  // reproduces the legacy thirds: left column back, right column forward, the
  // centre cell opens the menu and the rest of the centre column turns forward.
  uint8_t tapZones[9] = {
      tapzones::PREV, tapzones::NEXT, tapzones::NEXT,  // top row
      tapzones::PREV, tapzones::MENU, tapzones::NEXT,  // middle row
      tapzones::PREV, tapzones::NEXT, tapzones::NEXT,  // bottom row
  };
  // Long-press action of the 3x3 grid (tapzones::LongAction, same layout).
  uint8_t tapZonesLong[9] = {
      tapzones::LONG_NONE, tapzones::LONG_NONE, tapzones::LONG_NONE,  // top row
      tapzones::LONG_NONE, tapzones::LONG_NONE, tapzones::LONG_NONE,  // middle row
      tapzones::LONG_NONE, tapzones::LONG_NONE, tapzones::LONG_NONE,  // bottom row
  };
  // Six small edge zones (tap-only), in tapzones::Grid::miniCell order:
  // 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right, 4 top-middle,
  // 5 bottom-middle.
  uint8_t miniZones[6] = {tapzones::NONE, tapzones::NONE, tapzones::NONE,
                          tapzones::NONE, tapzones::NONE, tapzones::NONE};
  // Reader menu open gesture (SHOW_READER_MENU: off / center tap / bottom-edge
  // up-swipe). Only surfaced on home-key boards, where Home is the capacitive
  // key and the bottom edge is free; elsewhere it stays at the Tap default.
  uint8_t showReaderMenu = READER_MENU_TAP;
  // Frontlight quick-panel state. Brightness and warmth remain persisted even
  // when restore-on-wake is disabled.
  uint8_t frontlightBrightness = 60;
  uint8_t frontlightWarmth = 50;
  uint8_t frontlightOn = 0;
  // Frontlight hardware presence (E-Ink4 Plus ships with and without the LED
  // pair; no firmware can detect it, so the user states it once).
  uint8_t frontlightPresent = 1;
  uint8_t frontlightProbed = 0;   // automatic current-delta probe has run
  // Revision of the automatic probe that produced the two fields above. Older
  // builds probed at 50 % and required an 8 mA delta, which at the vendor's
  // 10 % PWM ceiling treated a real light as absent; anything below the
  // current revision re-arms the probe once.
  uint8_t frontlightProbeRev = 0;
  uint8_t cellularPresent = 0;    // 4G module answered AT
  uint8_t cellularProbed = 0;
  uint8_t frontlightRestoreOnWake = 1;
  // Language setting (Language enum index). Fresh devices start in English and
  // choose their UI language and matching content profile in the startup guide.
  // Resolved out-of-line in CrossPointSettings.cpp so the generated
  // I18nKeys.h header doesn't leak into every consumer of this header.
  // Factory reset reconstructs the settings and the startup guide asks again.
  uint8_t language = defaultLanguageIndex();
  ContentProfile contentProfile = ContentProfile::Global;
  // Exact version of the startup guide last completed. Zero/missing means never completed.
  uint8_t onboardingVersion = 0;
  // Keyboard layouts the user can reach, using keyboard_layouts::ALL table bits.
  // 0 means "not configured", resolved to the UI language's layout plus English.
  // Any other value is an explicit choice and is used as-is: the language of the
  // books someone reads is not necessarily the language of their UI.
  // See keyboard_layouts:: for the bit assignment and the defaulting rules.
  uint16_t keyboardLayouts = 0;
  // Quick Resume: keep current content visible with moon icon instead of showing a static sleep screen.
  uint8_t quickResumeSleepScreen = QUICK_RESUME_NEVER;
  // OTA update channel preference (0 = stable, 1 = nightly).
  uint8_t otaNightlyEnabled = 0;
  // Reading Analytics suite settings.
  // Daily reading goal target (DAILY_GOAL_TARGET enum index).
  uint8_t dailyGoalTarget = DAILY_GOAL_30_MIN;
  // Achievement tracking + unlock popups (1 = enabled, 0 = disabled).
  uint8_t achievementsEnabled = 1;
  uint8_t achievementPopups = 0;
  // JJWXC daily check-in reminder (private book source only; the Settings row is
  // gated by CROSSPOINT_BOOKSOURCE_JJWXC). OFF by default: the user turns it on
  // from the sign-in dialog/calendar, and only then does the global popup appear.
  // The popup checkbox writes this same field, so every control agrees.
  uint8_t jjwxcSignInReminder = 0;

  static constexpr uint8_t WIFI_IDLE_TIMEOUT_MIN_SECONDS = 0;  // 0 = disabled
  static constexpr uint8_t WIFI_IDLE_TIMEOUT_MAX_SECONDS = 240;
  static constexpr uint8_t WIFI_IDLE_TIMEOUT_STEP_SECONDS = 30;
  static constexpr uint8_t DEFAULT_WIFI_IDLE_TIMEOUT_SECONDS = 60;

  static constexpr uint8_t MIN_SLEEP_TIMEOUT_MINUTES = 1;
  static constexpr uint8_t SLEEP_TIMEOUT_NEVER_MINUTES = 31;
  static constexpr uint8_t MAX_SLEEP_TIMEOUT_MINUTES = SLEEP_TIMEOUT_NEVER_MINUTES;

  // Callback to resolve SD card font IDs. Set by SdCardFontSystem::begin().
  // Returns font ID or 0 if not found.
  using SdFontIdResolver = int (*)(void* ctx, const char* familyName, uint8_t pointSize);
  SdFontIdResolver sdFontIdResolver = nullptr;
  void* sdFontResolverCtx = nullptr;

  uint16_t getPowerButtonDuration() const {
    return (shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::SLEEP) ? 10 : 400;
  }

  // Transient per-book font override (A5: an EPUB-embedded font). Deliberately
  // NOT persisted and NOT written by toJson/fromJson: the reader sets it when it
  // opens a book that carries a loadable embedded font and clears it on exit, so
  // it never leaks into another book or into settings editors. 0 = use the
  // configured font. Honoured by getReaderFontId(), so every consumer
  // (readerRenderSpec, dictionaries, footnotes) follows it with one assignment.
  int readerFontOverrideId = 0;

  int getReaderFontId() const;

  // Drop the SD font selection and fall back to the built-in family. Legacy
  // profiles persist a built-in size; the high-density profile keeps the saved size
  // and resolves the available 12pt fallback without a settings migration.
  void clearSdFontFamily();

  // Switch to the built-in scalable reader face at `pointSize`. Used when a
  // fixed .cpfont family does not ship the size the user picked: the size stays,
  // but the bitmap family no longer owns the page. Does not save; the settings
  // editor owns the persistence point.
  void useBuiltinReaderFontAt(uint8_t pointSize);

  // Resolved status-bar composition. Consumers read the spec; only settings
  // editors read the raw fields.
  //
  // Deliberately NOT built under storeMutex: every field it reads is a single
  // byte, so a concurrent settings write can never produce a corrupt value —
  // only a snapshot mixing pre- and post-change fields. That costs at most one
  // e-ink frame drawn with a mixed status bar, which self-corrects on the next
  // refresh. Locking here would instead put a mutex on the render path and
  // stall it behind the SD write inside saveToFile(). Don't add one back.
  struct StatusBarSpec {
    bool showChapterPageCount = false;
    bool showBookProgressPercent = false;
    uint8_t titleMode = HIDE_TITLE;  // STATUS_BAR_TITLE
    bool showBattery = false;
    bool showBatteryPercent = false;
    uint8_t clockMode = STATUS_BAR_CLOCK_HIDE;  // STATUS_BAR_CLOCK_MODE
    bool clock12h = false;
    uint8_t progressBarMode = HIDE_PROGRESS;  // STATUS_BAR_PROGRESS_BAR
    uint8_t progressBarHeightPx = 0;          // (thickness+1)*2; 0 when the bar is hidden
    uint8_t xtcMode = XTC_STATUS_BAR_HIDE;    // XTC_STATUS_BAR_MODE

    bool showsProgressBar() const { return progressBarMode != HIDE_PROGRESS; }
    bool showsTitle() const { return titleMode != HIDE_TITLE; }
    bool showsClock() const { return clockMode != STATUS_BAR_CLOCK_HIDE; }
    bool textLaneVisible() const {
      return showChapterPageCount || showBookProgressPercent || showsTitle() || showBattery || showsClock();
    }
  };
  StatusBarSpec statusBarSpec() const;

  // Resolved text-rendering configuration for the Epub layout engine. The
  // viewport is renderer/orientation-derived, so the caller supplies it —
  // passing it in keeps a spec from ever existing in a half-filled state.
  // Unlocked for the same reason as statusBarSpec(); see the note above.
  ReaderRenderSpec readerRenderSpec(uint16_t viewportWidth, uint16_t viewportHeight) const;

  static const char* getFilePath() { return "/.crosspoint/settings.json"; }
  // Keep the UI language and service region in sync; preserve app visibility.
  // The caller persists the resulting settings.
  void applyLanguageSelection(uint8_t languageIndex);
  bool loadFromFile();
  void toJson(JsonDocument& doc) const;
  bool fromJson(JsonVariantConst doc);

  static void validateFrontButtonMapping(CrossPointSettings& settings);
  static uint8_t sleepTimeoutEnumToMinutes(uint8_t legacyValue);

 private:
  bool loadFromBinaryFile();
  bool migrateLanguageBinaryFile();

 public:
  float getReaderLineCompression() const;
  unsigned long getSleepTimeoutMs() const;
  // Idle-shutdown deadline while the standby overlay is up; 0 = disabled.
  unsigned long getIdleShutdownMs() const;
  // Pages between reader full refreshes; INT_MAX when the cadence is off.
  int getRefreshFrequency() const;
  // Number of system-UI pushes between periodic FULL GC16 sweeps, derived from
  // the same refreshFrequency setting (bounded mapping; never disabled).
  uint8_t getUiRefreshInterval() const;
  // Daily reading goal in milliseconds, derived from dailyGoalTarget.
  uint64_t getDailyGoalMs() const;
};

static_assert(CrossPointSettings::CURRENT_ONBOARDING_VERSION > 0);
static_assert(CrossPointSettings::CURRENT_ONBOARDING_VERSION < UINT8_MAX);
static_assert(!CrossPointSettings::requiresOnboarding(CrossPointSettings::CURRENT_ONBOARDING_VERSION));
static_assert(CrossPointSettings::requiresOnboarding(0));
static_assert(CrossPointSettings::requiresOnboarding(CrossPointSettings::CURRENT_ONBOARDING_VERSION + 1));

// Helper macro to access settings
#define SETTINGS CrossPointSettings::getInstance()
