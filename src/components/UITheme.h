#pragma once

#include <EpdFontFamily.h>

#include <functional>
#include <memory>

#include "CrossPointSettings.h"
#include "components/themes/BaseTheme.h"

class UITheme {
  // Static instance
  static UITheme instance;

 public:
  enum class TextVerticalAlignment { TOP, CENTER, BOTTOM };

  UITheme();
  static UITheme& getInstance() { return instance; }

  const ThemeMetrics& getMetrics() const;
  const BaseTheme& getTheme() const { return *currentTheme; }
  // Themes that drive the modern shell (main tabs, theme-metric row geometry,
  // FreeInkUI theme tokens). INX retires once CPY has proven itself.
  bool usesModernLayout() const {
    return currentType == CrossPointSettings::UI_THEME::INX || currentType == CrossPointSettings::UI_THEME::CPY;
  }
  bool hasMainTabs() const { return usesModernLayout(); }
  // CPY-specific page shapes that are not user-selectable layouts (the home
  // dashboard replaces the InxRecent layout setting).
  bool usesCpyLayout() const { return currentType == CrossPointSettings::UI_THEME::CPY; }
  bool showSelectionCursor() const;
  Rect getScreenSafeArea(const GfxRenderer& renderer, bool hasFrontButtonHints = false,
                         bool hasSideButtonHints = false);
  static void drawCenteredText(const GfxRenderer& renderer, Rect screen, int fontId, int y, const char* text,
                               bool black = true, EpdFontFamily::Style style = EpdFontFamily::REGULAR);
  // Wraps only overflowing text, then aligns the complete line block within bounds.
  static void drawCenteredWrappedText(const GfxRenderer& renderer, Rect bounds, int fontId, const char* text,
                                      int maxLines, bool black = true,
                                      EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                                      TextVerticalAlignment verticalAlignment = TextVerticalAlignment::CENTER);
  void reload();
  void setTheme(CrossPointSettings::UI_THEME type);
  static int getNumberOfItemsPerPage(const GfxRenderer& renderer, bool hasHeader, bool hasTabBar, bool hasButtonHints,
                                     bool hasSubtitle, int extraReservedHeight = 0);
  static std::string getCoverThumbPath(std::string coverBmpPath, int coverHeight);
  static UIIcon getFileIcon(const std::string& filename);
  static int getStatusBarHeight();
  static int getStatusBarTextTopPadding(const GfxRenderer& renderer);
  static int getProgressBarHeight();

 private:
  BaseTheme fallbackTheme;
  const ThemeMetrics* currentMetrics = &BaseMetrics::values;
  std::unique_ptr<BaseTheme> ownedTheme;
  BaseTheme* currentTheme = &fallbackTheme;
  CrossPointSettings::UI_THEME currentType = CrossPointSettings::UI_THEME::CPY;
  mutable ThemeMetrics adjustedMetrics;
  mutable bool metricsValid = false;
  mutable bool metricsForButtonHints = false;
  mutable bool metricsForCompactDensity = false;
};

// Helper macro to access current theme
#define GUI UITheme::getInstance().getTheme()
