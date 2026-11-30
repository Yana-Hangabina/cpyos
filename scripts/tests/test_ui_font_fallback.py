"""Execute production fallback selection, setup and unload with small font/I/O seams."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]

# EpdFontData.h uses the C "typedef struct { ... } Name;" idiom.  clang 16+ diagnoses
# that (-Wnon-c-typedef-for-linkage) while the firmware's xtensa GCC accepts it, so the
# seam silences exactly that diagnostic around the include instead of dropping -Werror.
PRAGMA_PUSH = r'''
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnon-c-typedef-for-linkage"
#endif
'''
PRAGMA_POP = r'''
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
'''

# Shared by the two seams that compile GfxRenderer's text routing.  Every member below
# is one the production bodies actually touch; the resolver, the measuring wrappers and
# the drawing run are production code, only the leaf primitives are stubs.
RENDERER_STUB = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "Utf8.h"
#include "Utf8.cpp"
// GfxRenderer.h declares the paragraph base direction inside BidiUtils; BidiUtils.h
// itself does not, so the seam supplies the enum it needs.
namespace BidiUtils {
enum class BidiBaseDir : signed char { AUTO = -1, LTR = 0, RTL = 1 };
inline bool isTransparentMark(uint32_t) { return false; }
}
''' + PRAGMA_PUSH + r'''
#include "MissingGlyph.h"
''' + PRAGMA_POP + r'''
#define LOG_DBG(...) ((void)0)
#define LOG_ERR(...) ((void)0)
bool s_traceText = false;
struct GfxRenderer;
// Tracking is suppressed next to whitespace; the same one-line rule the layout uses.
constexpr int trackingBetween(const uint32_t leftCp, const uint32_t rightCp, const int8_t tracking) {
  const auto isSpace = [](const uint32_t cp) { return cp == ' ' || cp == 0xA0 || cp == 0x3000; };
  return leftCp == 0 || isSpace(leftCp) || isSpace(rightCp) ? 0 : tracking;
}
const void* measured = nullptr;
const void* drawn = nullptr;
std::vector<int> drawnXs;
const char* resolveVisualText(const char* text, std::string& visual, BidiUtils::BidiBaseDir) {
  if (std::string(text) == "ا") { visual = "ﺍ"; return visual.c_str(); }
  return text;
}
struct EpdGlyphView { int width, height, left, top; };
struct EpdFontFamily {
  enum Style : uint8_t {
    REGULAR = 0, BOLD = 1, ITALIC = 2, BOLD_ITALIC = 3, UNDERLINE = 4, STRIKETHROUGH = 8,
    SUP = 16, SUB = 32, RUBY_CONTINUE = 64, SMALL_CAPS = 128,
  };
  std::set<uint32_t> coverage;
  bool hasBoldDesign = false;
  bool hasCodepoint(uint32_t cp, Style = REGULAR) const { return coverage.contains(cp); }
  const EpdFontData* getData(Style style) const {
    static EpdFontData regular{};
    static EpdFontData bold{};
    regular.ascender = 12;
    bold.ascender = 12;
    if (style == BOLD && hasBoldDesign) return &bold;
    return &regular;
  }
  const EpdGlyph* getGlyph(uint32_t cp, Style style = REGULAR, bool* replaced = nullptr) const {
    static EpdGlyph glyph{8, 8, 128, 0, 8, 0, 0};
    const bool found = hasCodepoint(cp, style);
    if (replaced) *replaced = !found;
    return found ? &glyph : nullptr;
  }
  const EpdGlyph* getGlyphMetrics(uint32_t cp, EpdGlyph& solid, Style style = REGULAR) const {
    const auto* found = getGlyph(cp, style);
    return found ? found : &solid;
  }
  void getTextDimensions(const char*, int* w, int* h, Style) const { measured = this; *w = 8; *h = 8; }
  uint32_t applyLigatures(uint32_t cp, const char*&, Style) const { return cp; }
  int getKerning(uint32_t, uint32_t, Style) const { return 0; }
};
struct SdCardFont {
  int batchPrewarms = 0;
  void prewarm(const char* (*getter)(const void*, uint32_t), const void* ctx, uint32_t count, uint8_t,
               bool metadataOnly, bool loadKernLig) {
    ++batchPrewarms;
    assert(count >= 2 && !metadataOnly && !loadKernLig);
    assert(std::string(getter(ctx, 0)).size() > 0);
  }
};
struct FontCacheManager {
  bool isScanning() const { return false; }
  void recordText(const char*, int, EpdFontFamily::Style) {}
  void reportMissingCodepoint(int, uint32_t, EpdFontFamily::Style) {}
};
enum class TextRotation { None, Rotated90CW };
template <TextRotation>
void renderCharImpl(const GfxRenderer&, int, const EpdFontFamily& font, uint32_t, int x, int,
                    bool, EpdFontFamily::Style, uint8_t) {
  drawn = &font;
  drawnXs.push_back(x);
}
void renderCharScaled(const GfxRenderer&, int, const EpdFontFamily& font, uint32_t, int x, int,
                      bool, EpdFontFamily::Style, uint8_t) {
  drawn = &font;
  drawnXs.push_back(x);
}
struct GfxRenderer {
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  struct ScopedCoordSpace {
    explicit ScopedCoordSpace(const GfxRenderer&) {}
  };
  int renderMode = BW;
  int emojiFontId_ = 0;
  mutable uint8_t syntheticBoldPixels = 0;
  mutable int warmed = 0;
  FontCacheManager* fontCacheManager_ = nullptr;
  std::map<int, EpdFontFamily> fontMap;
  std::map<int, std::array<int, 2>> fallbackFontMap_;
  std::map<int, int> preferredFontMap_;
  std::map<int, std::vector<int>> supplementalFontMap_;
  std::map<int, SdCardFont*> sdCardFonts_;
  std::map<int, int> sdCardFontScales_;
  bool isUiSpace() const { return false; }
  int toDesignUiLength(int value) const { return value; }
  int toNativeUi(int value) const { return value; }
  int getFontAscenderSize(int) const { return 8; }
  int getLineHeight(int) const { return 8; }
  void ensureSdGlyphsResident(int id, const char*, EpdFontFamily::Style, bool) const { warmed = id; }
  int firstRegisteredFallback(int, int) const { return 0; }
  void noteFontRouteMissing(int) const {}
  size_t nextEmojiRun(const char*, size_t, size_t, bool&) const { return 0; }
  bool drawScaledCodepoint(const EpdFontFamily&, uint32_t, int, int, int, EpdFontFamily::Style,
                           bool) const { return false; }
  void insertFont(int id, const EpdFontFamily& family) { assert(fontMap.emplace(id, family).second); }
  void registerTtfFont(int, void*) {}
  void registerSdCardFont(int id, SdCardFont* font) { sdCardFonts_[id] = font; }
  const std::map<int, EpdFontFamily>& getFontMap() const { return fontMap; }
  void setPreferredFont(int id, int preferred) { preferredFontMap_[id] = preferred; }
  void clearPreferredFonts() { preferredFontMap_.clear(); }
  void clearSdCardFonts() { sdCardFonts_.clear(); sdCardFontScales_.clear(); }
  using TextGetter = const char* (*)(const void*, uint32_t);
  int getTextWidth(int, const char*, EpdFontFamily::Style = EpdFontFamily::REGULAR,
                   BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO) const;
  int getTextWidthRun(int, const char*, EpdFontFamily::Style = EpdFontFamily::REGULAR,
                      BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO) const;
  void drawText(int, int, int, const char*, bool = true,
                EpdFontFamily::Style = EpdFontFamily::REGULAR,
                BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO, int8_t = 0) const;
  void drawTextRun(int, int, int, const char*, bool = true,
                   EpdFontFamily::Style = EpdFontFamily::REGULAR,
                   BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO, int8_t = 0) const;
  void prewarmFallbackText(int, const char*, EpdFontFamily::Style = EpdFontFamily::REGULAR) const;
  void prewarmFallbackText(int, TextGetter, const void*, uint32_t,
                           EpdFontFamily::Style = EpdFontFamily::REGULAR) const;
  int resolveTextFontId(int, const char*, EpdFontFamily::Style = EpdFontFamily::REGULAR) const;
  int resolveFontFamilyId(int) const;
'''

RENDERER_MEMBERS = ('int GfxRenderer::resolveFontFamilyId(', 'int GfxRenderer::resolveTextFontId(')


def renderer_source():
    return (ROOT / 'lib/GfxRenderer/GfxRenderer.cpp').read_text(), (ROOT / 'lib/GfxRenderer/GfxRenderer.h').read_text()


def renderer_bodies(with_draw):
    """Production resolver + measuring wrappers, plus the drawing run when asked.

    The drawing run is what proves 'measured face == drawn face', so the seam that can
    afford its leaf stubs extracts it rather than asserting the property on a stub.
    """
    source, header = renderer_source()
    text = RENDERER_STUB
    text += method(header, 'void setFallbackFont(')
    text += method(header, 'void removeFont(')
    text += r'''
};
'''
    names = [*RENDERER_MEMBERS, 'size_t utf8Chunk(', 'int GfxRenderer::getTextWidth(',
             'int GfxRenderer::getTextWidthRun(',
             'void GfxRenderer::prewarmFallbackText(const int fontId, const TextGetter getter,',
             'void GfxRenderer::prewarmFallbackText(const int fontId, const char* text,']
    if with_draw:
        names += ['template <typename Emit>\nint smallCapsRun(', 'void GfxRenderer::drawText(',
                  'void GfxRenderer::drawTextRun(']
    for name in names:
        text += method(source, name) + '\n'
    return text, source


class UiFontFallbackTest(unittest.TestCase):
    def test_high_dpi_whole_run_coverage(self):
        from test_builtin_font_shrink import rows
        directory = ROOT / 'lib/EpdFont/builtinFonts'
        for size in (12, 14, 16):
            source = (directory / f'notosans_cjk_{size}.h').read_text()
            if size == 12:
                source += (directory / 'notosans_cjk_common_intervals.h').read_text()
            coverage = {cp for first, last, _ in rows(source, 'Intervals')
                        for cp in range(first, last + 1)}
            self.assertIn(ord('海'), coverage)
            self.assertEqual(ord('梦') in coverage, size == 12)
        program, _ = renderer_bodies(with_draw=False)
        run_cpp(program + r'''
int main() {
  GfxRenderer r;
  r.fontMap[14]={{'A'}}; // NotoSans
  r.fontMap[114]={{'A',0x6d77}}; // CJK UI subset has 海, but not 梦
  r.fontMap[12]={{'A',0x6d77,0x68a6}}; // common CJK
  r.fontMap[212]={{'A',0x05d0,0xfe8d}}; // Ubuntu Hebrew / shaped Arabic
  r.fallbackFontMap_[14]={114,0};
  r.fallbackFontMap_[114]={12,0};
  r.fallbackFontMap_[12]={212,0};
  for(auto style : {EpdFontFamily::REGULAR, EpdFontFamily::BOLD}) {
    assert(r.resolveTextFontId(14,"海",style)==114);
    assert(r.resolveTextFontId(14,"梦海",style)==12);
    assert(r.resolveTextFontId(14,"A梦海",style)==12);
    assert(r.resolveTextFontId(14,"א",style)==212);
    assert(r.resolveTextFontId(14,"ﺍ",style)==212);
    assert(r.resolveTextFontId(14,"A",style)==14);
  }
  // ZERO-INK codepoints must not demote the run: one missing NBSP used to drop a whole
  // line to the emergency face, which then disagreed with per-substring measurements.
  assert(r.resolveTextFontId(14,"A\xC2\xA0")==14);
  assert(r.resolveTextFontId(14,"海\xC2\xA0")==114);
  assert(r.getTextWidth(14,"ا")==8); // one 8 px glyph, measured on the shaped face
  assert(measured==&r.fontMap.at(212)); // selection sees shaped Arabic, as drawing does
  // A downloaded font-extension face participates in the same selection, but only for
  // what the chain cannot supply: it must not displace a complete built-in chain.
  r.fontMap[4142]={{'A',0x9f98}};
  r.supplementalFontMap_[14]={4142};
  assert(r.resolveTextFontId(14,"龘")==4142);
  assert(r.resolveTextFontId(14,"梦海")==12);
  r.supplementalFontMap_.clear();
  r.fontMap[414]={{'A',0x6d77,0x68a6,0x9f98}}; // complete SD fallback
  r.fallbackFontMap_[14]={114,414};
  assert(r.resolveTextFontId(14,"海")==114); // same-size CJK UI remains first
  assert(r.resolveTextFontId(14,"梦海")==414);
  assert(r.resolveTextFontId(14,"龘海")==414);
  r.fontMap.erase(414); // SD removal keeps common CJK / Ubuntu fallback
  r.fallbackFontMap_[14]={114,0};
  r.fontMap[314]={{0x6d77}}; // incomplete SD face
  r.preferredFontMap_[14]=314;
  r.fallbackFontMap_[14]={14,114};
  assert(r.resolveTextFontId(14,"A")==14);
  assert(r.resolveTextFontId(14,"梦海")==12);
  r.fallbackFontMap_[212]={14,0}; // bounded even if a chain cycles
  assert(r.resolveTextFontId(14,"龘")==314);
  r.preferredFontMap_.clear(); // unloading SD preserves fixed fallbacks
  assert(r.resolveTextFontId(14,"梦海")==12);
}
''', include_dirs=(ROOT / 'lib/Utf8', ROOT / 'lib/EpdFont', ROOT / 'lib/MiniBidi'),
                defines=('CROSSMUX_UI_PROFILE_HIGH_DPI',))

    def test_high_dpi_reader_family_does_not_replace_ui(self):
        system = (ROOT / 'src/SdCardFontSystem.cpp').read_text()
        table = system[system.index('struct UiFontSize'):system.index('}  // namespace', system.index('struct UiFontSize'))]
        run_cpp(r'''
#define ENABLE_CHINESE_VERSION 1
#define CROSSMUX_UI_PROFILE_HIGH_DPI 1
#define SIMULATOR 1
#define FREEINK_DEVICE_READPICO 1
#define LOG_DBG(...) ((void)0)
#include <cassert>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>
// The harness supplies its own small ids; production's numeric ids are irrelevant to the
// wiring under test, and src/fontIds.h (pulled in by UiHighDpiProfile.h) defines macros.
#undef SMALL_FONT_ID
#undef UI_10_FONT_ID
#undef UI_12_FONT_ID
#undef CJK_UI_12_FONT_ID
#undef READER_STATUS_FONT_ID
#undef READER_ESTIMATE_FONT_ID
#undef CJK_UI_14_FONT_ID
#undef CJK_UI_16_FONT_ID
constexpr int SMALL_FONT_ID=1, UI_10_FONT_ID=2, UI_12_FONT_ID=3;
constexpr int CJK_UI_12_FONT_ID=6;
constexpr int READER_STATUS_FONT_ID=7, READER_ESTIMATE_FONT_ID=8;
constexpr int CJK_UI_14_FONT_ID=14, CJK_UI_16_FONT_ID=16;
struct GfxRenderer {
  std::vector<int> preferred, fallback;
  void clearPreferredFonts() { preferred.clear(); }
  void setPreferredFont(int id,int) { preferred.push_back(id); }
  void setFallbackFont(int id,int,int) { fallback.push_back(id); }
};
struct Family {};
struct Registry { Family family; const Family* findFamily(const std::string&) { return &family; } };
struct Manager {
  std::string family="Reader A";
  std::vector<int> sizes;
  const std::string& currentFamilyName() { return family; }
  int loadFamilyExtraSize(const Family&,GfxRenderer&,int size) { sizes.push_back(size); return 100+size; }
};
struct SdCardFontSystem {
  Registry registry_; Manager manager_;
  void setupUiFallbacks(GfxRenderer&);
};
''' + table + method(system, 'void SdCardFontSystem::setupUiFallbacks(') + r'''
int main() {
  SdCardFontSystem system; GfxRenderer renderer;
  for (const char* family : {"Reader A", "Reader B"}) {
    system.manager_.family=family; system.manager_.sizes.clear(); renderer.fallback.clear();
    system.setupUiFallbacks(renderer);
    // Read Pico loads the enlarged UI sizes; the footer rows reuse 12/14 pt.
    assert((system.manager_.sizes==std::vector<int>{12,14,16,12,14}));
    assert((renderer.preferred==std::vector<int>{READER_STATUS_FONT_ID,READER_ESTIMATE_FONT_ID}));
    assert((renderer.fallback==std::vector<int>{SMALL_FONT_ID,UI_10_FONT_ID,UI_12_FONT_ID,READER_STATUS_FONT_ID,READER_ESTIMATE_FONT_ID}));
  }
}
''')

    def test_high_dpi_vector_ui_keeps_builtin_backup(self):
        system = (ROOT / 'src/SdCardFontSystem.cpp').read_text()
        table = system[system.index('struct UiFontSize'):system.index('}  // namespace', system.index('struct UiFontSize'))]
        run_cpp(r'''
#include <array>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>
#define LOG_DBG(...) ((void)0)
#define LOG_ERR(...) ((void)0)
#undef SMALL_FONT_ID
#undef UI_10_FONT_ID
#undef UI_12_FONT_ID
#undef CJK_UI_12_FONT_ID
#undef CJK_UI_14_FONT_ID
#undef CJK_UI_16_FONT_ID
#undef READER_STATUS_FONT_ID
#undef READER_ESTIMATE_FONT_ID
constexpr int SMALL_FONT_ID=1,UI_10_FONT_ID=2,UI_12_FONT_ID=3;
constexpr int CJK_UI_12_FONT_ID=12,CJK_UI_14_FONT_ID=14,CJK_UI_16_FONT_ID=16;
constexpr int READER_STATUS_FONT_ID=7,READER_ESTIMATE_FONT_ID=8;
constexpr int MALLOC_CAP_SPIRAM=1,MALLOC_CAP_INTERNAL=2,MALLOC_CAP_8BIT=4;
size_t heap_caps_get_largest_free_block(int) { return 1024*1024; }
size_t heap_caps_get_free_size(int) { return 1024*1024; }
struct EpdFontData { int ascender = 12; };
struct EpdFontFamily { EpdFontData data; };
struct TtfEpdFont {
  static inline int failSize=0;
  int size=0;
  bool loadVariantOf(const TtfEpdFont&,int pt,bool,int,int) { size=pt;return pt!=failSize; }
  const EpdFontFamily& family() const { static EpdFontFamily f; return f; }
};
template<class T> auto makeUniqueNoThrow() { return std::make_unique<T>(); }
int computeTtfFontId(const char*,int pt) { return 100+pt; }
struct GfxRenderer {
  std::map<int,std::array<int,2>> fallback;
  std::map<int,EpdFontFamily> fonts;
  const auto& getFontMap() const { return fonts; }
  void insertFont(int id,const EpdFontFamily& family) { assert(fonts.emplace(id,family).second); }
  void registerTtfFont(int,TtfEpdFont*) {}
  void setFallbackFont(int id,int primary,int backup) { fallback[id]={primary,backup}; }
};
struct SdCardFontSystem {
  std::string ttfFamily_="SD";
  std::unique_ptr<TtfEpdFont> ttf_=std::make_unique<TtfEpdFont>();
  std::vector<std::unique_ptr<TtfEpdFont>> ttfUi_;
  std::vector<int> ttfUiIds_;
  void setupTtfUiFallbacks(GfxRenderer&);
};
''' + table + method(system, 'void SdCardFontSystem::setupTtfUiFallbacks(') + r'''
int main() {
  for(int fail : {0,16}) {
    TtfEpdFont::failSize=fail;
    SdCardFontSystem system; GfxRenderer r;
    r.fallback[UI_12_FONT_ID]={16,0};
    system.setupTtfUiFallbacks(r);
    // The builtin CJK subset stays FIRST: SD supplies names outside it, it does not
    // replace interface typography. Read Pico's footer rows share the 12/14 pt faces.
    assert((r.fallback[SMALL_FONT_ID]==std::array<int,2>{12,112}));
    assert((r.fallback[UI_10_FONT_ID]==std::array<int,2>{14,114}));
    assert((r.fallback[UI_12_FONT_ID]==std::array<int,2>{16,fail?0:116}));
    assert((r.fallback[READER_STATUS_FONT_ID]==std::array<int,2>{12,112}));
    assert((r.fallback[READER_ESTIMATE_FONT_ID]==std::array<int,2>{14,114}));
    // One face per distinct UI size; a failed size keeps the builtin-only mapping.
    assert(system.ttfUi_.size()==(fail?2U:3U));
    assert(system.ttfUiIds_.size()==system.ttfUi_.size());
    assert(system.ttfUi_.capacity()>=5 && system.ttfUiIds_.capacity()>=5);
  }
}
''', defines=('CROSSMUX_UI_PROFILE_HIGH_DPI','FREEINK_DEVICE_READPICO=1'))

    def test_high_dpi_vector_unload_preserves_fixed_ui(self):
        system = (ROOT / 'src/SdCardFontSystem.cpp').read_text()
        run_cpp(r'''
#include <cassert>
#include <string>
#include <vector>
struct GfxRenderer {
  std::vector<int> removed;
  bool fixedUiFallback=true;
  void unregisterTtfFont(int) {}
  void removeFont(int id) { removed.push_back(id); }
  void clearFallbackFonts() { fixedUiFallback=false; }
};
struct OwnedFont { bool freed=false; void reset() { freed=true; } };
struct SdCardFontSystem {
  std::string ttfFamily_="Reader";
  int ttfFontId_=114, ttfPointSize_=14;
  std::vector<int> ttfUiIds_{108,110}, ttfUi_{8,10};
  OwnedFont ttf_; bool sourcesFreed=false;
  void freeTtfSources() { sourcesFreed=true; }
  void unloadTtf(GfxRenderer&);
};
''' + method(system, 'void SdCardFontSystem::unloadTtf(') + r'''
int main() {
  GfxRenderer renderer; SdCardFontSystem system;
  system.unloadTtf(renderer);
  assert(renderer.fixedUiFallback);
  assert((renderer.removed==std::vector<int>{108,110,114}));
  assert(system.ttf_.freed && system.sourcesFreed && system.ttfFamily_.empty());
  assert(system.ttfUiIds_.empty() && system.ttfUi_.empty() && system.ttfFontId_==0);
  system.unloadTtf(renderer);
  assert(renderer.removed.size()==3);
}
''', defines=('CROSSMUX_UI_PROFILE_HIGH_DPI',))

    def test_missing_outline_geometry(self):
        renderer = (ROOT / 'lib/GfxRenderer/GfxRenderer.cpp').read_text()
        program = r'''
#include <cassert>
''' + PRAGMA_PUSH + r'''
#include "MissingGlyph.h"
''' + PRAGMA_POP + r'''
namespace BidiUtils { bool isTransparentMark(uint32_t) { return false; } }
enum class TextRotation { None, Rotated90CW };
struct GfxRenderer {
  mutable int calls=0, x=0, y=0, w=0, h=0;
  mutable bool black=false;
  bool visible=true;
  bool glyphIntersectsStrip(int,int,int,int) const { return visible; }
  void drawRect(int px,int py,int pw,int ph,bool state) const {
    ++calls; x=px; y=py; w=pw; h=ph; black=state;
  }
};
template <TextRotation rotation = TextRotation::None>
''' + method(renderer, 'static void renderMissingGlyph(') + r'''
int main() {
  EpdFontData font{}; font.ascender=12;
  GfxRenderer r;
  renderMissingGlyph(r,font,0x1F9EA,20,30,true);
  assert(r.calls==1 && r.x==21 && r.y==21 && r.w==9 && r.h==9 && r.black);
  renderMissingGlyph(r,font,0x1F9EA,20,30,false,true);
  assert(r.calls==2 && r.x==20 && r.y==26 && r.w==5 && r.h==5 && !r.black);
  renderMissingGlyph<TextRotation::Rotated90CW>(r,font,0x1F9EA,20,30,true);
  assert(r.calls==3 && r.x==23 && r.y==21 && r.w==9 && r.h==9);
  for (uint32_t cp : {0x20,0xA0,0x200D,0xFE0F,0x301}) renderMissingGlyph(r,font,cp,20,30,true);
  assert(r.calls==3);
  r.visible=false;
  renderMissingGlyph(r,font,0x1F9EA,20,30,true);
  assert(r.calls==3);
}
'''
        with tempfile.TemporaryDirectory(prefix='missing-outline-') as directory:
            cpp = Path(directory) / 'check.cpp'
            exe = Path(directory) / 'check'
            cpp.write_text(program)
            subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'lib/EpdFont'), '-I', str(ROOT / 'lib/Utf8'),
                            '-I', str(ROOT / 'lib/MiniBidi'), str(cpp), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_fallback_lifecycle(self):
        program, _ = renderer_bodies(with_draw=True)
        system = (ROOT / 'src/SdCardFontSystem.cpp').read_text()
        manager = (ROOT / 'lib/EpdFont/SdCardFontManager.cpp').read_text()
        table = system[system.index('struct UiFontSize'):system.index('}  // namespace', system.index('struct UiFontSize'))]
        # A configuration whose guard returns early never reads the table.
        table = table.replace('constexpr UiFontSize', '[[maybe_unused]] constexpr UiFontSize')
        program += r'''
namespace memory {
bool healthy = true;
bool psramHasHeadroom(size_t, size_t, size_t) { return healthy; }
}
#undef SMALL_FONT_ID
#undef UI_10_FONT_ID
#undef UI_12_FONT_ID
#undef CJK_UI_8_FONT_ID
#undef CJK_UI_10_FONT_ID
#undef CJK_UI_12_FONT_ID
#undef CJK_UI_14_FONT_ID
#undef CJK_UI_16_FONT_ID
#undef READER_STATUS_FONT_ID
#undef READER_ESTIMATE_FONT_ID
#undef NOTOSANS_18_FONT_ID
// A configuration may not reference every id (the Read Pico footer rows are
// conditional); the table itself must still compile warning-free.
[[maybe_unused]] constexpr int SMALL_FONT_ID=1, UI_10_FONT_ID=2, UI_12_FONT_ID=3;
[[maybe_unused]] constexpr int CJK_UI_8_FONT_ID=4, CJK_UI_10_FONT_ID=5, CJK_UI_12_FONT_ID=6;
[[maybe_unused]] constexpr int READER_STATUS_FONT_ID=7, READER_ESTIMATE_FONT_ID=8;
[[maybe_unused]] constexpr int CJK_UI_14_FONT_ID=14, CJK_UI_16_FONT_ID=16;
struct SdCardFontFileInfo { uint8_t pointSize; };
struct SdCardFontFamilyInfo {
  std::string name="test";
  std::map<uint8_t, SdCardFontFileInfo> files{{8,{8}},{10,{10}},{12,{12}},{14,{14}},{16,{16}},{20,{20}}};
  const SdCardFontFileInfo* findFile(uint8_t size) const {
    auto it=files.find(size); return it == files.end() ? nullptr : &it->second;
  }
  const SdCardFontFileInfo* findNearestSize(uint8_t size) const { return findFile(size); }
};
struct SdCardFontManager {
  struct LoadedFont { SdCardFont* font; int fontId; uint8_t size; };
  std::vector<LoadedFont> loaded_;
  std::string loadedFamilyName_;
  uint8_t loadedPointSize_=0;
  int failSize=0, loads=0, readerCacheLoads=0;
  std::set<uint32_t> coverage{'A', 0x4E00, 0x3042, 0x03B1, 0x0627};
  const std::string& currentFamilyName() const { return loadedFamilyName_; }
  int getFontId(const std::string&) const;
  int loadFile(const SdCardFontFamilyInfo&, const SdCardFontFileInfo& file, GfxRenderer& r, bool flash,
               bool cache) {
    if (file.pointSize==failSize) return 0;
    assert(loaded_.size()<loaded_.capacity()); // every face fits the preallocated slots
    ++loads;
    readerCacheLoads += cache;
    assert(!flash);
    int id=100+file.pointSize;
    EpdFontFamily family; family.coverage=coverage;
    r.insertFont(id, family);
    auto* font=new SdCardFont;
    r.registerSdCardFont(id, font);
    loaded_.push_back({font, id, file.pointSize});
    return id;
  }
  bool loadFamily(const SdCardFontFamilyInfo&, GfxRenderer&, uint8_t, bool=false);
  int loadFamilyExtraSize(const SdCardFontFamilyInfo&, GfxRenderer&, uint8_t);
  void unloadAll(GfxRenderer&);
};
struct Registry {
  SdCardFontFamilyInfo family;
  const SdCardFontFamilyInfo* findFamily(const std::string& name) const {
    return name==family.name ? &family : nullptr;
  }
};
struct SdCardFontSystem {
  Registry registry_;
  SdCardFontManager manager_;
  void setupUiFallbacks(GfxRenderer&);
};
'''
        program += table + '\n'
        for name in ('bool SdCardFontManager::loadFamily(', 'int SdCardFontManager::loadFamilyExtraSize(',
                     'void SdCardFontManager::unloadAll(', 'int SdCardFontManager::getFontId('):
            program += method(manager, name) + '\n'
        program += method(system, 'void SdCardFontSystem::setupUiFallbacks(') + r'''
// Sizes the manager ends up holding: the reader face plus exactly the UI sizes this
// family can serve. No substitutes, no duplicates.
std::set<int> loadedSizes(const SdCardFontManager& m) {
  std::set<int> sizes;
  for (const auto& lf : m.loaded_) sizes.insert(lf.size);
  return sizes;
}
int main() {
  for (int scenario=0; scenario<7; ++scenario) {
    GfxRenderer r;
    for (int id=1; id<=3; ++id) {
      r.fontMap[id]={{'A'}};
      r.fontMap[id+3]={{'A',0x4E00}};
      r.setFallbackFont(id,id+3);
    }
    // The size-matched builtin CJK subsets: the high-DPI table routes UI_10/UI_12 to
    // their 14/16 pt faces, whose own fallback is the wide 12 pt one (id 6).
    r.fontMap[CJK_UI_14_FONT_ID]={{'A',0x4E00}};
    r.fontMap[CJK_UI_16_FONT_ID]={{'A',0x4E00}};
    r.setFallbackFont(CJK_UI_14_FONT_ID, CJK_UI_12_FONT_ID);
    r.setFallbackFont(CJK_UI_16_FONT_ID, CJK_UI_12_FONT_ID);
    const int builtinCjk[3]={CJK_UI_12_FONT_ID, CJK_UI_14_FONT_ID, CJK_UI_16_FONT_ID};
    r.fontMap[READER_STATUS_FONT_ID]=r.fontMap[SMALL_FONT_ID];
    r.fontMap[READER_ESTIMATE_FONT_ID]=r.fontMap[UI_10_FONT_ID];
    r.setFallbackFont(READER_STATUS_FONT_ID,CJK_UI_8_FONT_ID);
    r.setFallbackFont(READER_ESTIMATE_FONT_ID,CJK_UI_10_FONT_ID);
    SdCardFontSystem s;
    // The high-DPI table asks for 12/14/16 pt on every target; Read Pico's own override
    // list happens to be the same three sizes.
    const int missingSize = 16;
    const int failingSize = 12;
    if (scenario==1) s.registry_.family.files.erase(missingSize);
    if (scenario==2) s.manager_.failSize=failingSize;
    if (scenario==3) s.manager_.coverage={'A'};
    if (scenario==6) s.manager_.coverage={'A',0x03B1};
    memory::healthy = scenario!=4;
    const int readerSize = scenario==5 ? 12 : 14;
    assert(s.manager_.loadFamily(s.registry_.family, r, readerSize));
    const auto capacity=s.manager_.loaded_.capacity();
    assert(capacity==(EXPECT_READPICO ? 5 : 4));
    s.setupUiFallbacks(r);
    assert(s.manager_.loaded_.capacity()==capacity);

    // Which gates the compiled build actually has:
    //   0  no-PSRAM target: setupUiFallbacks returns immediately, only the reader face
    //      stays resident;
    //   1  PSRAM target: the headroom check plus (non-Read-Pico) the reader probe;
    //   2  Read Pico simulator: neither gate is compiled, so the faces always install.
    const bool active = EXPECT_UI_FACE_POLICY==0 ? false
                        : EXPECT_UI_FACE_POLICY==2 ? true
                        : (memory::healthy && (EXPECT_READPICO || scenario!=3));
    // Scenario 3 models a Latin-only family and scenario 6 one that adds Greek only.
    const bool sdCoversGreek = scenario != 3;
    const bool sdCoversHan = scenario != 3 && scenario != 6;
    // When setupUiFallbacks bails out early it must leave every mapping exactly as it
    // found it, so the expected chain is the preset one (id -> id+3) in that case.
    const int statusBuiltin = active ? CJK_UI_12_FONT_ID : CJK_UI_8_FONT_ID;
    const int estimateBuiltin = active ? CJK_UI_14_FONT_ID : CJK_UI_10_FONT_ID;
    std::set<int> expected;
    if (active) {
      expected.insert(readerSize);
      for (int pt : {12,14,16}) {
        if (scenario==1 && pt==missingSize) continue;
        if (scenario==2 && pt==failingSize) continue;
        expected.insert(pt);
      }
    } else {
      expected.insert(readerSize);
    }
    assert(loadedSizes(s.manager_)==expected);
    // Reader sizes are the only ones allowed a PSRAM glyph arena.
    assert(s.manager_.readerCacheLoads==1);

    // Every row keeps interface typography: Latin ink stays on the builtin face.
    for (int id=1; id<=3; ++id) {
      assert(r.resolveFontFamilyId(id)==id);
      assert(r.resolveTextFontId(id,"A")==id);
      // A Han character the builtin CJK subset carries always resolves to that subset,
      // whether or not an SD face is installed.
      assert(r.resolveTextFontId(id,"一")==(active ? builtinCjk[id-1] : id+3));
      const int sdId=100+(id==1 ? 12 : id==2 ? 14 : 16);
      const bool sdLoaded = active && expected.count(sdId-100) != 0;
      if (sdLoaded && sdCoversGreek && active) {
        // ... and a name character outside that subset is supplied by the SD face.
        assert(r.resolveTextFontId(id,"α")==sdId);
      } else {
        assert(r.resolveTextFontId(id,"α")==id);
      }
    }
    if (EXPECT_READPICO) {
      for (int id : {READER_STATUS_FONT_ID, READER_ESTIMATE_FONT_ID}) {
        const int pt=id==READER_STATUS_FONT_ID ? 12 : 14;
        const int builtin=id==READER_STATUS_FONT_ID ? statusBuiltin : estimateBuiltin;
        const bool loaded = active && expected.count(pt) != 0;
        if (loaded) {
          // The footer rows render IN the SD family (preferred), with the builtin CJK
          // subset as their fallback.
          assert(r.resolveFontFamilyId(id)==100+pt);
          assert(r.resolveTextFontId(id,"A")==100+pt);
          assert(r.resolveTextFontId(id,"一")==(sdCoversHan ? 100+pt : builtin));
        } else {
          assert(r.resolveFontFamilyId(id)==id);
          assert(r.resolveTextFontId(id,"一")==builtin);
        }
      }
    }
    // Measuring and drawing agree on the face for every representative run.
    for (const char* text : {"A","一","α","龘"}) {
      measured=drawn=nullptr;
      const int chosen=r.resolveTextFontId(1,text);
      r.getTextWidth(1,text);
      const void* measuredFace=measured;
      r.drawText(1,0,0,text);
      assert(measuredFace==&r.fontMap.at(chosen));
      assert(drawn==measuredFace);
    }
    // Batching only fires when the resolved face is an SD font.
    if (active && r.sdCardFonts_.count(112) != 0 && sdCoversGreek) {
      const char* titles[]={"一","α"};
      r.prewarmFallbackText(1, [](const void* ctx,uint32_t i) {
        return static_cast<const char* const*>(ctx)[i];
      }, titles, 2);
      assert(r.sdCardFonts_.at(112)->batchPrewarms==1);
    }
    // Unloading the SD family restores the builtin chain exactly.
    s.manager_.unloadAll(r);
    assert(r.preferredFontMap_.empty());
    assert(r.sdCardFonts_.empty());
    for (int id=1; id<=3; ++id) {
      assert(r.resolveFontFamilyId(id)==id);
      assert(r.resolveTextFontId(id,"一")==(active ? builtinCjk[id-1] : id+3));
    }
    if (EXPECT_READPICO) {
      // The high-DPI table re-points the footer rows at the size-matched subsets, and
      // that mapping survives the SD family being unloaded.
      assert(r.resolveFontFamilyId(READER_STATUS_FONT_ID)==READER_STATUS_FONT_ID);
      assert(r.resolveTextFontId(READER_STATUS_FONT_ID,"一")==statusBuiltin);
      assert(r.resolveFontFamilyId(READER_ESTIMATE_FONT_ID)==READER_ESTIMATE_FONT_ID);
      assert(r.resolveTextFontId(READER_ESTIMATE_FONT_ID,"一")==estimateBuiltin);
    }
  }
}
'''
        configurations = (
            ('readpico', ['CONFIG_IDF_TARGET_ESP32S3=1', 'BOARD_HAS_PSRAM', 'FREEINK_DEVICE_READPICO=1'], True),
            ('readpico_simulator', ['SIMULATOR', 'CROSSPOINT_EMULATED=1', 'FREEINK_DEVICE_READPICO=1'], True),
            ('s3', ['CONFIG_IDF_TARGET_ESP32S3=1', 'BOARD_HAS_PSRAM'], True),
            ('c3', ['CONFIG_IDF_TARGET_ESP32C3=1'], False),
            ('s3_no_psram', ['CONFIG_IDF_TARGET_ESP32S3=1'], False),
            ('simulator', ['CONFIG_IDF_TARGET_ESP32S3=1', 'BOARD_HAS_PSRAM', 'SIMULATOR'], True),
            ('emulated', ['CONFIG_IDF_TARGET_ESP32S3=1', 'BOARD_HAS_PSRAM', 'CROSSPOINT_EMULATED'], True),
        )
        # 0 = guard returns immediately, 1 = headroom + probe gates, 2 = no gates at all.
        faces_policy = {'readpico': 1, 'readpico_simulator': 2, 's3': 1, 'c3': 0,
                        's3_no_psram': 0, 'simulator': 1, 'emulated': 1}
        with tempfile.TemporaryDirectory(prefix='ui-fallback-') as directory:
            cpp = Path(directory) / 'check.cpp'
            exe = Path(directory) / 'check'
            cpp.write_text(f'#include "{ROOT}/src/components/UiHighDpiProfile.h"\n' + program)
            for name, defines, enabled in configurations:
                with self.subTest(target=name):
                    no_psram = any(value.startswith('CONFIG_IDF_TARGET_ESP32C3') for value in defines) or \
                        not any(value == 'BOARD_HAS_PSRAM' for value in defines)
                    subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                                    '-DENABLE_CHINESE_VERSION=1', '-DCROSSMUX_UI_PROFILE_HIGH_DPI',
                                    f'-DEXPECT_ENABLED={int(enabled)}',
                                    f'-DEXPECT_READPICO={int(name.startswith("readpico"))}',
                                    f'-DEXPECT_C3={int(name == "c3")}',
                                    f'-DEXPECT_UI_FACE_POLICY={faces_policy[name]}',
                                    *[f'-D{value}' for value in defines],
                                    '-I', str(ROOT / 'src'),
                                    '-I', str(ROOT / 'lib/Utf8'), '-I', str(ROOT / 'lib/EpdFont'),
                                    '-I', str(ROOT / 'lib/MiniBidi'), str(cpp), '-o', str(exe)],
                                   check=True)
                    subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    unittest.main()