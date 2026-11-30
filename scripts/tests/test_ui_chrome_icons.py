"""Exercise production chrome drawing and maintained-SVG generation."""
from pathlib import Path
import importlib.util
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

# `from test_reading_ui_regressions import ...` is a sibling import: it only resolves when
# this directory is on sys.path, which `python3 -m unittest scripts.tests.<module>` does not
# arrange.
sys.path.insert(0, str(Path(__file__).resolve().parent))

from test_reading_ui_regressions import ROOT, method, run_cpp
from test_builtin_font_shrink import rows

HEADER = ROOT / 'src/components/icons/uiChromeIcons.h'


def arrays(text):
    return {name: bytes(int(value, 16) for value in re.findall(r'0x([0-9A-Fa-f]{2})', body))
            for name, body in re.findall(r'uint8_t\s+(\w+)\[\]\s*=\s*\{([^}]+)\}', text)}


class UiChromeIconTest(unittest.TestCase):
    def test_native_dimensions_and_white_padding(self):
        data = arrays(HEADER.read_text())
        # Every manifest entry must land as a native 56px tab bitmap: an entry
        # without an array (or an array nobody asked for) is a stale header.
        manifest = (ROOT / 'src/components/icons/uiChromeIcons.manifest').read_text()
        entries = [line.split('=')[0].strip() for line in manifest.splitlines() if '=' in line]
        self.assertTrue(entries)
        for entry in entries:
            self.assertIn(f'icon_{entry.replace("-", "_")}_56_bits', data)
        # The non-manifest chrome the theme draws directly.
        self.assertEqual(len(data), len(entries) + 6)
        for name, bits in data.items():
            size = 56 if name.endswith('_56_bits') else 48 if name.endswith('_48_bits') else 32 if name.endswith('_32_bits') else 24 if name.endswith('_24_bits') else None
            self.assertEqual(len(bits), size * ((size + 7) // 8) if size else 80)
            if name.endswith('_56_bits'):
                self.assertEqual(bits[:7], b'\xff' * 7)
                self.assertEqual(bits[-7:], b'\xff' * 7)
            self.assertTrue(any(byte != 255 for byte in bits))

    @unittest.skipUnless(shutil.which('rsvg-convert') and importlib.util.find_spec('PIL'),
                         'icon regeneration needs rsvg-convert and Pillow (the SDK generator)')
    def test_regeneration_matches_resources(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'chrome.h'
            subprocess.run([sys.executable, str(ROOT / 'scripts/build_ui_chrome_icons.py'),
                            '--out', str(output)], check=True)
            self.assertEqual(arrays(output.read_text()), arrays(HEADER.read_text()))
            first = output.read_bytes()
            subprocess.run([sys.executable, str(ROOT / 'scripts/build_ui_chrome_icons.py'),
                            '--out', str(output)], check=True)
            self.assertEqual(first, output.read_bytes())
            for manifest, header in (('listIcons', 'listIcons48'), ('readerToolbarIcons', 'readerToolbarIcons48')):
                command = [sys.executable, str(ROOT / 'freeink-sdk/libs/assets/Icons/tools/gen_icons.py'),
                           '--manifest', str(ROOT / f'src/components/icons/{manifest}.manifest'),
                           '--svgdir', str(ROOT / 'src/components/icons/sources/lucide'),
                           '--sizes', '48', '--out', str(output)]
                subprocess.run(command, check=True)
                self.assertEqual(arrays(output.read_text()),
                                 arrays((ROOT / f'src/components/icons/{header}.h').read_text()))
                first = output.read_bytes()
                subprocess.run(command, check=True)
                self.assertEqual(first, output.read_bytes())

    def test_tab_pixels_use_target_bitmap_without_resampling(self):
        # Each tab resolves to its own 56px bitmap and hands the renderer that
        # bitmap's own dimensions: an upscaled 32px source (the old search icon)
        # would show up here as a 32x32 source.
        source = (ROOT / 'src/components/themes/cpy/CpyTheme.cpp').read_text()
        run_cpp(r'''
#include <cassert>
#include <initializer_list>
#include <vector>
#include "Icon.h"
#include "activities/MainTab.h"
#include "components/icons/uiChromeIcons.h"
struct GfxRenderer {
  struct Call { const uint8_t* bits; int w,h,x,y,dw,dh; bool black; };
  mutable std::vector<Call> calls;
  void drawMaskAA(const uint8_t* bits,int w,int h,int x,int y,int dw,int dh,bool,bool black) const {
    calls.push_back({bits,w,h,x,y,dw,dh,black});
  }
};
constexpr int kIconSize = UiHighDpiProfile::enabled ? 40 : 38;
const freeink::Icon* highDpiTabIcon(MainTab);
void drawIconScaled(const GfxRenderer&,const freeink::Icon&,int,int,int);
''' + method(source, 'void drawIconScaled(')
                   + method(source, 'const freeink::Icon* highDpiTabIcon(') + r'''
int main() {
  const MainTab tabs[] = {MainTab::Recent, MainTab::Library, MainTab::Apps, MainTab::Settings};
  const freeink::Icon* seen[4] = {};
  for (int i=0;i<4;++i) {
    const freeink::Icon* icon = highDpiTabIcon(tabs[i]);
    assert(icon != nullptr);
    // Native 56px art, never an upscaled 32px asset.
    assert(icon->w == 56 && icon->h == 56);
    // One source per tab: no two tabs may share a glyph.
    for (int j=0;j<i;++j) assert(seen[j] != icon);
    seen[i] = icon;
    GfxRenderer r;
    drawIconScaled(r,*icon,10,20,kIconSize);
    assert(r.calls.size() == 1);
    const auto& call = r.calls.front();
    // The source geometry is passed through untouched (the renderer, not the
    // theme, owns any scaling) and the target box is the tab icon size.
    assert(call.bits == icon->bits);
    assert(call.w == 56 && call.h == 56);
    assert(call.dw == kIconSize && call.dh == kIconSize);
    assert(call.x == 10 && call.y == 20);
  }
  // The fourth tab ("apps") used to render a 32px search glyph upscaled to 40;
  // it must now be the 56px search art like every other tab.
  assert(seen[2] == &icon_tab_search_56);
  assert(highDpiTabIcon(MainTab::None) == nullptr);
}
''', include_dirs=(ROOT / 'src', ROOT / 'freeink-sdk/libs/assets/Icons/include'),
                defines=('CROSSMUX_UI_PROFILE_HIGH_DPI',))

    def test_battery_fill_charge_bounds_and_orientation(self):
        # The battery keeps two shapes: the legacy rectangle outline and the CPY
        # capsule. Both must keep the fill inside the icon, clamp at 100% and
        # leave room for the charging bolt.
        source = (ROOT / 'src/components/themes/BaseTheme.cpp').read_text()
        run_cpp(r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <initializer_list>
#include "Icon.h"
#include "components/icons/uiChromeIcons.h"
struct Rect {int x,y,width,height;};
struct { bool charging=false; bool isBatteryCharging() const {return charging;} } powerManager;
struct UITheme {
  bool cpy=true;
  static UITheme& getInstance() { static UITheme theme; return theme; }
  bool usesCpyLayout() const { return cpy; }
};
struct GfxRenderer {
  mutable int fills=0, masks=0, lines=0, rounded=0;
  mutable Rect lastFill{}, lastFillRect{}, lastMask{};
  mutable int lastRadius=-1;
  // The charging bolt is a mask drawn in white; only inked masks are outline.
  void drawMaskAA(const uint8_t*,int w,int h,int x,int y,int dw,int dh,bool,bool black) const {
    if (black) ++masks;
    lastMask={x,y,dw,dh}; assert(w==dw && h==dh);
  }
  void fillRect(int x,int y,int w,int h,bool=true) const {
    ++fills; lastFillRect={x,y,w,h};
    assert(w>0 && h>0);
  }
  // Only inked lines count as the outline; the bolt is drawn in white.
  void drawLine(int x,int y,int right,int bottom,bool state=true) const {
    if (state) ++lines;
    assert(x>=0 && right<=32 && y>=0 && bottom<=20);
  }
  void drawRoundedRect(int x,int y,int w,int h,int radius,int r2,bool) const {
    ++rounded; lastRadius=radius; lastFill={x,y,w,h};
    assert(w==32 && h==20 && radius==2 && r2==10);
  }
  void drawPixel(int x,int y,bool=true) const { assert(x>=0 && x<32 && y>=0 && y<20); }
};
struct BaseTheme {
  static void drawBatteryOutline(const GfxRenderer&,int,int,int,int);
  static void drawBatteryLightningBolt(const GfxRenderer&,int,int);
  void fillBatteryIcon(const GfxRenderer&,Rect,uint16_t) const;
};
''' + method(source, 'void drawTransparentBitmap(')
                   + method(source, 'void BaseTheme::drawBatteryOutline(')
                   + method(source, 'void BaseTheme::drawBatteryLightningBolt(')
                   + method(source, 'void BaseTheme::fillBatteryIcon(') + r'''
int main() {
  auto& theme=UITheme::getInstance();
  for (bool cpy : {false,true}) for (bool charging : {false,true}) {
    theme.cpy=cpy; powerManager.charging=charging;
    int previous=-1;
    for (uint16_t percent : {0,1,50,99,100,150}) {
      GfxRenderer r;
      BaseTheme::drawBatteryOutline(r,0,0,32,20);
      BaseTheme{}.fillBatteryIcon(r,{0,0,32,20},percent);
      // Exactly one outline shape: the CPY capsule, the high-DPI mask, or the
      // legacy rectangle ring.
      assert(r.rounded + r.masks + (r.lines>0?1:0) == 1);
      if (cpy) {
        // Capsule: one rounded outline over the whole icon, no stray ring.
        assert(r.lastRadius==2 && r.lines==0 && r.masks==0);
      } else assert(r.fills<=1);
      // The fill is a strict subset of the icon and never overflows it.
      assert(r.lastFillRect.x>=0 && r.lastFillRect.y>=0);
      assert(r.lastFillRect.x+r.lastFillRect.width<=32);
      assert(r.lastFillRect.y+r.lastFillRect.height<=20);
      assert(r.lastFillRect.width>=0);
      // Wider percentage never shrinks the fill, and 100 caps it.
      if (!charging) {
        assert(r.lastFillRect.width>=previous);
        previous=r.lastFillRect.width;
      }
      // Charging reserves a minimum so the bolt stays legible.
      if (charging) assert(r.lastFillRect.width>=8);
    }
    if (charging) {
      // Bolt pixels are drawn inside the icon.
      GfxRenderer r;
      BaseTheme{}.fillBatteryIcon(r,{0,0,32,20},0);
      assert(r.lastFillRect.width>=8);
    }
  }
  // A fill that cannot fit draws nothing at all.
  theme.cpy=false; powerManager.charging=false;
  for (Rect tiny : {Rect{0,0,4,3},Rect{0,0,5,4},Rect{0,0,0,0}}) {
    GfxRenderer r;
    BaseTheme{}.fillBatteryIcon(r,tiny,100);
    if (tiny.width-5<=0 || tiny.height-4<=0) assert(r.fills==0);
  }
}
''', include_dirs=(ROOT / 'src', ROOT / 'freeink-sdk/libs/assets/Icons/include'),
                defines=('CROSSMUX_UI_PROFILE_HIGH_DPI',))

    def test_footer_descenders_and_estimate_fit_the_status_line(self):
        faces = {}
        directory = ROOT / 'lib/EpdFont/builtinFonts'
        for name in ('notosans_12_regular', 'notosans_14_regular', 'notosans_cjk_12', 'ubuntu_12_regular'):
            source = (directory / f'{name}.h').read_text()
            metadata = source.split(f'static const EpdFontData {name} = {{')[1].split('};')[0].split(',')
            advance, ascender = int(metadata[4]), int(metadata[5])
            glyphs = rows(source, 'Glyphs')
            if name == 'notosans_cjk_12':
                source += (directory / 'notosans_cjk_common_intervals.h').read_text()
            intervals = rows(source, 'Intervals')
            lookup = {cp: glyphs[offset + cp - first] for first, last, offset in intervals
                      for cp in range(first, last + 1)}
            faces[name] = advance, ascender, lookup
        advance = faces['notosans_12_regular'][0]
        for name, chars in (('notosans_12_regular', 'gypjqQ'), ('notosans_cjk_12', '中阅读梦海'),
                            ('ubuntu_12_regular', 'אבג')):
            height, ascender, glyphs = faces[name]
            offset = int((advance - height) / 2)  # C++ truncates toward zero.
            for char in chars:
                glyph = glyphs[ord(char)]
                self.assertLessEqual(offset + ascender - glyph[4] + glyph[1], advance, char)
        estimate_advance, estimate_ascender, estimate_glyphs = faces['notosans_14_regular']
        marker = estimate_glyphs[ord('~')]
        marker_bottom = int((advance - estimate_advance) / 2) + estimate_ascender - marker[4] + marker[1]
        self.assertLessEqual(marker_bottom, advance)

    def test_reader_footer_geometry_with_all_status_fields(self):
        # The reader status line with every optional field enabled: progress
        # counter, clock, battery, bookmark/bluetooth markers and the chapter
        # title all share one band and must not collide or leave the panel.
        source = (ROOT / 'src/components/themes/BaseTheme.cpp').read_text()
        layout_source = (ROOT / 'src/components/UITheme.cpp').read_text()
        run_cpp(r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "PanelInsets.h"
constexpr int READER_STATUS_FONT_ID=11, READER_ESTIMATE_FONT_ID=12;
namespace EpdFontFamily { enum Style { REGULAR, BOLD }; }
struct Rect { int x,y,width,height; };
struct CrossPointSettings {
 enum STATUS_BAR_PROGRESS_BAR { BOOK_PROGRESS=1 };
 enum { STATUS_BAR_CLOCK_HIDE=0, STATUS_BAR_CLOCK_LEFT=1, STATUS_BAR_CLOCK_RIGHT=2 };
 struct Spec {
   bool showBookProgressPercent=true,showChapterPageCount=true,showBattery=true,showBatteryPercent=true;
   int clockMode=STATUS_BAR_CLOCK_LEFT,progressBarMode=BOOK_PROGRESS,progressBarHeightPx=4;
   bool clock12h=false;
   bool showsProgressBar() const {return progressBarMode!=0;}
   bool showsClock() const {return clockMode!=0;}
   bool textLaneVisible() const {return true;}
 } spec;
 Spec statusBarSpec() const {return spec;}
} SETTINGS;
struct {
  uint16_t getBatteryPercentage() const {return 100;}
  bool batteryPercentageKnown() const {return true;}
  uint16_t batteryDisplayPercent() const {return 100;}
} powerManager;
namespace bleinput { bool connected=false; bool isConnected() {return connected;} }
namespace TimeUtils { bool formatCurrentTime(char* text,size_t,bool) { std::strcpy(text,"23:59"); return true; } }
struct BoardConfig { static bool isEegoA4() { return false; } };
struct GfxRenderer {
  enum Orientation { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise };
  int width=684,height=1216,top=5,right=5,bottom=8,left=5;
  int footerLineHeight=34;
  Orientation orientation=Portrait;
  mutable std::vector<Rect> texts;
  int getScreenWidth() const {return width;} int getScreenHeight() const {return height;}
  Orientation getOrientation() const {return orientation;}
  void getOrientedViewableTRBL(int* t,int* r,int* b,int* l) const {*t=top;*r=right;*b=bottom;*l=left;}
  int getLineHeight(int font) const {return font==READER_ESTIMATE_FONT_ID?40:font==READER_STATUS_FONT_ID?footerLineHeight:34;}
  int getTextHeight(int font) const {return getLineHeight(font);}
  int getFontAscenderSize(int font) const {return getLineHeight(font)-6;}
  int getTextWidth(int font,const char* text) const {return std::strlen(text)*(font==READER_ESTIMATE_FONT_ID?20:16);}
  int getTextWidth(int font,const char* text,EpdFontFamilyStyle) const {return getTextWidth(font,text);}
  void drawText(int font,int x,int y,const char* text,bool=true,EpdFontFamilyStyle=EpdFontFamilyStyle::REGULAR) const {
    if (!*text) return;
    // The larger estimate face only draws the marker glyph.
    Rect rect{x,y,getTextWidth(font,text),font==READER_ESTIMATE_FONT_ID?5:getLineHeight(font)};
    assert(x>=left && x+rect.width<=width-right);
    assert(y>=0 && y+rect.height<=height-bottom);
    for (auto old : texts) assert(rect.x+rect.width<=old.x || old.x+old.width<=rect.x);
    texts.push_back(rect);
  }
  std::string truncatedText(int,const char*,int maxWidth) const {
    assert(maxWidth>0); return std::string(maxWidth/16,'L');
  }
  void fillRect(int x,int y,int w,int h,bool=true) const {
    assert(w>=0 && h>0);
    assert(x>=0 && x+w<=width && y>=0 && y+h<=height);
  }
};
struct Metrics { int batteryWidth=32,batteryHeight=20,statusBarHorizontalMargin=14,statusBarVerticalMargin=48,
                 progressBarMarginTop=1; };
struct BaseTheme {
  static constexpr int STATUS_NUMERIC_FONT_ID=13, batteryPercentSpacing=4;
  static void drawBatteryOutline(const GfxRenderer& r,int x,int y,int w,int h) {
    assert(x>=r.left && x+w<=r.getScreenWidth()-r.right);
    assert(y+h<=r.getScreenHeight()-r.bottom);
  }
  void fillBatteryIcon(const GfxRenderer&,Rect,uint16_t) const {}
  void drawBatteryLeft(const GfxRenderer&,Rect,bool) const;
  static void drawStatusBar(GfxRenderer&,float,int,int,std::string,int,int,bool,bool,bool);
};
struct UITheme {
  static UITheme& getInstance() {static UITheme theme;return theme;}
  Metrics getMetrics() const {return {};}
  int getStatusBarHeight() const {return 48+10;}
  int getCornerRadius() const {return 0;}
  int getBottomCornerRadius() const {return 0;}
  static int getStatusBarTextTopPadding(const GfxRenderer&);
};
struct Gui {
  int drawStatusBarBattery(const GfxRenderer& r,int x,int y,bool showPercent) const {
    // Reader status battery stays inside the band and above the bezel.
    assert(x>=r.left && x+32<=r.getScreenWidth()-r.right);
    assert(y+20<=r.getScreenHeight()-r.bottom);
    if (showPercent) assert(powerManager.batteryPercentageKnown());
    batteryX=x; batteryY=y; ++calls;
    return 32;
  }
  mutable int batteryX=-1, batteryY=-1, calls=0;
} gui;
#define GUI gui
constexpr int bookmarkStatusIconWidth=24,bookmarkStatusIconGap=12,bluetoothStatusIconWidth=24;
void drawBookmarkStatusIcon(const GfxRenderer& r,int x,int y) {
 assert(x>=r.left && x+24<=r.getScreenWidth()-r.right && y+24<=r.getScreenHeight()-r.bottom);
}
void drawBluetoothStatusIcon(const GfxRenderer& r,int x,int y) {drawBookmarkStatusIcon(r,x,y);}
'''.replace('EpdFontFamilyStyle','EpdFontFamily::Style')
                 + method(layout_source, 'int UITheme::getStatusBarTextTopPadding(')
                 + method(source, 'void BaseTheme::drawBatteryLeft(')
                 + method(source, 'void BaseTheme::drawStatusBar(') + r'''
int main() {
  for (auto size : {Rect{0,0,684,1216},Rect{0,0,600,1000}})
  for (int orientation=0;orientation<4;++orientation) for (bool percent : {false,true})
  for (int clock : {CrossPointSettings::STATUS_BAR_CLOCK_HIDE,CrossPointSettings::STATUS_BAR_CLOCK_LEFT,
                    CrossPointSettings::STATUS_BAR_CLOCK_RIGHT}) for(bool markers : {false,true})
  for (bool estimate : {false,true}) for(int footerLineHeight : {26,34,42}) {
    GfxRenderer r;
    r.footerLineHeight=footerLineHeight;
    r.orientation=static_cast<GfxRenderer::Orientation>(orientation);
    r.width=size.width;r.height=size.height;
    if (orientation%2) {r.width=size.height;r.height=size.width;}
    if (orientation==1) {r.top=5;r.right=8;r.bottom=5;r.left=5;}
    if (orientation==2) {r.top=8;r.right=5;r.bottom=5;r.left=5;}
    if (orientation==3) {r.top=5;r.right=5;r.bottom=5;r.left=8;}
    SETTINGS.spec.showBatteryPercent=percent;SETTINGS.spec.clockMode=clock;bleinput::connected=markers;
    gui.calls=0; gui.batteryX=-1;
    BaseTheme::drawStatusBar(r,100,65535,65535,std::string(200,'L'),0,0,false,markers,estimate);
    assert(!r.texts.empty());
    // Everything drawn sits in the reserved band, above the visible bezel.
    for (auto rect : r.texts) assert(rect.y+rect.height<=r.getScreenHeight()-r.bottom+1);
    // The left cluster (battery + clock + markers) starts at the margin when the
    // panel has no rounded bottom corners, and stays above the bezel.
    assert(gui.calls==1 && gui.batteryX==14+r.left+1);
    assert(gui.batteryY+20<=r.getScreenHeight()-r.bottom);
  }
  // Hiding the clock removes exactly that one item from the row.
  GfxRenderer withClock, withoutClock;
  SETTINGS.spec.clockMode=CrossPointSettings::STATUS_BAR_CLOCK_LEFT;
  BaseTheme::drawStatusBar(withClock,100,1,2,std::string("t"),0,0,false,false,false);
  SETTINGS.spec.clockMode=CrossPointSettings::STATUS_BAR_CLOCK_HIDE;
  BaseTheme::drawStatusBar(withoutClock,100,1,2,std::string("t"),0,0,false,false,false);
  assert(withClock.texts.size()==withoutClock.texts.size()+1);
}
'''.replace('EpdFontFamilyStyle','EpdFontFamily::Style'),
                include_dirs=(ROOT / 'src', ROOT / 'lib/GfxRenderer'),
                defines=('CROSSMUX_UI_PROFILE_HIGH_DPI','FREEINK_DEVICE_READPICO=1'))


if __name__ == '__main__':
    unittest.main()
