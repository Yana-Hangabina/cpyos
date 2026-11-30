"""Compile production glyph decoding and reader native-gray failure branches."""
from pathlib import Path
import re
import unittest

from test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]


def gamma_lut(source):
    """The rasteriser's coverage gamma table, as committed.

    The packing path is only meaningful together with this table (a 4-bit glyph is the
    gamma-lifted coverage quantised to 16 levels), so the seam takes the production
    table rather than a copy that can drift from it.
    """
    start = source.index('constexpr uint8_t kTtfCoverGammaLut[256] = {')
    return source[start:source.index('};', start) + 2]


def threshold_state(source):
    """Production defaults for the B/W ink thresholds (50% UI, 25% fast turn)."""
    names = ('s_bwGlyphThreshold', 's_bwGlyphThreshold4', 's_grayscaleTextBinary',
             's_grayscaleTextBinaryThreshold4')
    lines = re.findall(r'^(?:uint8_t|bool) GfxRenderer::(s_\w+) = .*;$', source, re.M)
    return ''.join(line for line in re.findall(r'^(?:uint8_t|bool) GfxRenderer::s_\w+ = .*;$', source, re.M)
                   if re.match(r'^\w+ GfxRenderer::(\w+)', line).group(1) in names)


class VectorGrayFallbackTest(unittest.TestCase):
    def test_four_bit_glyphs_in_native_bw_selector_rotated_and_scaled_paths(self):
        source = (ROOT / 'lib/GfxRenderer/GfxRenderer.cpp').read_text()
        header = (ROOT / 'lib/GfxRenderer/GfxRenderer.h').read_text()
        helpers = ''.join(method(source, name) for name in (
            'static void drawGlyphPixel(', 'constexpr uint8_t dilate2BitCoverage(',
            'static uint8_t get4BitCoverage(', 'static uint8_t get2BitCoverage(',
            'static void draw2BitGlyphPixel(', 'static void draw4BitGlyphPixel('))
        thresholds = ''.join(method(source, name) for name in (
            'uint8_t GfxRenderer::bwGlyphThreshold()', 'uint8_t GfxRenderer::bwGlyphThreshold4()',
            'bool GfxRenderer::grayscaleTextBinary()', 'uint8_t GfxRenderer::grayscaleTextBinaryThreshold4()'))
        run_cpp(r'''
#include <array>
#include <cassert>
#include <cstdint>
#define LOG_DBG(...) ((void)0)
bool s_traceText = false;
struct EpdGlyph {uint8_t width=16,height=1; int left=0,top=0; uint16_t advanceX=128;};
struct EpdFontData {bool is2Bit=true,is4Bit=true; int ascender=0;};
struct EpdFontFamily {
 enum Style : uint8_t {REGULAR=0,BOLD=1,SUP=16,SUB=32};
 EpdGlyph glyph; EpdFontData data;
 const EpdGlyph* getGlyphMetrics(uint32_t,EpdGlyph&,Style)const{return &glyph;}
 const EpdFontData* getData(Style)const{return &data;}
};
struct GfxRenderer {
 enum RenderMode {BW,GRAYSCALE_LSB,GRAYSCALE_MSB};
 struct TwoBitPixel {bool draw,state;};
''' + method(header, 'static constexpr TwoBitPixel mapTwoBitPixel(')
            + method(header, 'static constexpr TwoBitPixel mapTwoBitGlyphCoverage(') + r'''
 static uint8_t s_bwGlyphThreshold, s_bwGlyphThreshold4, s_grayscaleTextBinaryThreshold4;
 static bool s_grayscaleTextBinary;
 static uint8_t bwGlyphThreshold();
 static uint8_t bwGlyphThreshold4();
 static bool grayscaleTextBinary();
 static uint8_t grayscaleTextBinaryThreshold4();
 bool native=false;
 std::array<uint8_t,8> packed{0x01,0x23,0x45,0x67,0x89,0xab,0xcd,0xef};
 mutable std::array<int,32> pixels,grays;
 GfxRenderer(){pixels.fill(-1);grays.fill(-1);}
 bool grayPlanesAreAbsolute()const{return false;}
 bool glyphIntersectsStrip(int,int,int,int)const{return true;}
 bool isGrayscale16Active()const{return native;}
 const uint8_t* getGlyphBitmap(const EpdFontData*,const EpdGlyph*)const{return packed.data();}
 void drawPixel(int x,int y,bool state)const{pixels[x+y]=state;}
 void drawGrayscale16Pixel(int x,int y,uint8_t gray)const{grays[x+y]=gray;}
 void fillRect(int,int,int,int,bool)const{assert(false);}
};
''' + threshold_state(source) + '\n' + thresholds + r'''
enum class TextRotation {None,Rotated90CW};
template<TextRotation R=TextRotation::None,typename... Args>
void renderMissingGlyph(Args...){assert(false);}
''' + helpers + '\n#pragma GCC diagnostic push\n#pragma GCC diagnostic ignored "-Wunused-but-set-parameter"\n'
            + method(source, 'static void renderCharScaled(') + '\n#pragma GCC diagnostic pop\n'
            + '\ntemplate<TextRotation rotation=TextRotation::None>\n'
            + method(source, 'static void renderCharImpl(') + r'''
int main(){
 EpdFontFamily font;
 for(auto mode:{GfxRenderer::BW,GfxRenderer::GRAYSCALE_LSB,GfxRenderer::GRAYSCALE_MSB}){
  GfxRenderer r; renderCharImpl(r,mode,font,65,0,0,true,EpdFontFamily::REGULAR);
  for(int i=0;i<16;++i){
   // The packed byte carries 16 coverage nibbles (i itself). B/W inks a 4-bit face at the
   // configured nibble threshold -- the 25%/50% weight switch -- while the LSB/MSB planes
   // keep the legacy 2-bit mapping, so a 4-bit face is never reinterpreted as 2bpp.
   const uint8_t nibble=get4BitCoverage(r.packed.data(),i);
   assert(nibble==i);
   const bool ink = mode==GfxRenderer::BW ? nibble >= GfxRenderer::bwGlyphThreshold4()
                   : GfxRenderer::mapTwoBitGlyphCoverage(mode,i>>2).draw;
   assert(r.pixels[i]==(ink?int(mode==GfxRenderer::BW?true
                                :GfxRenderer::mapTwoBitGlyphCoverage(mode,i>>2).state):-1));
  }
  GfxRenderer rotated;
  renderCharImpl<TextRotation::Rotated90CW>(rotated,mode,font,65,0,15,true,EpdFontFamily::REGULAR);
  for(int i=0;i<16;++i)assert(rotated.pixels[15-i]==r.pixels[i]);
 }
 GfxRenderer native; native.native=true;
 renderCharImpl(native,GfxRenderer::BW,font,65,0,0,true,EpdFontFamily::REGULAR);
 assert(native.grays[0]==-1); // coverage 0 is background: skipped, not painted white
 for(int i=1;i<16;++i)assert(native.grays[i]==(15-i)*17);
 // Synthetic bold widens the ink deterministically, and it bypasses the native
 // 16-level path (that branch requires syntheticBoldPixels == 0, so a dilated 4-bit
 // glyph is thresholded rather than written as coverage).
 std::array<int,32> plain{};
 {
  GfxRenderer g; renderCharImpl(g,GfxRenderer::BW,font,65,0,0,true,EpdFontFamily::REGULAR,0);
  plain=g.pixels;
 }
 for(uint8_t bold:{uint8_t(1),uint8_t(2),uint8_t(3)}){
  GfxRenderer a,b; a.native=true;
  renderCharImpl(a,GfxRenderer::BW,font,65,0,0,true,EpdFontFamily::REGULAR,bold);
  renderCharImpl(b,GfxRenderer::BW,font,65,0,0,true,EpdFontFamily::REGULAR,bold);
  assert(a.pixels==b.pixels);
  for(int i=0;i<32;++i){
   if(plain[i]==1) assert(a.pixels[i]==1);  // dilation never removes ink
   assert(a.grays[i]==-1);                  // the native coverage path is bypassed
  }
 }
 // Original reported sample must be 1010 in BW, with no 2bpp reinterpretation: the two
 // 15-nibbles clear the 4-bit threshold and the two 0-nibbles stay background.
 GfxRenderer sample;sample.packed={0xf0,0xf0};font.glyph.width=4;
 renderCharImpl(sample,GfxRenderer::BW,font,65,0,0,true,EpdFontFamily::REGULAR);
 assert(sample.pixels[0]==1&&sample.pixels[1]==-1&&sample.pixels[2]==1&&sample.pixels[3]==-1);
 GfxRenderer scaled;scaled.packed={0xf0,0xf0};
 renderCharScaled(scaled,GfxRenderer::BW,font,65,0,0,true,EpdFontFamily::REGULAR,0);
 assert(scaled.pixels[0]==1&&scaled.pixels[1]==1);
}
''')

    def test_four_bit_packing_preserves_all_legacy_two_bit_thresholds(self):
        ttf = (ROOT / 'lib/EpdFont/TtfEpdFont.cpp').read_text()
        renderer = (ROOT / 'lib/GfxRenderer/GfxRenderer.cpp').read_text()
        packing = method(ttf, 'if (f.fourBit)')
        helpers = ''.join(method(renderer, name) for name in (
            'static uint8_t get4BitCoverage(', 'static uint8_t get2BitCoverage('))
        run_cpp(r'''
#include <cassert>
#include <cstdint>
''' + gamma_lut(ttf) + r'''
''' + helpers + r'''
int main(){
 uint8_t dst[128]{};
 struct {bool fourBit=true;} f;
 int darker=0;
 for(int i=0;i<256;++i){
  const uint8_t a=static_cast<uint8_t>(i);
''' + packing + r'''
  // Legacy 2-bit band for this coverage value.
  const uint8_t legacy=a<64?0:a<128?1:a<192?2:3;
  const uint8_t fallback=get2BitCoverage(dst,i,true);
  // The 4-bit path carries the 0.6 coverage gamma (TtfEpdFont.cpp kTtfCoverGammaLut),
  // which lifts mid-tones: a 4-bit glyph drawn through the 2-bit path is never lighter
  // than the legacy packing, and the two extremes still map exactly.
  assert(fallback>=legacy);
  if(a==0) assert(fallback==0);
  if(a==255) assert(fallback==3);
  if(i>0) assert(get4BitCoverage(dst,i-1)<=get4BitCoverage(dst,i));  // monotone
  darker += fallback>legacy;
 }
 // The gamma means most steps land one level higher than the legacy packing; pin that the
 // gap exists (so a table edit is noticed) without pinning a count that legitimately moves.
 assert(darker>0 && darker<256);
}
''')

    def test_reader_start_commit_failure_submits_complete_bw_and_gates_images_background_bold_aa(self):
        source = (ROOT / 'src/activities/reader/EpubReaderActivity.cpp').read_text()
        refresh = (ROOT / 'src/activities/reader/ReaderRefresh.h').read_text()
        eligibility = source[source.index('  const bool use16LevelText ='):
                             source.index(';', source.index('  const bool use16LevelText =')) + 1]
        a = source.index('  if (use16LevelText) {', source.index('  const auto tDisplay'))
        branch = method(source[a:], 'if (use16LevelText)')
        run_cpp(r'''
#include <cassert>
#include <cstdint>
#include <utility>
template<typename... T> void log(T&&...){}
#define LOG_DBG(...) log(__VA_ARGS__)
#define LOG_ERR(...) log(__VA_ARGS__)
#define LOG_INF(...) log(__VA_ARGS__)
unsigned millis(){return 0;}
struct HalDisplay {enum RefreshMode {FULL_REFRESH, HALF_REFRESH, FAST_REFRESH};};
struct {int periodicFullRefresh=0;bool readingBackgroundEnabled=false;
        int getRefreshFrequency()const{return 15;}} SETTINGS;
namespace ReaderUtils {
''' + method(refresh, 'inline bool& fullRefreshSuppressed(')
      + method(refresh, 'inline HalDisplay::RefreshMode consumeRefreshMode(') + r'''
}
struct GfxRenderer {
 enum Mode {BW}; bool start=true,commit=true,active=false,page=false,status=false;
 int bwFrames=0,nativeFrames=0; unsigned levels=16; bool lastClean=false;
 unsigned getGrayscaleLevels(){return levels;}
 bool beginGrayscale16(){if(start){active=true;page=status=false;}return start;}
 bool commitGrayscale16(bool clean){++nativeFrames;lastClean=clean;active=false;return commit;}
 void cancelGrayscale16(){active=false;}
 void setRenderMode(Mode){assert(!active);}
 void clearScreen(){page=status=false;}
 void displayBuffer(HalDisplay::RefreshMode){assert(!active&&page&&status);++bwFrames;}
};
struct {bool four=true;bool readerFaceIsFourBit(){return four;}} sdFontSystem [[maybe_unused]];
struct {bool switching=false;bool isSwitchPending(){return switching;}} activityManager;
struct Probe {
 GfxRenderer renderer;bool needsTextGrayscale=true,pageHasImages=false;int pagesUntilFullRefresh=5;
 bool readerFaceFourBit=true,gestureHintVisible=false;int orientedMarginTop=0,orientedMarginRight=0;
 void drawBookmarkCorner(int,int){}
 void drawGestureHint(){}
 bool eligible(){''' + eligibility + r''' return use16LevelText;}
 void render(){const bool use16LevelText=eligible();const unsigned t0=0;
  const auto renderPageWithGuideLines=[&]{renderer.page=true;};
  const auto renderStatusBar=[&]{renderer.status=true;};
''' + branch + r'''
 }
};
int main(){
 for(bool start:{false,true})for(bool commit:{false,true}){
  Probe p;p.renderer.start=start;p.renderer.commit=commit;
  const int before=p.pagesUntilFullRefresh;
  p.render();
  assert(!p.renderer.active);
  if (start && commit) {
    // The successful pass consumes exactly one cadence tick and pushes nothing else.
    assert(p.renderer.bwFrames==0 && p.renderer.nativeFrames==1);
    assert(p.pagesUntilFullRefresh==before-1);
  } else {
    // A refused start or a failed commit re-submits the whole page as B/W and keeps the
    // clean debt, so the next page cleans.
    assert(p.renderer.bwFrames==1 && p.renderer.nativeFrames==int(start));
    assert(p.pagesUntilFullRefresh==1);
  }
 }
 // The pass is gated on 16-level availability, the reader face's coverage depth, the
 // page's own content and the reading background. Fake bold no longer has a say here;
 // it dilates at draw time (test_ui_font_fallback pins that rule).
 for(bool images:{false,true})for(bool background:{false,true})
 for(bool aa:{false,true})for(bool four:{false,true}){
  SETTINGS.readingBackgroundEnabled=background;
  Probe p;p.pageHasImages=images;p.needsTextGrayscale=aa;p.readerFaceFourBit=four;
  assert(p.eligible()==(aa && !images && !background && four));
 }
 SETTINGS.readingBackgroundEnabled=false;
 Probe p;p.needsTextGrayscale=false;assert(!p.eligible());
 p.needsTextGrayscale=true;p.renderer.levels=4;assert(!p.eligible());
 p.renderer.levels=16;p.readerFaceFourBit=false;assert(!p.eligible());
 p.readerFaceFourBit=true;activityManager.switching=true;p.render();
 assert(!p.renderer.active&&p.renderer.bwFrames==0&&p.renderer.nativeFrames==0);
}
''')


if __name__ == '__main__':
    unittest.main()