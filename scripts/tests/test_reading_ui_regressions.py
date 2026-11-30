"""Run production home geometry, headers, resource errors and sync refresh with small seams."""
from pathlib import Path
import importlib.util
import json
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
WEREAD = ROOT / 'src/activities/apps/weread/webapi'


def method(source, name):
    start = source.index(name)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def run_cpp(program, include_dirs=(), defines=()):
    with tempfile.TemporaryDirectory(prefix='reading-ui-') as directory:
        cpp = Path(directory) / 'check.cpp'
        exe = Path(directory) / 'check'
        cpp.write_text(f'#include "{ROOT}/src/components/UiHighDpiProfile.h"\n' + program)
        # -Isrc so a header pulled in by absolute path (UiHighDpiProfile.h) can
        # still resolve its own `#include "fontIds.h"`.
        subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'src'),
                        *('-I'+str(path) for path in include_dirs), *('-D'+define for define in defines), str(cpp), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


class ReadingUiRegressionTest(unittest.TestCase):
    def test_splash_uses_font_heights_and_keeps_version_inside_safe_area(self):
        source = (ROOT / 'src/components/themes/BaseTheme.cpp').read_text()
        program = r'''
#include <cassert>
#include <cstring>
#include <initializer_list>
#include <vector>
struct Rect { int x,y,width,height; };
namespace EpdFontFamily { enum Style { REGULAR, BOLD }; }
constexpr int STR_CROSSPOINT=0;
const char* tr(int) {return "CrossMux";}
const unsigned char Logo120[1]{};
struct GfxRenderer {
 Rect safe; int width=684,height=1216,titleHeight=46,statusHeight=40,smallHeight=34;
 mutable std::vector<Rect> blocks;
 int getScreenWidth() const {return width;}
 int getScreenHeight() const {return height;}
 int getLineHeight(int font) const {
   return font==UI_12_FONT_ID?titleHeight:font==UI_10_FONT_ID?statusHeight:smallHeight;
 }
 void clearScreen() const {blocks.clear();}
 void drawImage(const unsigned char*,int x,int y,int w,int h) const {blocks.push_back({x,y,w,h});}
 void drawCenteredText(int font,int y,const char* text,bool=true,EpdFontFamily::Style=EpdFontFamily::REGULAR) const {
   int width=std::strlen(text)*14;
   blocks.push_back({(getScreenWidth()-width)/2,y,width,getLineHeight(font)});
 }
};
struct UITheme {
 static UITheme& getInstance() {static UITheme instance;return instance;}
 Rect getScreenSafeArea(const GfxRenderer& r) {return r.safe;}
 static void drawCenteredText(const GfxRenderer& r,Rect safe,int font,int y,const char* text,bool=true,
                              EpdFontFamily::Style=EpdFontFamily::REGULAR) {
   int width=std::strlen(text)*14;
   r.blocks.push_back({safe.x+(safe.width-width)/2,y,width,r.getLineHeight(font)});
 }
};
// drawSplash is a const member now (it reads theme metrics through UITheme).
struct BaseTheme {void drawSplash(const GfxRenderer&,const char*,const char*) const;};
''' + method(source, 'void BaseTheme::drawSplash(') + r'''
int main() {
 for(Rect size : {Rect{0,0,684,1216},Rect{0,0,600,1000}})
 for(int orientation=0;orientation<4;++orientation)
 for(int extra : {0,12}) for(const char* status : {"Booting...","Sleeping..."})
 for(const char* version : std::initializer_list<const char*>{nullptr,"1.6.5-readpico-rc+abcdef123456"}) {
   GfxRenderer r;
   r.width=orientation%2?size.height:size.width;
   r.height=orientation%2?size.width:size.height;
   int top=orientation==2?8:5,right=orientation==1?8:5,bottom=orientation==0?8:5,left=orientation==3?8:5;
   Rect safe{left,top,r.width-left-right,r.height-top-bottom};
   r.safe=safe;
   r.titleHeight+=extra; r.statusHeight+=extra; r.smallHeight+=extra;
   BaseTheme{}.drawSplash(r,status,version);
   assert(r.blocks.size()==(version?4:3));
   if(UiHighDpiProfile::enabled) {
     for(auto rect : r.blocks) {
       assert(rect.x>=safe.x && rect.x+rect.width<=safe.x+safe.width);
       assert(rect.y>=safe.y && rect.y+rect.height<=safe.y+safe.height);
     }
     assert(r.blocks[1].y-r.blocks[0].y-r.blocks[0].height>=24);
     assert(r.blocks[2].y-r.blocks[1].y-r.blocks[1].height>=12);
     if(version) {
       assert(r.blocks[3].y-r.blocks[2].y-r.blocks[2].height>=12);
       assert(safe.y+safe.height-r.blocks[3].y-r.blocks[3].height==32);
     }
   } else {
     assert(r.blocks[0].y==(r.getScreenHeight()-120)/2);
     assert(r.blocks[1].y==r.getScreenHeight()/2+70);
     assert(r.blocks[2].y==r.getScreenHeight()/2+95);
     if(version) assert(r.blocks[3].y==r.getScreenHeight()-30);
   }
 }
}
'''
        for defines in ((), ('CROSSMUX_UI_PROFILE_HIGH_DPI',)):
            run_cpp(program, defines=defines)

    def test_high_dpi_controls_share_geometry_and_leave_gaps(self):
        run_cpp(r'''
#include <cassert>
#include <initializer_list>
#include "activities/MainTab.h"
#include "InxItemLayout.h"
int main() {
  for (const Rect safe : {Rect{5,5,674,1203}, Rect{5,8,1203,674},
                         Rect{5,8,674,1203}, Rect{8,5,1203,674},
                         Rect{5,5,590,987}, Rect{5,8,987,590},
                         Rect{5,8,590,987}, Rect{8,5,987,590}}) {
    for (bool bottom : {false,true}) {
      auto layout=MainTabs::layout(safe,0,96,bottom,bottom?48:0);
      assert(layout.tabBar.y>=safe.y && layout.tabBar.y+96<=safe.y+safe.height);
      assert(layout.content.width==safe.width && layout.content.height>0);
      if (bottom) {
        assert(layout.content.y-layout.statusBar.y-layout.statusBar.height>=12);
        assert(layout.tabBar.y-layout.content.y-layout.content.height>=12);
      } else assert(layout.content.y>=layout.tabBar.y+layout.tabBar.height);
      // The tab count comes from MainTabs::values; a hardcoded 5 would read one
      // past the array and test undefined behaviour instead of the bar.
      for (size_t tab=0;tab<MainTabs::values.size();++tab) {
        auto bounds=MainTabs::tabBounds(static_cast<int>(tab),safe.width);
        assert(bounds.right-bounds.left>=96);
        assert(MainTabs::fromX((bounds.left+bounds.right)/2,safe.width)==MainTabs::values[tab]);
        assert(MainTabs::fromX(bounds.right,safe.width)==MainTab::None);
        if (tab+1<MainTabs::values.size())
          assert(MainTabs::tabBounds(static_cast<int>(tab)+1,safe.width).left-bounds.right>=6);
      }
    }
    for (int slot=0;slot<InxGridGeometry::itemsPerPage;++slot) {
      auto cell=InxGridGeometry::cellBounds(slot,safe.width,safe.height);
      assert(InxGridGeometry::indexFromPoint(cell.x+cell.width/2,cell.y+cell.height/2,
                                           safe.width,safe.height,0,12)==slot);
      assert(InxGridGeometry::indexFromPoint(cell.x+cell.width,cell.y+cell.height/2,
                                           safe.width,safe.height,0,12)==-1);
      if (slot%3<2) {
        auto next=InxGridGeometry::cellBounds(slot+1,safe.width,safe.height);
        assert(next.x-cell.x-cell.width>=12);
      }
    }
  }
}
''', include_dirs=(ROOT / 'src',), defines=('CROSSMUX_UI_PROFILE_HIGH_DPI',))

    def test_high_dpi_status_text_and_battery_fit_top_tab_footer(self):
        source = (ROOT / 'src/components/themes/cpy/CpyTheme.cpp').read_text()
        run_cpp(r'''
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <initializer_list>
struct Rect { int x,y,width,height; };
struct CrossPointSettings {
  enum { INX_TAB_TOP, INX_TAB_BOTTOM };
  enum class HIDE_BATTERY_PERCENTAGE { SHOW,HIDE_ALWAYS };
};
struct {
  int inxTabPosition=0, clockFormat=0;
  CrossPointSettings::HIDE_BATTERY_PERCENTAGE hideBatteryPercentage{};
} SETTINGS;
namespace TimeUtils {
int calls=0;
bool formatCurrentTime(char* text,size_t size,bool hour12) {
  ++calls;
  std::snprintf(text,size,"%s",hour12?"12:59":"23:59");
  return true;
}
}
namespace CpyMetrics { struct Values { int batteryWidth=64, batteryHeight=26; }; constexpr Values values{}; }
constexpr int kRowPadding=32;
constexpr int STR_CPY_WORDMARK=0;
const char* tr(int) { return "CPYOS"; }
namespace booksource {
enum class JobBadge { None, Working, Paused, Done };
JobBadge badge=JobBadge::None;
JobBadge jobBadge() { return badge; }
}
struct GfxRenderer {
  int width=684,height=1216;
  mutable Rect clip{};
  mutable bool clipped=false;
  mutable int texts=0;
  struct ClipScope {
    const GfxRenderer& r;
    ClipScope(const GfxRenderer& r,int x,int y,int w,int h):r(r) { r.clip={x,y,w,h}; r.clipped=true; }
    ~ClipScope() { r.clipped=false; }
  };
  int getScreenWidth() const { return width; }
  int getScreenHeight() const { return height; }
  int getLineHeight(int) const { return 34; }
  int getTextWidth(int,const char* text) const { return static_cast<int>(std::strlen(text))*13; }
  void drawText(int font,int x,int y,const char* text) const {
    assert(clipped);
    ++texts;
    assert(x>=clip.x && x+getTextWidth(font,text)<=clip.x+clip.width);
    assert(y>=clip.y && y+getLineHeight(font)<=clip.y+clip.height);
  }
  // Both production overloads: plain hairline and explicit thickness.
  void drawLine(int x,int y,int right,int bottom,[[maybe_unused]] bool state=true) const {
    hairline(x,y,right,bottom,1);
  }
  void drawLine(int x,int y,int right,int bottom,int thickness,bool) const {
    hairline(x,y,right,bottom,thickness);
  }
  void hairline(int x,int y,int right,int bottom,int thickness) const {
    assert(clipped);
    assert(thickness>=1 && right>=x);
    assert(right-x+1<=clip.width);
    assert(y>=clip.y && y+thickness<=clip.y+clip.height);
    assert(bottom>=clip.y && bottom+thickness<=clip.y+clip.height);
  }
  void fillRect(int x,int y,int w,int h,bool) const {
    assert(clipped);
    assert(x>=clip.x && x+w<=clip.x+clip.width && y>=clip.y && y+h<=clip.y+clip.height);
  }
};
// The mast row hands the battery to drawBatteryPill(); record where it lands so
// the row's own contract (inside the band, right-aligned) is checkable.
int pillCalls=0, pillRight=0, pillTop=0;
bool pillPercent=false;
bool batteryPercentageVisible() {
  return SETTINGS.hideBatteryPercentage != CrossPointSettings::HIDE_BATTERY_PERCENTAGE::HIDE_ALWAYS;
}
struct CpyTheme {
  static void drawBatteryPill(const GfxRenderer& r,int right,int top,bool showPercent) {
    ++pillCalls; pillRight=right; pillTop=top; pillPercent=showPercent;
    assert(r.clipped);
    assert(right-r.clip.x<=r.clip.width);
    assert(top>=r.clip.y && top+CpyMetrics::values.batteryHeight<=r.clip.y+r.clip.height);
  }
  void drawMainTabStatusBar(const GfxRenderer&,Rect) const;
};
''' + method(source, 'void CpyTheme::drawMainTabStatusBar(') + r'''
int main() {
  for (auto size : {Rect{0,0,684,1216},Rect{0,0,1216,684},
                    Rect{0,0,600,1000},Rect{0,0,1000,600}}) {
    GfxRenderer renderer; renderer.width=size.width; renderer.height=size.height;
    for (bool hide : {false,true}) for (int clockFormat : {0,1}) for (bool badge : {false,true}) {
      SETTINGS.hideBatteryPercentage = hide ? CrossPointSettings::HIDE_BATTERY_PERCENTAGE::HIDE_ALWAYS
                                           : CrossPointSettings::HIDE_BATTERY_PERCENTAGE::SHOW;
      SETTINGS.clockFormat=clockFormat;
      booksource::badge=badge ? booksource::JobBadge::Working : booksource::JobBadge::None;
      // Top-tab footer band and bottom-tab status band are the two row shapes.
      for (Rect band : {Rect{5,size.height-48,size.width-10,40},Rect{5,5,size.width-10,48}}) {
        const int before=pillCalls;
        CpyTheme{}.drawMainTabStatusBar(renderer,band);
        assert(pillCalls==before+1);
        assert(!renderer.clipped);
        assert(pillPercent==!hide);
        // The pill's right edge is the row's right inset, never the row's edge.
        assert(renderer.width-pillRight==32);
        assert(pillRight<band.x+band.width);
        assert(pillTop==band.y+(band.height-CpyMetrics::values.batteryHeight)/2);
      }
    }
  }
  // A degenerate band draws nothing at all.
  GfxRenderer renderer;
  const int before=pillCalls;
  CpyTheme{}.drawMainTabStatusBar(renderer,{0,0,0,48});
  CpyTheme{}.drawMainTabStatusBar(renderer,{0,0,480,0});
  assert(pillCalls==before);
}
''')
    def test_high_dpi_builtin_font_cache_identity(self):
        settings = (ROOT / 'src/CrossPointSettings.cpp').read_text()
        sizes = (ROOT / 'src/ReaderFontSizes.cpp').read_text()
        program = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <initializer_list>
#include "fontIds.h"
constexpr uint8_t BUILTIN_READER_POINT_SIZES[]={12};
struct CrossPointSettings {
  enum { NOTOSANS=1 };
  char sdFontFamilyName[8]{}; void* sdFontResolverCtx=nullptr;
  int (*sdFontIdResolver)(void*,const char*,uint8_t)=nullptr;
  uint8_t fontPointSize=12; int fontFamily=NOTOSANS;
  // Book-scoped embedded-font override (A5): non-zero wins over every family.
  int readerFontOverrideId=0;
  int getReaderFontId() const;
};
''' + method(sizes, 'uint8_t snapToNearestPointSize(') + method(settings, 'int CrossPointSettings::getReaderFontId(') + r'''
int main() {
  CrossPointSettings settings;
  for (int family : {0,1}) for (uint8_t size : {12,14,18}) {
    settings.fontFamily=family; settings.fontPointSize=size;
    int id=settings.getReaderFontId();
    if (UiHighDpiProfile::enabled) {
      assert(id==UiHighDpiProfile::reader12FontId);
      assert(id==0x4738000C);
      assert(id!=0x4737000C && id!=0x4737000E);
      assert(id!=NOTOSANS_12_FONT_ID && id!=NOTOSERIF_12_FONT_ID);
      assert(id!=NOTOSANS_14_FONT_ID && id!=NOTOSERIF_14_FONT_ID);
    } else assert(id==(family==1?NOTOSANS_12_FONT_ID:NOTOSERIF_12_FONT_ID));
    assert(settings.fontPointSize==size);
  }
  settings.sdFontFamilyName[0]='A';
  settings.sdFontIdResolver=[](void*,const char*,uint8_t) { return 123456; };
  assert(settings.getReaderFontId()==123456);
  // The per-book embedded face outranks both the SD resolver and the ladder.
  settings.readerFontOverrideId=-1541857820;
  assert(settings.getReaderFontId()==-1541857820);
  settings.readerFontOverrideId=0;
  assert(settings.getReaderFontId()==123456);
}
'''
        for defines in ((), ('CROSSMUX_UI_PROFILE_HIGH_DPI',)):
            run_cpp(program, include_dirs=(ROOT / 'src',), defines=defines)

    def test_main_tab_content_starts_below_shared_header(self):
        # Every main-tab page derives its band from Activity::pageContentRect();
        # this pins that the file browser, the settings list, the reading-stats
        # page and the tool drawer all consume that one band and nothing else.
        files = (ROOT / 'src/activities/home/FileBrowserActivity.cpp').read_text()
        settings = (ROOT / 'src/activities/settings/SettingsActivity.cpp').read_text()
        stats = (ROOT / 'src/activities/apps/reading-stats/ReadingStatsActivity.cpp').read_text()
        my = (ROOT / 'src/activities/home/MyActivity.cpp').read_text()

        def screen_preamble(source, name):
            body = method(source, name)
            # Skip the local helpers above the band (Settings builds an
            # applyCheckbox lambda first); the band itself is what is pinned.
            head = body.index('const auto& metrics = UITheme::getInstance().getMetrics();')
            cut = body.index('screen.setContentMarginFromScreen(', head)
            close = body.index(');', cut) + 2
            sliced = body[head:close].replace('const auto& metrics =', '[[maybe_unused]] const auto& metrics =')
            return name + 'UiScreen& screen) {\n' + sliced + '\n}'

        def stats_band(source):
            body = method(source, 'void ReadingStatsActivity::renderInx(')
            cut = body.index('const Rect mainContent = pageContentRect();')
            close = body.index('  const auto& books', cut)
            sliced = body[cut:close].replace('const Rect mainContent =', '[[maybe_unused]] const Rect mainContent =')
            return 'Rect ReadingStatsActivity::statsBand() {\n' + sliced + '  return content;\n}'

        file_layout = screen_preamble(files, 'void FileBrowserActivity::buildScreen(')
        settings_layout = screen_preamble(settings, 'void SettingsActivity::buildScreen(')
        stats_layout = stats_band(stats)
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <vector>
#include "activities/MainTab.h"
#define tr(key) #key
class GfxRenderer {
 public:
  int width=684,height=1216;
  int getScreenWidth() const { return width; }
  int getScreenHeight() const { return height; }
  int getLineHeight(int) const { return 26; }
  void clearScreen() const {}
  void getOrientedViewableTRBL(int* t,int* r,int* b,int* l) const { *t=*r=*b=*l=0; }
};
// The board safe area the theme reports for this pass.
inline Rect SAFE{};
namespace fui {
struct Insets { int16_t top,right,bottom,left; };
struct ListProps { const void* items=nullptr; unsigned count=0; int action=0,inputMask=0; int valueInset=0; };
}
struct UiScreen {
  bool absolute=false;
  int top=-1,right=0,bottom=0,left=0;
  void setContentMarginFromScreen(fui::Insets margin) {
    top=margin.top; right=margin.right; bottom=margin.bottom; left=margin.left; absolute=true;
  }
};
struct CrossPointSettings { enum { INX_TAB_TOP, INX_TAB_BOTTOM }; };
struct ThemeMetrics {
  int topPadding=5;
  int headerHeight=84;
  int buttonHintsHeight=40;
  int mainTabTitleHeight=40;
};
struct BaseTheme {
  int mainTabBarHeight() const { return UiHighDpiProfile::enabled ? UiHighDpiProfile::navigationHeight : 56; }
  int mainTabMastheadHeight() const { return 0; }
};
struct UITheme {
  static UITheme& getInstance() { static UITheme instance; return instance; }
  bool mainTabs=true;
  bool hasMainTabs() const { return mainTabs; }
  bool usesCpyLayout() const { return false; }
  const ThemeMetrics& getMetrics() const { static ThemeMetrics metrics; return metrics; }
  const BaseTheme& getTheme() const { static BaseTheme theme; return theme; }
  Rect getScreenSafeArea(const GfxRenderer&,bool=false,bool=false) const { return SAFE; }
};
struct { int inxTabPosition=CrossPointSettings::INX_TAB_BOTTOM; } SETTINGS;
struct Activity {
  GfxRenderer renderer;
  MainTab tab=MainTab::Library;
  bool usesMainTabBar() const;
  bool mainTabsAtBottom() const { return SETTINGS.inxTabPosition == CrossPointSettings::INX_TAB_BOTTOM; }
  bool hasMainTabStatusBar() const { return usesMainTabBar() && mainTabsAtBottom(); }
  MainTab mainTab() const { return tab; }
  MainTabLayout mainTabLayout() const;
  Rect pageContentRect() const;
};
struct FileBrowserActivity : Activity { void buildScreen(UiScreen&); };
struct SettingsActivity : Activity { void buildScreen(UiScreen&); };
struct ReadingStatsActivity : Activity { Rect statsBand(); };
struct MyActivity : Activity {
  static constexpr int kToolColumns=3, kMargin=40, kTabH=80, kToolH=120, kToolGap=16;
  int toolCount() const { return 11; }
  Rect bodyRect() const;
  Rect toolCellRect(int index) const;
  bool handleToolTouch(int x,int y);
  int toolSelected_=0;
  int opened=-1;
  void openTool(int index) { opened=index; }
};
''' + method((ROOT / 'src/activities/Activity.cpp').read_text(), 'bool Activity::usesMainTabBar(') \
                   + method((ROOT / 'src/activities/Activity.cpp').read_text(), 'MainTabLayout Activity::mainTabLayout(') \
                   + method((ROOT / 'src/activities/Activity.cpp').read_text(), 'Rect Activity::pageContentRect(') \
                   + file_layout + settings_layout + stats_layout \
                   + method(my, 'Rect MyActivity::bodyRect(') \
                   + method(my, 'Rect MyActivity::toolCellRect(') \
                   + method(my, 'bool MyActivity::handleToolTouch(') + r'''
int main() {
  // Themes: main tabs (band from MainTabs::layout) and the legacy header strip.
  for (const Rect safe : {Rect{5,5,674,1203},Rect{8,5,1203,674},Rect{5,8,674,1203},Rect{5,5,1203,674},
                          Rect{0,0,480,800}}) {
    for (bool tabs : {true,false}) for (bool bottom : {false,true}) {
      MyActivity page;
      page.renderer.width=safe.x+safe.width+(safe.x==8?5:0);
      page.renderer.height=safe.y+safe.height+(safe.y==8?5:0);
      UITheme::getInstance().mainTabs = tabs; SAFE = safe;
      SETTINGS.inxTabPosition = bottom ? CrossPointSettings::INX_TAB_BOTTOM : CrossPointSettings::INX_TAB_TOP;
      const Rect band = page.pageContentRect();
      assert(band.height>0);
      if (tabs) {
        // The band is exactly MainTabs' content rect, never a second copy.
        const MainTabLayout layout = page.mainTabLayout();
        assert(band.x==layout.content.x && band.y==layout.content.y);
        assert(band.width==layout.content.width && band.height==layout.content.height);
        assert(layout.tabBar.y>=safe.y && layout.tabBar.y+layout.tabBar.height<=safe.y+safe.height);
        if (!bottom) assert(band.y>=layout.tabBar.y+layout.tabBar.height);
      } else {
        assert(band.x==0 && band.y==5+84);
        assert(band.height==page.renderer.getScreenHeight()-(5+84)-40);
      }

      FileBrowserActivity files;
      files.renderer=page.renderer;
      UiScreen fileScreen;
      files.buildScreen(fileScreen);
      assert(fileScreen.absolute);
      assert(fileScreen.top==static_cast<int16_t>(band.y));
      assert(fileScreen.bottom==static_cast<int16_t>(page.renderer.getScreenHeight()-band.y-band.height));

      SettingsActivity settings;
      settings.renderer=page.renderer;
      UiScreen settingsScreen;
      settings.buildScreen(settingsScreen);
      assert(settingsScreen.absolute);
      assert(settingsScreen.top==static_cast<int16_t>(band.y));
      assert(settingsScreen.bottom==static_cast<int16_t>(page.renderer.getScreenHeight()-band.y-band.height));

      ReadingStatsActivity statsPage;
      statsPage.renderer=page.renderer;
      const Rect statsBand = statsPage.statsBand();
      assert(statsBand.y==band.y+6 && statsBand.x==band.x+18);
      assert(statsBand.height==std::max(1,band.height-12));

      // Tool drawer: its body starts below the page's own tab strip and ends
      // with the shared band, and the hit test uses the cells it draws.
      const Rect body = page.bodyRect();
      assert(body.y==band.y+MyActivity::kTabH);
      assert(body.y+body.height==band.y+band.height);
      for (int i=0;i<page.toolCount();++i) {
        const Rect cell=page.toolCellRect(i);
        assert(cell.y>=body.y && cell.y+cell.height<=body.y+body.height);
        assert(cell.x>=body.x && cell.x+cell.width<=body.x+body.width);
        page.opened=-1;
        assert(page.handleToolTouch(cell.x+cell.width/2,cell.y+cell.height/2));
        assert(page.opened==i);
        assert(!page.handleToolTouch(cell.x-1,cell.y+cell.height/2));
      }
    }
  }
}
'''
        run_cpp(program, include_dirs=(ROOT / 'src', ROOT / 'lib/hal'))

    def test_all_main_tabs_share_drawing_and_input_geometry(self):
        activity = (ROOT / 'src/activities/Activity.cpp').read_text()
        manager = (ROOT / 'src/activities/ActivityManager.cpp').read_text()
        program = r'''
#include <cassert>
#include <cstdint>
#include <utility>
#include "activities/MainTab.h"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define LOG_ERR(...) ((void)0)
#define LOG_DBG(...) ((void)0)
#define LOG_INF(...) ((void)0)
// Monotonic clock that advances past the same-tab repaint throttle (2 s) on
// every read, so each tap's self-healing request is observable exactly once.
uint32_t millis() { static uint32_t now=100000; return now+=3000; }
struct CrossPointSettings { enum { INX_TAB_TOP, INX_TAB_BOTTOM }; };
struct ThemeMetrics { int topPadding=5; int headerHeight=84; int buttonHintsHeight=40; int mainTabTitleHeight=40; };
struct BaseTheme {
  int mainTabBarHeight() const { return UiHighDpiProfile::enabled ? UiHighDpiProfile::navigationHeight : 56; }
  int mainTabMastheadHeight() const { return 0; }
};
struct Rect SAFE{};
class GfxRenderer {
 public:
  int getScreenWidth() const { return 1300; }
  int getScreenHeight() const { return 1300; }
  void getOrientedViewableTRBL(int* t,int* r,int* b,int* l) const { *t=*r=*b=*l=0; }
};
struct UITheme {
  bool tabs=true;
  Rect drawn{}, titleDrawn{}, statusDrawn{};
  MainTab selected=MainTab::None;
  int bars=0, titles=0, statuses=0, headers=0;
  static UITheme& getInstance() { static UITheme theme; return theme; }
  bool hasMainTabs() const { return tabs; }
  const BaseTheme& getTheme() const { static BaseTheme theme; return theme; }
  const ThemeMetrics& getMetrics() const { static ThemeMetrics metrics; return metrics; }
  Rect getScreenSafeArea(const GfxRenderer&,bool=false,bool=false) const { return SAFE; }
  void drawMainTabTitle(const GfxRenderer&,Rect rect,const char*,bool) { titleDrawn=rect; ++titles; }
  void drawMainTabStatusBar(const GfxRenderer&,Rect rect) { statusDrawn=rect; ++statuses; }
  void drawMainTabBar(const GfxRenderer&,Rect rect,MainTab tab) { drawn=rect; selected=tab; ++bars; }
  void drawHeader(const GfxRenderer&,Rect rect,const char*,const char*) { drawn=rect; ++headers; }
};
#define GUI UITheme::getInstance()
struct Activity {
  GfxRenderer renderer;
  MainTab tab=MainTab::Recent;
  bool bottom=false;
  struct { bool hasTouch() const { return true; } } mappedInput;
  bool usesMainTabBar() const;
  bool mainTabsAtBottom() const { return bottom; }
  bool hasMainTabStatusBar() const { return usesMainTabBar() && bottom; }
  MainTabLayout mainTabLayout() const;
  MainTab mainTab() const { return tab; }
  bool mainTabBackReturnsToTabs() const { return false; }
  void selectMainTabContentEdge(MainTabContentEdge) {}
  void drawPageHeader(const Rect&,const char*,const char* =nullptr) const;
};
struct MappedInputManager {
  enum class Button { None,Left,Right,Up,Down,Confirm,Back };
  bool tapped=true,down=false;
  int x=0,y=0;
  Button released=Button::None;
  bool wasScreenTapped(int& tx,int& ty) { tx=x;ty=y;return tapped; }
  bool wasScreenTouchDown(int& tx,int& ty) { tx=x;ty=y;return down; }
  bool wasReleased(Button b) { return b==released; }
  bool wasPressed(Button) { return false; }
  bool isPressed(Button) { return false; }
};
struct ActivityManager {
  Activity* currentActivity=nullptr;
  GfxRenderer renderer;
  MappedInputManager mappedInput;
  MainTabFocus mainTabFocus=MainTabFocus::Content;
  bool mainTabEntryReleasePending=false;
  MainTab destination=MainTab::None;
  int updates=0;
  void goToMainTab(MainTab tab) { destination=tab; }
  void requestUpdate() { ++updates; }
  void goToStandby() { assert(false); }
  bool handleMainTabInput();
};
''' + method(activity, 'bool Activity::usesMainTabBar(') + method(activity, 'MainTabLayout Activity::mainTabLayout(') \
                   + method(activity, 'void Activity::drawPageHeader(') \
                   + method(manager, 'bool ActivityManager::handleMainTabInput(') + r'''
int main() {
  auto& theme=UITheme::getInstance();
  for (const Rect safe : {Rect{5,5,674,1203},Rect{8,5,1203,674},Rect{5,8,674,1203},Rect{5,5,1203,674},Rect{0,0,480,800}}) {
    SAFE=safe;
    for (bool bottom : {false,true}) for (MainTab current : MainTabs::values) {
      Activity page; page.tab=current; page.bottom=bottom;
      // Production draws the bar from mainTabLayout().tabBar; the hit test must
      // use that same rect, so the drawn rect IS the truth for the loop below.
      const int bars=theme.bars, titles=theme.titles, statuses=theme.statuses;
      page.drawPageHeader(Rect{0,0,999,66},"title");
      assert(theme.bars==bars+1 && theme.selected==current);
      // Title band and status strip only exist when the bar sits at the bottom.
      assert(theme.titles==titles+(bottom?1:0));
      assert(theme.statuses==statuses+(bottom?1:0));
      if (bottom) assert(theme.titleDrawn.height>0);
      const Rect expected=theme.drawn;
      assert(expected.x==page.mainTabLayout().tabBar.x && expected.y==page.mainTabLayout().tabBar.y);
      assert(expected.width==page.mainTabLayout().tabBar.width &&
             expected.height==page.mainTabLayout().tabBar.height);
      for (size_t i=0;i<MainTabs::values.size();++i) {
        const int left=expected.x+expected.width*static_cast<int>(i)/static_cast<int>(MainTabs::values.size());
        const int right=expected.x+expected.width*static_cast<int>(i+1)/static_cast<int>(MainTabs::values.size());
        for (int x=left;x<right;++x) {
          ActivityManager m; m.currentActivity=&page;
          m.mappedInput.x=x; m.mappedInput.y=expected.y;
          assert(m.handleMainTabInput());
          const MainTab target=MainTabs::fromX(x-expected.x,expected.width);
          assert(target==MainTab::None ? m.updates==0 && m.destination==MainTab::None
                 : current==target ? m.updates==1 && m.destination==MainTab::None : m.destination==target);
        }
      }
      for (auto point : {std::pair{expected.x-1,expected.y},std::pair{expected.x+expected.width,expected.y},
                         std::pair{expected.x,expected.y-1},std::pair{expected.x,expected.y+expected.height}}) {
        ActivityManager m; m.currentActivity=&page; m.mainTabFocus=MainTabFocus::Tabs;
        m.mappedInput.x=point.first; m.mappedInput.y=point.second;
        assert(!m.handleMainTabInput() && m.destination==MainTab::None && m.mainTabFocus==MainTabFocus::Content);
        m.mainTabFocus=MainTabFocus::Tabs; m.mappedInput.tapped=false; m.mappedInput.down=true;
        assert(!m.handleMainTabInput() && m.mainTabFocus==MainTabFocus::Content);
      }
      for (auto button : {MappedInputManager::Button::Left,MappedInputManager::Button::Right}) {
        ActivityManager m; m.currentActivity=&page; m.mainTabFocus=MainTabFocus::Tabs;
        m.mappedInput.tapped=false; m.mappedInput.released=button;
        assert(m.handleMainTabInput());
        assert(m.destination==MainTabs::adjacent(current,button==MappedInputManager::Button::Left ? -1 : 1));
      }
    }
  }
  // Without main tabs the page header falls back to the legacy strip.
  theme.tabs=false;
  Activity page; const Rect legacy{0,9,684,66}; page.drawPageHeader(legacy,"legacy","version");
  assert(theme.headers==1 && theme.drawn.x==0 && theme.drawn.y==9 && theme.drawn.width==684);
  ActivityManager m; m.currentActivity=&page; assert(!m.handleMainTabInput());
  theme.tabs=true; page.tab=MainTab::None; page.drawPageHeader(legacy,"picker");
  assert(theme.headers==2 && !m.handleMainTabInput());
}
'''
        run_cpp(program, include_dirs=(ROOT / 'src', ROOT / 'lib/hal'))

    def test_home_standby_owns_a_complete_back_gesture_across_transitions(self):
        source = (ROOT / 'src/activities/ActivityManager.cpp').read_text()
        header = (ROOT / 'src/activities/ActivityManager.h').read_text()
        state_start = header.index('  enum class StandbyBackState')
        state_end = header.index(';', header.index('  StandbyBackState standbyBackState', state_start)) + 1
        program = r'''
#include <atomic>
#include <cassert>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "activities/MainTab.h"
#include "components/HeaderBackTapTarget.h"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define LOG_ERR(...) ((void)0)
#define LOG_DBG(...) ((void)0)
#define LOG_INF(...) ((void)0)
enum { eIncrement };
void xTaskNotify(int,int,int) {}
uint32_t millis() { return 0; }
struct { void clearTouchTapEvent() {} } gpio;
namespace bleinput { inline void stop() {} }
struct RenderLock {
  static inline bool busy=false;
  static bool peek() { return busy; }
  void unlock() {}
};
struct ActivityResult {};
struct MappedInputManager {
  enum class Button { None,Back,Confirm,Left,Right,Up,Down };
  bool pressed=false,released=false,held=false,suppressed=false;
  bool tap=false,down=false,home=false,light=false;
  int x=0,y=0;
  Button otherPress=Button::None,otherRelease=Button::None;
  bool wasPressed(Button b) const { return b==Button::Back ? pressed : b==otherPress; }
  bool wasReleased(Button b) const { return b==Button::Back ? released : b==otherRelease; }
  bool isPressed(Button b) const { return b==Button::Back && held; }
  bool consumeSuppressedRelease() { return std::exchange(suppressed,false); }
  bool wasScreenTapped(int& tx,int& ty) const { tx=x;ty=y;return tap; }
  bool wasScreenTouchDown(int& tx,int& ty) const { tx=x;ty=y;return down; }
  bool wasHomeGesture() const { return home; }
  bool wasLightPanelGesture() const { return light; }
  bool hasTouch() const { return true; }
  void resetHomeButtonInput() {}
  void suppressScreenTouch() {}
};
struct Activity {
  std::string name="Home";
  bool home=true,tabs=false,exclusive=false;
  MainTab tab=MainTab::Recent;
  ActivityResult result;
  std::function<void(ActivityResult)> resultHandler;
  std::function<void()> action;
  int loops=0;
  virtual ~Activity()=default;
  void onEnter() {}
  void onExit() {}
  void loop() { ++loops; if(action) action(); }
  bool requiresExclusiveStorageLoop() const { return exclusive; }
  bool isHomeActivity() const { return home; }
  bool handleHomeGesture() const { return false; }
  bool usesMainTabBar() const { return tabs; }
  MainTab mainTab() const { return tab; }
  MainTabLayout mainTabLayout() const {
    return {Rect{0,700,480,56},Rect{0,0,480,28},Rect{0,34,480,20},Rect{0,54,480,630}};
  }
  bool mainTabBackReturnsToTabs() const { return true; }
  void selectMainTabContentEdge(MainTabContentEdge) {}
  bool wantsBandUpdates() const { return false; }
  bool keepsBluetoothAlive() const { return false; }
  const char* debugName() const { return name.c_str(); }
};
class StageStamp {
 public:
  StageStamp(const Activity*,const char*) {}
};
struct GfxRenderer {
  enum class CoordSpace { Ui, Native };
  struct ScopedCoordSpace { ScopedCoordSpace(GfxRenderer&,CoordSpace) {} };
  void setBandUpdates(bool) {}
  void noteContentSwitch() {}
};
std::unique_ptr<Activity> page(const char* theme) {
  auto p=std::make_unique<Activity>();
  p->tabs=std::string(theme)=="INX"; p->home=!p->tabs;
  p->name=p->tabs?"InxRecent":"Home";
  return p;
}
struct FrontlightPanelActivity : Activity {
  FrontlightPanelActivity(GfxRenderer&,MappedInputManager&) { home=false;name="FrontlightPanel"; }
};
template<class T,class... Args> auto makeUniqueNoThrow(Args&&... args) {
  return std::make_unique<T>(std::forward<Args>(args)...);
}
struct { bool standbyShortcutEnabled=true; } SETTINGS;
inline GfxRenderer::CoordSpace coordSpaceFor(const Activity*) { return GfxRenderer::CoordSpace::Ui; }
struct ActivityManager {
''' + header[state_start:state_end] + r'''
  enum class PendingAction { None,Push,Pop,Replace };
  std::atomic<PendingAction> pendingAction{PendingAction::None};
  std::atomic<bool> requestedUpdate{false};
  std::unique_ptr<Activity> currentActivity,pendingActivity,deferredPush;
  std::vector<std::unique_ptr<Activity>> stackActivities;
  uint32_t activitySwitchMs_=0;
  bool awaitingFirstFrame_=false;
  void noteActivitySwitch() { awaitingFirstFrame_=true; }
  MappedInputManager mappedInput;
  MainTabFocus mainTabFocus=MainTabFocus::Tabs;
  bool mainTabEntryReleasePending=false;
  GfxRenderer renderer;
  int renderTaskHandle=0,standbyCalls=0;
  const char* theme;
  explicit ActivityManager(const char* value):theme(value) { replaceActivity(page(theme)); }
  void requestUpdate() { requestedUpdate=true; }
  void cancelIdleRender() {}
  void goHome() { mainTabFocus=MainTabFocus::Tabs;replaceActivity(page(theme)); }
  void goToMainTab(MainTab tab) {
    auto p=page("INX");p->tab=tab;replaceActivity(std::move(p));
  }
  void goToStandby() {
    ++standbyCalls;
    auto p=std::make_unique<Activity>();p->home=false;p->name="Standby";
    replaceActivity(std::move(p));
  }
  void resetHomeStandbyInput();
  bool handleHomeStandbyInput();
  bool handleMainTabInput();
  void replaceActivity(std::unique_ptr<Activity>&&);
  void pushActivity(std::unique_ptr<Activity>&&);
  void popActivity();
  void exitActivity(const RenderLock&);
  void loop();
  void tick(MappedInputManager input={}) {
    mappedInput=input;loop();
    if(pendingAction.load()!=PendingAction::None && !RenderLock::busy) {
      mappedInput={.held=input.held};loop();
    }
  }
};
''' + '\n'.join(method(source, name) for name in (
            'void ActivityManager::resetHomeStandbyInput(',
            'bool ActivityManager::handleHomeStandbyInput(',
            'bool ActivityManager::handleMainTabInput(',
            'void ActivityManager::replaceActivity(',
            'void ActivityManager::pushActivity(',
            'void ActivityManager::popActivity(',
            'void ActivityManager::exitActivity(',
            'void ActivityManager::loop(')) + r'''
void freshBack(ActivityManager& m) {
  m.tick({.pressed=true,.held=true});assert(m.standbyCalls==0);
  m.tick({.held=true});assert(m.standbyCalls==0);
  m.tick({.released=true});assert(m.standbyCalls==1);
  m.tick();assert(m.standbyCalls==1 && m.currentActivity->name=="Standby");
}
int main() {
  using Button=MappedInputManager::Button;
  for(const char* theme:{"INX","Classic","Carousel","Cover Grid"}) {
    ActivityManager stray(theme);
    stray.tick({.released=true});assert(stray.standbyCalls==0);
    freshBack(stray);

    // Both the queued request and actual activation cancel the old pair.
    ActivityManager replace(theme);
    replace.tick({.pressed=true,.held=true});
    auto* outgoing=replace.currentActivity.get();
    replace.replaceActivity(page(theme));
    RenderLock::busy=true;
    replace.tick({.held=true});assert(replace.currentActivity.get()==outgoing);
    RenderLock::busy=false;
    replace.tick({.pressed=true,.held=true}); // old owner's press edge at activation
    replace.tick({.released=true});assert(replace.standbyCalls==0);
    freshBack(replace);

    // Push a panel while armed, then return to the very same parent on press.
    ActivityManager pop(theme);
    auto* parent=pop.currentActivity.get();
    pop.tick({.pressed=true,.held=true});
    pop.pushActivity(std::make_unique<FrontlightPanelActivity>(pop.renderer,pop.mappedInput));
    pop.tick({.held=true});assert(pop.stackActivities.back().get()==parent);
    pop.popActivity();pop.tick({.pressed=true,.held=true});
    assert(pop.currentActivity.get()==parent);
    pop.tick({.released=true});assert(pop.standbyCalls==0);
    freshBack(pop);

    // Crash report exits on press with an empty activity stack.
    ActivityManager crash(theme);
    crash.currentActivity->home=false;crash.currentActivity->tabs=false;
    crash.currentActivity->name="Crash";
    crash.currentActivity->action=[&crash] {
      if(crash.mappedInput.wasPressed(Button::Back)) crash.popActivity();
    };
    crash.tick({.pressed=true,.held=true});
    crash.tick({.released=true});assert(crash.standbyCalls==0);
    freshBack(crash);

    ActivityManager suppressed(theme);
    suppressed.tick({.pressed=true,.held=true});
    suppressed.tick({.released=true,.suppressed=true});
    suppressed.tick({.released=true});assert(suppressed.standbyCalls==0);
    freshBack(suppressed);

    ActivityManager disabled(theme);
    disabled.tick({.pressed=true,.held=true});
    SETTINGS.standbyShortcutEnabled=false;
    disabled.tick({.held=true});
    SETTINGS.standbyShortcutEnabled=true;
    disabled.tick({.released=true});assert(disabled.standbyCalls==0);
    SETTINGS.standbyShortcutEnabled=false;
    disabled.tick({.pressed=true,.released=true});assert(disabled.standbyCalls==0);
    SETTINGS.standbyShortcutEnabled=true;freshBack(disabled);

    // A completed touch Back remains independent of an inherited button hold.
    ActivityManager gesture(theme);
    gesture.mappedInput={.held=true};gesture.resetHomeStandbyInput();
    gesture.tick({.pressed=true,.released=true,.held=true});assert(gesture.standbyCalls==1);

    // A held-key barrier cannot prevent touch opening a book or control center.
    for(bool releaseWithTap:{false,true}) {
      ActivityManager book(theme);
      book.mappedInput={.held=true};book.resetHomeStandbyInput();
      book.currentActivity->action=[&book] {
        if(book.mappedInput.tap) {
          auto p=std::make_unique<Activity>();p->home=false;p->name="Reader";
          book.replaceActivity(std::move(p));
        }
      };
      book.tick({.released=releaseWithTap,.held=!releaseWithTap,.tap=true,.x=100,.y=200});
      assert(book.currentActivity->name=="Reader" && book.standbyCalls==0);
    }
    ActivityManager panel(theme);
    panel.mappedInput={.held=true};panel.resetHomeStandbyInput();
    panel.tick({.held=true,.tap=true,.x=100,.y=10});
    assert(panel.currentActivity->name=="FrontlightPanel" && panel.standbyCalls==0);
    panel.popActivity();panel.tick({.held=true});
    panel.tick({.released=true});assert(panel.standbyCalls==0);
    // INX status-bar tap moves focus into content, so another Back returns to tabs.
    if(panel.mainTabFocus==MainTabFocus::Content) panel.tick({.released=true});
    freshBack(panel);
  }

  ActivityManager focus("INX");
  focus.tick({.pressed=true,.held=true});
  focus.tick({.held=true,.otherRelease=Button::Confirm});
  assert(focus.mainTabFocus==MainTabFocus::Content);
  focus.tick({.released=true});
  assert(focus.mainTabFocus==MainTabFocus::Tabs && focus.standbyCalls==0);
  focus.tick({.released=true});assert(focus.standbyCalls==0);
  freshBack(focus);

  for(MainTab tab:MainTabs::values) {
    if(tab==MainTab::Recent) continue;
    ActivityManager tabs("INX");tabs.currentActivity->tab=tab;
    tabs.tick({.released=true});
    assert(tabs.currentActivity->tab==MainTab::Recent && tabs.standbyCalls==0);
    tabs.tick({.released=true});assert(tabs.standbyCalls==0);
    freshBack(tabs);
  }
  ActivityManager touchTab("INX");
  touchTab.mappedInput={.held=true};touchTab.resetHomeStandbyInput();
  touchTab.tick({.held=true,.tap=true,.x=144,.y=720});
  assert(touchTab.currentActivity->tab==MainTab::Library && touchTab.standbyCalls==0);
}
'''
        for defines in ((), ('CROSSMUX_UI_PROFILE_HIGH_DPI', 'FREEINK_DEVICE_READPICO=1')):
            run_cpp(program, include_dirs=(ROOT / 'src',), defines=defines)

    def test_inx_recent_render_and_flow_use_the_safe_content_clip(self):
        # The home page is one dashboard layout now; the invariant that survives
        # is that its body is drawn inside the safe content clip while the footer
        # chrome is drawn outside it.
        source = (ROOT / 'src/activities/home/InxRecentActivity.cpp').read_text()
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>
// The real ThemeMetrics owns the band's paddings; its header is warning-noisy
// under -Werror, so silence the parameter warnings it trips on for this TU.
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "InxRecentLayout.h"
#include "activities/MainTab.h"
#pragma GCC diagnostic error "-Wunused-parameter"
#define tr(key) #key
struct CrossPointSettings { enum class HIDE_BATTERY_PERCENTAGE { SHOW, HIDE_ALWAYS }; };
struct {
  bool standbyShortcutEnabled=false;
  CrossPointSettings::HIDE_BATTERY_PERCENTAGE hideBatteryPercentage=CrossPointSettings::HIDE_BATTERY_PERCENTAGE::SHOW;
} SETTINGS;
struct Rect SAFE{};
class GfxRenderer {
 public:
  int width=684,height=1216;
  int top=5,right=5,bottom=8,left=5;
  mutable Rect clip{};
  mutable bool clipped=false;
  mutable int commits=0;
  bool gray=true;
  struct ClipScope {
    const GfxRenderer& r;
    ClipScope(const GfxRenderer& r,int x,int y,int w,int h):r(r) {
      assert(!r.clipped);
      assert(w>0 && h>0);
      r.clip=Rect{x,y,w,h};
      r.clipped=true;
    }
    ~ClipScope() { r.clipped=false; }
  };
  int getScreenWidth() const { return width; }
  int getScreenHeight() const { return height; }
  void getOrientedViewableTRBL(int* t,int* r,int* b,int* l) const { *t=top; *r=right; *b=bottom; *l=left; }
  bool beginGrayscale16() const { return gray; }
  void cancelGrayscale16() const { assert(clipped); }
  void commitGrayscale16(bool) const { assert(!clipped); ++commits; }
  void clearScreen() const { assert(!clipped); }
  void displayBuffer() const { assert(!clipped); ++commits; }
};
struct RenderLock {};
struct Activity {
  GfxRenderer renderer;
  struct { bool hasTouch() const { return true; } } mappedInput;
  bool bottom=false;
  bool usesMainTabBar() const { return true; }
  bool mainTabsAtBottom() const { return bottom; }
  bool hasMainTabStatusBar() const { return false; }
  MainTab mainTab() const { return MainTab::Recent; }
  MainTabLayout mainTabLayout() const;
  Rect pageContentRect() const;
};
// Only the two band heights Activity::mainTabLayout() asks the theme for.
struct ThemeLike {
  int mainTabBarHeight() const { return UiHighDpiProfile::enabled ? UiHighDpiProfile::navigationHeight : 56; }
  int mainTabMastheadHeight() const { return 0; }
};
struct UITheme {
  ThemeMetrics metrics=BaseMetrics::values;
  static UITheme& getInstance() { static UITheme instance; return instance; }
  bool hasMainTabs() const { return true; }
  const ThemeMetrics& getMetrics() const { return metrics; }
  const ThemeLike& getTheme() const { static ThemeLike theme; return theme; }
  Rect getScreenSafeArea(const GfxRenderer&,[[maybe_unused]] bool hasFront=false,
                         [[maybe_unused]] bool hasSide=false) const {
    return SAFE;
  }
};
struct Gui {
  int statusCalls=0, hints=0, batteries=0;
  Rect statusRect{};
  mutable Rect battery{};
  void drawButtonHints(const GfxRenderer& r,const char*,const char*,const char*,const char*) {
    assert(!r.clipped); ++hints;
  }
  void drawMainTabStatusBar(const GfxRenderer& r,Rect rect) {
    assert(!r.clipped); ++statusCalls; statusRect=rect;
    assert(rect.y>=SAFE.y && rect.y+rect.height<=SAFE.y+SAFE.height);
  }
  void drawBatteryRight(const GfxRenderer& r,Rect rect,bool) {
    assert(!r.clipped); ++batteries; battery=rect;
    assert(rect.x>=SAFE.x && rect.x+rect.width<=SAFE.x+SAFE.width);
    assert(rect.y>=SAFE.y && rect.y+rect.height<=SAFE.y+SAFE.height);
  }
} gui;
#define GUI gui
struct ActivityManager { bool isSwitchPending() const { return false; } } activityManager;
struct RetryPopup { template<class T> bool processRender(const GfxRenderer&,T&) const { return false; } } packRetryPopup_;
struct RecentBook { std::string title; };
struct InxRecentActivity : Activity {
  struct Labels { const char *btn1="", *btn2="", *btn3="", *btn4=""; };
  std::vector<RecentBook>* books=nullptr;
  bool coverProgressPushed_=false;
  uint32_t coverLoadingSinceMs_=0;
  int dashboardCalls=0;
  Rect dashboardRect{};
  bool dashboardCoverArt=false;
  bool prepareNextMissingCover() { return false; }
  Labels mainTabButtonLabels(const char*,const char*,bool,bool) { return {}; }
  void drawPageHeader(Rect,const char*) {}
  Rect contentRect() const;
  void drawDashboard(const Rect& rect,const bool drawCoverArt) {
    // The body must be inside the content clip, and that clip IS contentRect().
    assert(renderer.clipped);
    assert(rect.x==renderer.clip.x && rect.y==renderer.clip.y);
    assert(rect.width==renderer.clip.width && rect.height==renderer.clip.height);
    ++dashboardCalls; dashboardRect=rect; dashboardCoverArt=drawCoverArt;
  }
  void render(RenderLock&&);
};
''' + method((ROOT / 'src/activities/Activity.cpp').read_text(), 'MainTabLayout Activity::mainTabLayout(') \
                   + method((ROOT / 'src/activities/Activity.cpp').read_text(), 'Rect Activity::pageContentRect(') \
                   + method(source, 'Rect InxRecentActivity::contentRect(') \
                   + method(source, 'void InxRecentActivity::render(') + r'''
int main() {
  for (const Rect safe : {Rect{5,5,674,1203},Rect{8,5,1203,674},Rect{5,8,674,1203},Rect{0,0,480,800}}) {
    SAFE=safe;
    for (bool bottom : {false,true}) for (bool gray : {false,true}) {
      InxRecentActivity page;
      page.bottom=bottom;
      page.renderer.gray=gray;
      page.renderer.width=safe.x+safe.width+5;
      page.renderer.height=safe.y+safe.height+8;
      std::vector<RecentBook> books{{"a"},{"b"}};
      page.books=&books;
      const Rect content=page.contentRect();
      // Inside the shared page band and inside the visible panel.
      const Rect pageBand=page.pageContentRect();
      assert(content.y>=pageBand.y && content.y+content.height<=pageBand.y+pageBand.height);
      // The band is the safe area's own width; vertically it also has to clear
      // the panel's viewable insets.
      assert(content.x>=SAFE.x && content.x+content.width<=SAFE.x+SAFE.width);
      assert(content.y>=page.renderer.top && content.y+content.height<=page.renderer.getScreenHeight()-page.renderer.bottom);

      const int dash=page.dashboardCalls, hints=gui.hints, statuses=gui.statusCalls, batteries=gui.batteries;
      page.render(RenderLock{});
      assert(page.dashboardCalls==dash+1);
      assert(page.dashboardRect.y==content.y && page.dashboardRect.height==content.height);
      assert(page.dashboardCoverArt);
      assert(page.renderer.commits>0);
      assert(gui.hints==hints+1);
      if (!bottom) assert(gui.statusCalls==statuses+1);
      else assert(gui.batteries==batteries+1);
    }
  }
  // A band with no usable height skips the dashboard entirely (but the page
  // chrome still goes out, so the screen is never left unreported).
  SAFE=Rect{5,5,674,1203};
  InxRecentActivity tiny;
  tiny.bottom=false;
  tiny.renderer.width=684; tiny.renderer.height=1216;
  UITheme::getInstance().metrics=BaseMetrics::values;
  UITheme::getInstance().metrics.topPadding=1200;
  const int dash=tiny.dashboardCalls, commits=tiny.renderer.commits;
  tiny.render(RenderLock{});
  assert(tiny.dashboardCalls==dash);
  assert(tiny.renderer.commits==commits+1);
}
'''
        for readpico in (0, 1):
            with self.subTest(readpico=readpico):
                run_cpp(f'#define FREEINK_DEVICE_READPICO {readpico}\n' + program,
                        include_dirs=(ROOT / 'src', ROOT / 'lib', ROOT / 'lib/GfxRenderer',
                                      ROOT / 'freeink-sdk/libs/assets/Icons/include'))

    def test_readpico_safe_area_in_all_orientations(self):
        board = (ROOT / 'freeink-sdk/libs/hardware/BoardConfig/include/BoardConfig.h').read_text()
        profile = method(board, 'constexpr BoardProfile READ_PICO =')
        match = re.search(r'\{(\d+), (\d+), (\d+), (\d+)\},\s*// portrait TRBL', profile)
        self.assertIsNotNone(match)
        insets = tuple(map(int, match.groups()))
        self.assertEqual(insets, (5, 5, 8, 5))
        renderer = (ROOT / 'lib/GfxRenderer/GfxRenderer.cpp').read_text()
        theme = (ROOT / 'src/components/UITheme.cpp').read_text()
        run_cpp(r'''
#include <cassert>
#include <initializer_list>
#define FREEINK_DEVICE_READPICO 1
#include "UiViewport.h"
namespace BoardConfig {
struct Insets { int top, right, bottom, left; };
struct Profile { Insets viewableInsets; };
constexpr Profile ACTIVE{{INSETS}};
}
struct Rect { int x,y,width,height; };
struct GfxRenderer {
  enum Orientation { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise };
  Orientation orientation=Portrait;
  bool uiSpace=false;
  ui_viewport::Viewport viewport{};
  static constexpr int VIEWABLE_MARGIN_TOP=9, VIEWABLE_MARGIN_RIGHT=3,
                       VIEWABLE_MARGIN_BOTTOM=3, VIEWABLE_MARGIN_LEFT=3;
  Orientation getOrientation() const { return orientation; }
  bool portrait() const { return orientation==Portrait || orientation==PortraitInverted; }
  int getScreenWidth() const { return portrait() ? 684 : 1216; }
  int getScreenHeight() const { return portrait() ? 1216 : 684; }
  bool isUiSpace() const { return uiSpace; }
  ui_viewport::Viewport uiViewport() const { return viewport; }
  void getOrientedViewableTRBL(int*,int*,int*,int*) const;
};
struct ThemeMetrics { int buttonHintsHeight=0; };
// One policy point: the bezel clips the safe area only on this board.
static constexpr bool panelInsetsClipSafeArea() { return FREEINK_DEVICE_READPICO != 0; }
struct UITheme {
  ThemeMetrics getMetrics() const { return {}; }
  Rect getScreenSafeArea(const GfxRenderer&,bool,bool);
};
'''.replace('INSETS', ','.join(map(str, insets))) +
                method(renderer, 'void GfxRenderer::getOrientedViewableTRBL(') +
                method(theme, 'Rect UITheme::getScreenSafeArea(').replace(
                    'bool hasSideButtonHints', '[[maybe_unused]] bool hasSideButtonHints') + r'''
int main() {
  GfxRenderer renderer;
  UITheme theme;
  for (auto orientation : {GfxRenderer::Portrait, GfxRenderer::LandscapeClockwise,
                           GfxRenderer::PortraitInverted, GfxRenderer::LandscapeCounterClockwise}) {
    renderer.orientation=orientation;
    int top=0, right=0, bottom=0, left=0;
    renderer.getOrientedViewableTRBL(&top,&right,&bottom,&left);
    const BoardConfig::Insets expected[]={{5,5,8,5},{5,5,5,8},{8,5,5,5},{5,8,5,5}};
    const auto inset=expected[orientation];
    assert(top==inset.top && right==inset.right && bottom==inset.bottom && left==inset.left);
    const Rect safe=theme.getScreenSafeArea(renderer,false,false);
    assert(safe.x==inset.left && safe.y==inset.top);
    assert(safe.width==renderer.getScreenWidth()-inset.left-inset.right && safe.height==renderer.getScreenHeight()-inset.top-inset.bottom);
    const Rect hiddenHints=theme.getScreenSafeArea(renderer,true,false);
    assert(hiddenHints.x==safe.x && hiddenHints.y==safe.y);
    assert(hiddenHints.width==safe.width && hiddenHints.height==safe.height);

    // In UI space the reticle reports design units, so the safe area must be
    // the same rectangle scaled through the viewport, never the native one.
    renderer.uiSpace=true;
    renderer.viewport.scalePermille=1250;
    renderer.viewport.nativeWidth=renderer.getScreenWidth();
    renderer.viewport.nativeHeight=renderer.getScreenHeight();
    int dTop=0,dRight=0,dBottom=0,dLeft=0;
    renderer.getOrientedViewableTRBL(&dTop,&dRight,&dBottom,&dLeft);
    assert(dTop==renderer.viewport.lengthToDesign(inset.top));
    assert(dRight==renderer.viewport.lengthToDesign(inset.right));
    assert(dBottom==renderer.viewport.lengthToDesign(inset.bottom));
    assert(dLeft==renderer.viewport.lengthToDesign(inset.left));
    const Rect designSafe=theme.getScreenSafeArea(renderer,false,false);
    assert(designSafe.x==dLeft && designSafe.y==dTop);
    assert(designSafe.width==renderer.getScreenWidth()-dLeft-dRight);
    assert(designSafe.height==renderer.getScreenHeight()-dTop-dBottom);
    renderer.uiSpace=false;
  }
}
''', include_dirs=(ROOT / 'lib/GfxRenderer',))

    def test_header_subtitle_is_inside_clip(self):
        # Every activity header now renders through the FreeInkUI header frame,
        # so the band itself is the clip: the theme must hand that frame the
        # caller's rect (callers already inset it from the safe area) and may
        # only nudge the status block inward for the panel's rounded corner.
        source = (ROOT / 'src/components/themes/BaseTheme.cpp').read_text()
        run_cpp(r'''
#include <algorithm>
#include <cassert>
#include <initializer_list>
#include "PanelInsets.h"
struct Rect { int x, y, width, height; };
namespace freeink::ui {
struct HeaderProps {
  struct { int edgeInset; } status;
};
}
struct UITheme {
  int radius=0;
  static UITheme& getInstance() { static UITheme theme; return theme; }
  int getCornerRadius() const { return radius; }
};
struct BaseTheme {
  static void applyStatusCornerClearance(freeink::ui::HeaderProps&,int);
  static Rect headerBand(Rect,freeink::ui::HeaderProps&);
};
''' + method(source, 'void BaseTheme::applyStatusCornerClearance(') \
                   + method(source, 'Rect BaseTheme::headerBand(') + r'''
int main() {
  auto& theme=UITheme::getInstance();
  for (const Rect band : {Rect{5,5,674,112},Rect{8,5,1203,112},Rect{0,0,480,84}}) {
    for (int radius : {0,8,20,40,60}) for (int depth : {0,1,5,band.height/2,band.height}) {
      theme.radius=radius;
      freeink::ui::HeaderProps props{};
      const Rect out=BaseTheme::headerBand(band,props);
      // The band is the caller's rect, never re-inset (a second inset would
      // double the margin and shrink the subtitle column).
      assert(out.x==band.x && out.y==band.y);
      assert(out.width==band.width && out.height==band.height);
      // The status block only ever moves inward, and only by the arc at the
      // depth the band sits at (headerBand passes rect.y).
      const int cut=panel_insets::cornerCut(radius,std::max(0,band.y));
      assert(props.status.edgeInset==cut);
      assert(props.status.edgeInset<band.width);
      // The component is redrawn with fresh props every pass, so the same
      // depth yields the same clearance.
      freeink::ui::HeaderProps again{};
      BaseTheme::applyStatusCornerClearance(again,std::max(0,depth));
      assert(again.status.edgeInset==panel_insets::cornerCut(radius,std::max(0,depth)));
    }
  }
  // A square panel never moves the status block: byte-identical to the old band.
  theme.radius=0;
  for (int depth : {0,1,20,112}) {
    freeink::ui::HeaderProps props{};
    BaseTheme::applyStatusCornerClearance(props,depth);
    assert(props.status.edgeInset==0);
  }
}
''', include_dirs=(ROOT / 'lib/GfxRenderer',))

    def test_sync_refresh_survives_wifi_child(self):
        source = (WEREAD / 'WeReadProgressSyncActivity.cpp').read_text()
        enter = method(source, 'void WeReadProgressSyncActivity::onEnter(')
        callback = method(source, 'void WeReadProgressSyncActivity::onWifiSelectionComplete(')
        render = method(source, 'void WeReadProgressSyncActivity::render(')
        display = render[render.rindex('  renderer.displayBuffer('):render.rindex('}')]
        run_cpp(r'''
#include <atomic>
#include <cassert>
#include <initializer_list>
namespace HalDisplay { enum RefreshMode { FULL_REFRESH, FAST_REFRESH }; }
struct Renderer {
  HalDisplay::RefreshMode last = HalDisplay::FAST_REFRESH;
  void displayBuffer(HalDisplay::RefreshMode mode=HalDisplay::FAST_REFRESH) { last=mode; }
};
struct Activity { void onEnter() {} };
namespace ReaderUtils { void applyOrientation(Renderer&, int) {} }
struct { int orientation=0; } SETTINGS;
bool loggedIn=true;
namespace WeReadStore {
struct Session { bool valid() { return true; } void clear() {} };
bool loadSession(Session&) { return loggedIn; }
}
namespace NetworkStartup { void prepare(Renderer&) {} }
constexpr int WL_CONNECTED=1;
struct { int connected=1; int status() { return connected; } } WiFi;
namespace weread_time_sync {
inline bool foregroundBusy=false;
inline uint32_t pending=0;
inline void setForegroundBusy(bool busy) { foregroundBusy=busy; }
inline uint32_t pendingSeconds(const char*) { return pending; }
}
struct WeReadProgressSyncActivity : Activity {
  enum class State { WifiSelection, Starting, LoginRequired };
  State state_ = State::WifiSelection;
  std::atomic<bool> fullRefreshPending_{true};
  Renderer renderer;
  const char* bookId_="book";
  struct { float localFraction=0.0f; uint32_t readingSeconds=0; } input_;
  bool wifiActivated_=false, returned=false, child=false;
  void requestUpdate() {}
  void launchWifiSelection() { child=true; }
  void returnToReader() { returned=true; }
  void onEnter();
  void onWifiSelectionComplete(bool);
  void renderRefresh() { DISPLAY }
};
'''.replace('DISPLAY', display) + enter + callback + r'''
int main() {
  for (bool login : {false,true}) for (int connected : {0,1}) {
    loggedIn=login; WiFi.connected=connected;
    WeReadProgressSyncActivity page;
    page.onEnter();
    if (page.child) {
      page.renderer.displayBuffer(); // A child paint cannot consume the parent's flag.
      WiFi.connected=1;
      page.onWifiSelectionComplete(true);
    }
    page.renderRefresh(); assert(page.renderer.last==HalDisplay::FULL_REFRESH);
    page.renderRefresh(); assert(page.renderer.last==HalDisplay::FAST_REFRESH);
    WiFi.connected=1;
    page.onWifiSelectionComplete(true);
    page.renderRefresh(); assert(page.renderer.last==HalDisplay::FULL_REFRESH);
    page.renderRefresh(); assert(page.renderer.last==HalDisplay::FAST_REFRESH);
    page.onWifiSelectionComplete(false); assert(page.returned);
  }
}
''')

    def test_resource_error_messages_and_layout(self):
        # The resource-error screen: short failures go through the shared message
        # card (title + optional detail), while the storage / out-of-memory cases
        # keep the fixed translated guidance lines, laid out inside the band.
        source = (WEREAD / 'WeReadActivity.cpp').read_text()
        message = method(source, 'const char* WeReadActivity::errorMessage(')
        render = method(source, 'void WeReadActivity::render(')
        error = render.split('    case State::Error: {', 1)[1].split('    case State::LogoutError:', 1)[0]
        keys = ('STR_WEREAD_STORAGE_ERROR', 'STR_WEREAD_CHECK_STORAGE_SPACE', 'STR_WEREAD_CHECK_SD_CARD',
                'STR_WEREAD_MEMORY_ERROR', 'STR_WEREAD_RESTART_HINT', 'STR_WEREAD_HTTP_ERROR',
                'STR_WEREAD_NO_WIFI', 'STR_WEREAD_CACHE_NOT_AVAILABLE', 'STR_WEREAD_CACHE_FAILED',
                'STR_WEREAD_LOGIN_REQUIRED', 'STR_WEREAD_CACHE_WHOLE_BOOK_ONLY')
        for language in ('chinese', 'english'):
            spec = importlib.util.spec_from_file_location('gen_i18n', ROOT / 'scripts/gen_i18n.py')
            generator = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(generator)
            translations = generator.parse_yaml_file(str(ROOT / f'lib/I18n/translations/{language}.yaml'))
            strings = '\n'.join(f'const char* {key} = {json.dumps(translations[key], ensure_ascii=False)};' for key in keys)
            run_cpp(r'''
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <initializer_list>
''' + strings + r'''
#define tr(key) key
namespace WeReadClient { enum class Error { SdCard, OutOfMemory, Network, Unavailable, WholeBookOnly, Protocol,
                                             Clock, NotPurchased, Integrity, SessionExpired }; }
namespace EpdFontFamily { enum Style { BOLD, REGULAR }; }
constexpr int WL_CONNECTED=1;
struct { int connected=1; int status() const { return connected; } } WiFi;
struct Rect { int x,y,width,height; };
struct Metrics { int contentSidePadding=20; };
struct Renderer {
  struct ClipScope { ClipScope(const Renderer&,int,int,int,int) {} };
  int getLineHeight(int) const { return 26; }
  int getTextWidth(const char* text) const {
    int width=0;
    for (; *text; ++text) {
      unsigned char c=*text;
      if (c < 128) width+=12;
      else if ((c & 0xc0) != 0x80) width+=26;
    }
    return width;
  }
};
using GfxRenderer=Renderer;
// Two presentation channels: the fixed guidance lines and the shared card.
std::vector<std::string> shown;
std::vector<std::pair<std::string,std::string>> cards;
namespace status_card {
inline void paintMessage(const Renderer&,const char* title,const char* detail) {
  cards.emplace_back(title?title:"", detail?detail:"");
}
}
namespace SubpageLayout {
int sectionGap(const Metrics&) { return 12; }
int centeredTop(Rect r,int h) { return r.y + std::max(0,(r.height-h)/2); }
Rect insetHorizontal(Rect r,int n) { return {r.x+n,r.y,r.width-2*n,r.height}; }
}
namespace UITheme {
void drawCenteredText(const Renderer& r,Rect rect,int,int y,const char* text,bool,EpdFontFamily::Style) {
  assert(r.getTextWidth(text)<=rect.width);
  assert(y>=rect.y && y+26<=rect.y+rect.height);
  shown.emplace_back(text);
}
}
struct WeReadActivity {
  WeReadClient::Error error_;
  Renderer renderer;
  Metrics metrics;
  Rect content;
  char cacheSummary_[192] = {};
  enum class State { Error };
  const char* errorMessage() const;
  void renderError() { switch (State::Error) { case State::Error: { ERROR } }
};
'''.replace('ERROR', error) + message + r'''
int main() {
  using E=WeReadClient::Error;
  for (Rect bounds : {Rect{0,66,480,694},Rect{0,66,800,374}}) {
    WeReadActivity page{E::SdCard,{}, {},bounds,{}};
    shown.clear(); cards.clear(); page.renderError();
    assert(cards.empty());
    assert(shown==std::vector<std::string>({STR_WEREAD_STORAGE_ERROR,STR_WEREAD_CHECK_STORAGE_SPACE,STR_WEREAD_CHECK_SD_CARD}));
    page.error_=E::OutOfMemory; shown.clear(); cards.clear(); page.renderError();
    assert(cards.empty());
    assert(shown==std::vector<std::string>({STR_WEREAD_MEMORY_ERROR,STR_WEREAD_RESTART_HINT}));
    page.error_=E::Network; shown.clear(); cards.clear(); page.renderError();
    assert(shown.empty());
    assert(cards.size()==1 && cards[0].first==STR_WEREAD_HTTP_ERROR && cards[0].second.empty());
    WiFi.connected=0; shown.clear(); cards.clear(); page.renderError();
    assert(cards.size()==1 && cards[0].first==STR_WEREAD_NO_WIFI);
    WiFi.connected=1;
    // A cache that skipped paid chapters keeps the count as the card's detail.
    page.error_=E::NotPurchased;
    std::snprintf(page.cacheSummary_,sizeof(page.cacheSummary_),"%s","3 / 20");
    shown.clear(); cards.clear(); page.renderError();
    assert(shown.empty());
    assert(cards.size()==1 && cards[0].first==STR_WEREAD_CACHE_NOT_AVAILABLE && cards[0].second=="3 / 20");
  }
}
''')


    def test_cover_download_creates_directory_before_request(self):
        source = (ROOT / 'lib/WeReadWebApi/src/WeReadClient.cpp').read_text()
        download = method(source, 'Error Operation::fetchCoverSource(')
        sink = source[source.index('struct FileSink {'):source.index('bool finishFile(')]
        run_cpp(r"""
#include <algorithm>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
namespace fs = std::filesystem;
std::string lastLog;
void logError(const char*, const char* format, ...) {
  char buf[512]; va_list args; va_start(args,format);
  vsnprintf(buf,sizeof(buf),format,args); va_end(args); lastLog=buf;
}
#define LOG_ERR(...) logError(__VA_ARGS__)
bool shortWrite=false;
struct HalFile {
  std::ofstream stream;
  bool isOpen() const { return stream.is_open(); }
  void close() { stream.close(); }
  size_t write(const void* data,size_t size) {
    if (shortWrite) return 0;
    stream.write(static_cast<const char*>(data),size);
    return stream.good() ? size : 0;
  }
};
struct {
  int directoryChecks=0;
  bool exists(const char* p) { return fs::exists(p); }
  bool remove(const char* p) { return fs::remove(p); }
  bool ensureDirectoryExists(const char* p) {
    ++directoryChecks;
    std::error_code ec;
    fs::create_directories(p,ec);
    return !ec && fs::is_directory(p);
  }
  bool openFileForWrite(const char*,const std::string& path,HalFile& file) {
    file.stream.open(path,std::ios::binary|std::ios::trunc);
    return file.isOpen();
  }
} Storage;
namespace WeReadProtocol { enum class ImageType { None,Jpeg,Png,Detect }; }
namespace WeReadStore {
  bool rootReady=true;
  bool ensureRoot() { return rootReady; }
  struct ImageRecord { char href[64]{},url[512]{}; };
  enum class ImageWorkState { Pending,Skipped,Complete };
}
namespace WeReadHttpClient {
  bool extractHttpsHost(const char* url,char*,size_t) { return strncmp(url,"https://",8)==0; }
}
const char* coverSourceName(WeReadProtocol::ImageType type) {
  return type==WeReadProtocol::ImageType::Png ? "cover.png" : "cover.jpg";
}
""" + sink + r"""
enum class Error { Ok,SdCard,Protocol };
enum class CoverWorkResult { Skipped,Pending,Complete };
struct Operation {
  WeReadProtocol::ImageType coverType_=WeReadProtocol::ImageType::Jpeg;
  WeReadStore::ImageWorkState coverState_=WeReadStore::ImageWorkState::Pending;
  char url_[512]="https://cdn.weread.qq.com/cover.jpg",imageHost_[128]{};
  std::string bookDir_;
  uint8_t coverAttempts_=0,coverRedirects_=0;
  int requests=0;
  Error fetchCoverSource(CoverWorkResult&);
  Error requestImage(WeReadStore::ImageRecord& image,WeReadStore::ImageWorkState& state,
                     uint8_t&,uint8_t&,bool,WeReadProtocol::ImageType* detected) {
    ++requests;
    assert(fs::is_directory(bookDir_)); // Original code fails here for a shelf-only book.
    const std::string path=bookDir_+"/"+image.href+".part";
    FileSink sink; sink.path=&path;
    const uint8_t data[]={0xff,0xd8,0xff};
    if (!resetFile(&sink) || !writeFile(&sink,data,sizeof(data))) return Error::SdCard;
    state=WeReadStore::ImageWorkState::Complete;
    if (detected) *detected=WeReadProtocol::ImageType::Jpeg;
    return Error::Ok;
  }
};
""" + download + r"""
int main(int argc,char** argv) {
  assert(argc==1);
  const fs::path root=fs::path(argv[0]).parent_path()/"sd";
  Operation op; op.bookDir_=(root/"weread"/"new-book").string();
  CoverWorkResult result;
  assert(!fs::exists(op.bookDir_));
  assert(op.fetchCoverSource(result)==Error::Ok && result==CoverWorkResult::Complete);
  assert(fs::file_size(fs::path(op.bookDir_)/"cover.jpg.part")==3);
  assert(op.fetchCoverSource(result)==Error::Ok && op.requests==2);
  WeReadStore::rootReady=false;
  assert(op.fetchCoverSource(result)==Error::SdCard && op.requests==2);
  assert(lastLog.find(op.bookDir_)!=std::string::npos);
  WeReadStore::rootReady=true;
  op.bookDir_=(root/"not-a-directory").string(); std::ofstream(op.bookDir_) << "keep";
  assert(op.fetchCoverSource(result)==Error::SdCard && op.requests==2);
  assert(fs::file_size(op.bookDir_)==4);
  const int checks=Storage.directoryChecks;
  for (const char* url : {"", "http://invalid/cover.jpg"}) {
    strcpy(op.url_,url);
    assert(op.fetchCoverSource(result)==Error::Ok && result==CoverWorkResult::Skipped);
  }
  assert(Storage.directoryChecks==checks && op.requests==2);
  std::string missing=(root/"missing"/"cover.part").string(); FileSink failed; failed.path=&missing;
  assert(!resetFile(&failed) && lastLog.find(missing)!=std::string::npos);
  std::string good=(root/"short.part").string(); FileSink shortSink; shortSink.path=&good;
  assert(resetFile(&shortSink)); shortWrite=true;
  const uint8_t bytes[]={1,2,3};
  assert(!writeFile(&shortSink,bytes,3));
  assert(shortSink.failure==FileSink::Failure::SdCard && shortSink.size==0);
  assert(lastLog.find("written=0 expected=3")!=std::string::npos);
}
""")


    def test_txt_spacing_keeps_cache_fields_byte_aligned(self):
        import re
        # Immutable legacy schema fixture; active TXT books now use EPUB sections.
        source = subprocess.check_output(['git', '-C', str(ROOT), 'show',
            '593c8dbc8feb404d740108a3db281c4eeae3e33e:src/activities/reader/TxtReaderActivity.cpp'], text=True)
        read = method(source, 'bool readPodChecked(')
        write = method(source, 'bool writePodChecked(')
        expression = re.search(
            r'!writePodChecked\(f, (.*SETTINGS\.extraParagraphSpacing.*?)\)\s*\|\|\s*!writePodChecked\(f, complete\)',
            source).group(1)
        run_cpp(r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
struct HalFile {
  std::vector<uint8_t> bytes;
  size_t position=0;
  size_t write(const uint8_t* data,size_t size) {bytes.insert(bytes.end(),data,data+size);return size;}
  int read(uint8_t* data,size_t size) {
    if(position+size>bytes.size()) return 0;
    std::memcpy(data,bytes.data()+position,size);position+=size;return static_cast<int>(size);
  }
};
struct {uint8_t extraParagraphSpacing=0;} SETTINGS;
''' + 'template<typename T>\n' + read + '\ntemplate<typename T>\n' + write + r'''
int main() {
  for(uint8_t level=0;level<=5;++level) {
    SETTINGS.extraParagraphSpacing=level;
    HalFile f;
    assert(writePodChecked(f, ''' + expression + r'''));
    const uint8_t complete=1, encoding=1;
    const uint32_t pageCount=7;
    assert(writePodChecked(f,complete));assert(writePodChecked(f,encoding));assert(writePodChecked(f,pageCount));
    assert(f.bytes.size()==7);
    HalFile reopened=f;
    uint8_t spacing=255,loadedComplete=0,loadedEncoding=0;uint32_t loadedPages=0;
    assert(readPodChecked(reopened,spacing));assert(readPodChecked(reopened,loadedComplete));
    assert(readPodChecked(reopened,loadedEncoding));assert(readPodChecked(reopened,loadedPages));
    assert(spacing==(level!=0) && loadedComplete==1 && loadedEncoding==1 && loadedPages==7);
    assert(reopened.position==reopened.bytes.size());
  }
}
''')


    def test_inx_corner_status_and_touch_home_footer(self):
        # The home page only owns a footer status row when the tab bar sits at
        # the top and the board has touch; otherwise the battery replaces it.
        # (The bar's own content is pinned by the CpyTheme test above.)
        home = (ROOT / 'src/activities/home/InxRecentActivity.cpp').read_text()
        render = method(home, 'void InxRecentActivity::render(')
        footer = render[render.index('  if (usesMainTabBar()'):render.index('  if (prepareNextMissingCover()')]
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstring>
#include <initializer_list>
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "InxRecentLayout.h"
#pragma GCC diagnostic error "-Wunused-parameter"
struct Rect SAFE{};
struct CrossPointSettings {
  enum { INX_TAB_TOP, INX_TAB_BOTTOM };
  enum class HIDE_BATTERY_PERCENTAGE { SHOW, HIDE_ALWAYS };
};
struct {
  int inxTabPosition = CrossPointSettings::INX_TAB_BOTTOM, clockFormat = 0;
  CrossPointSettings::HIDE_BATTERY_PERCENTAGE hideBatteryPercentage{};
} SETTINGS;
class GfxRenderer {
 public:
  int width=684, height=1216, top=5, right=5, bottom=8, left=5;
  int getScreenWidth() const { return width; }
  int getScreenHeight() const { return height; }
  void getOrientedViewableTRBL(int* t,int* r,int* b,int* l) const { *t=top; *r=right; *b=bottom; *l=left; }
};
struct Activity {
  GfxRenderer renderer;
  bool usesMainTabBar() const { return inx; }
  bool mainTabsAtBottom() const { return SETTINGS.inxTabPosition == CrossPointSettings::INX_TAB_BOTTOM; }
  bool hasMainTabStatusBar() const { return inx && mappedInput.hasTouch() && mainTabsAtBottom(); }
  struct Input { bool touch=true; bool hasTouch() const { return touch; } } mappedInput;
  bool inx=true;
};
struct UITheme {
  ThemeMetrics metrics=BaseMetrics::values;
  static UITheme& getInstance() { static UITheme instance; return instance; }
  const ThemeMetrics& getMetrics() const { return metrics; }
  Rect getScreenSafeArea(const GfxRenderer&,[[maybe_unused]] bool front=false,
                         [[maybe_unused]] bool side=false) const { return SAFE; }
};
struct Gui {
  int statusCalls=0, batteryCalls=0;
  bool percentage=false;
  mutable Rect status{}, battery{};
  void drawMainTabStatusBar(const GfxRenderer&,Rect rect) { ++statusCalls; status=rect; }
  void drawBatteryRight(const GfxRenderer&,Rect rect,bool showPercent) {
    ++batteryCalls; battery=rect; percentage=showPercent;
  }
} GUI;
struct InxRecentActivity : Activity {
  void drawFooter() {
    const int width=renderer.getScreenWidth();
    const auto& metrics=UITheme::getInstance().getMetrics();
    const Rect safeArea=UITheme::getInstance().getScreenSafeArea(renderer,false,false);
FOOTER
  }
};
'''.replace('FOOTER', footer) + r'''
int main() {
  const Rect safe{5,5,674,1203};
  SAFE=safe;
  for (bool inx : {false,true}) for (bool touch : {false,true}) for (bool bottom : {false,true})
  for (bool hide : {false,true}) for (bool landscape : {false,true}) {
    GfxRenderer r;
    if (landscape) { r.width=1216; r.height=684; r.top=5; r.right=8; r.bottom=5; r.left=5; }
    SETTINGS.inxTabPosition = bottom ? CrossPointSettings::INX_TAB_BOTTOM : CrossPointSettings::INX_TAB_TOP;
    SETTINGS.hideBatteryPercentage = hide ? CrossPointSettings::HIDE_BATTERY_PERCENTAGE::HIDE_ALWAYS
                                          : CrossPointSettings::HIDE_BATTERY_PERCENTAGE::SHOW;
    GUI.statusCalls=GUI.batteryCalls=0;
    InxRecentActivity page; page.inx=inx; page.mappedInput.touch=touch; page.renderer=r;
    page.drawFooter();
    // The footer status row exists only for a top tab bar on a touch board.
    const bool footer = inx && touch && !bottom;
    assert(GUI.statusCalls == (footer?1:0));
    // Everything else falls back to the battery, unless the status strip owns it.
    assert(GUI.batteryCalls == (footer || page.hasMainTabStatusBar() ? 0 : 1));
    if (footer) {
      // The row hugs the bottom edge above the visible bezel inset.
      assert(GUI.status.y == r.getScreenHeight() - InxRecentGeometry::footerReservedHeight);
      assert(GUI.status.height == std::max(0, r.getScreenHeight() - r.bottom - GUI.status.y));
      assert(GUI.status.x == r.left);
      assert(GUI.status.width == std::max(0, r.getScreenWidth() - r.left - r.right));
    } else if (GUI.batteryCalls) {
      assert(GUI.percentage == !hide);
      // Right-aligned inside the safe area, never over the bezel.
      assert(GUI.battery.x + GUI.battery.width <= SAFE.x + SAFE.width);
      assert(GUI.battery.y >= SAFE.y && GUI.battery.y + GUI.battery.height <= SAFE.y + SAFE.height);
      if (page.mainTabsAtBottom()) {
        assert(GUI.battery.y == SAFE.y + UITheme::getInstance().metrics.topPadding + 5);
      } else {
        assert(GUI.battery.y == SAFE.y + SAFE.height - (FREEINK_DEVICE_READPICO ? 24 : 30));
      }
    }
  }
}
'''
        for readpico in (0, 1):
            with self.subTest(readpico=readpico):
                run_cpp(f'#define FREEINK_DEVICE_READPICO {readpico}\n' + program,
                        include_dirs=(ROOT / 'src', ROOT / 'lib', ROOT / 'lib/GfxRenderer',
                                      ROOT / 'freeink-sdk/libs/assets/Icons/include'))


if __name__ == '__main__':
    unittest.main()
