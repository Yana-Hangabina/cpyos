#include "ParsedText.h"

#include <InvokeCallback.h>

#include <BidiUtils.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <string_view>
#include <vector>

#include "LineBreakRules.h"
#include "CjkBreaks.h"
#include "TokenBoundary.h"
#include "hyphenation/HyphenationCommon.h"
#include "hyphenation/Hyphenator.h"

constexpr int MAX_COST = std::numeric_limits<int>::max();
// Ceiling for the reader-level first-line indent (book CSS indent + the fine
// px adjustment). Well under any realistic viewport width, but enough to keep
// a corrupted setting from starving the first line.
constexpr int kMaxFirstLineIndentPx = 240;

namespace {

// Soft hyphen byte pattern used throughout EPUBs (UTF-8 for U+00AD).
constexpr char SOFT_HYPHEN_UTF8[] = "\xC2\xAD";
constexpr size_t SOFT_HYPHEN_BYTES = 2;
// Paragraph-level direction: scan the first N words to find base direction.
constexpr size_t RTL_PARAGRAPH_PROBE_WORDS = 3;
// Per-word: scan enough chars to see through leading neutrals (quotes, numbers)
// before giving up. 64 is a hedge for pathological cases like long numeric tokens.
constexpr int RTL_PER_WORD_PROBE_DEPTH = 64;
constexpr size_t MIN_JUSTIFY_GAPS = 1;

// Byte-level pre-check: Hebrew UTF-8 lead bytes 0xD6-0xD7, Arabic/Syriac 0xD8-0xDB.
bool mayContainRtlBytes(const char* str) {
  for (const auto* p = reinterpret_cast<const unsigned char*>(str); *p; ++p) {
    if (*p >= 0xD6 && *p <= 0xDB) return true;
  }
  return false;
}

// Returns the first rendered codepoint of a word (skipping leading soft hyphens).
uint32_t firstCodepoint(const std::string_view word) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(word.data());
  const auto* const end = ptr + word.size();
  while (ptr < end) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    if (cp == 0) return 0;
    if (cp != 0x00AD) return cp;  // skip soft hyphens
  }
  return 0;
}

// Returns the last codepoint of a word by scanning backward for the start of the last UTF-8 sequence.
uint32_t lastCodepoint(const std::string_view word) {
  if (word.empty()) return 0;
  // UTF-8 continuation bytes start with 10xxxxxx; scan backward to find the leading byte.
  size_t i = word.size() - 1;
  while (i > 0 && (static_cast<uint8_t>(word[i]) & 0xC0) == 0x80) {
    --i;
  }
  const auto* ptr = reinterpret_cast<const unsigned char*>(word.data() + i);
  return utf8NextCodepoint(&ptr);
}

bool containsSoftHyphen(const std::string_view word) { return word.find(SOFT_HYPHEN_UTF8) != std::string_view::npos; }

bool containsCjkBreakableCodepoint(const std::string_view text) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(text.data());
  while (*ptr) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    if (utf8IsCjkBreakable(cp)) {
      return true;
    }
  }
  return false;
}

uint32_t countCodepoints(const std::string_view text) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(text.data());
  const auto* const end = ptr + text.size();
  uint32_t count = 0;
  while (ptr < end) {
    utf8NextCodepoint(&ptr);
    count++;
  }
  return count;
}

// Line-end split points inside a Hangul word, using the CJK boundary rules (no hyphen is drawn).
std::vector<Hyphenator::BreakInfo> hangulLineEndBreaks(const std::string& word) {
  std::vector<Hyphenator::BreakInfo> breaks;
  if (word.empty()) return breaks;
  const auto* const start = reinterpret_cast<const unsigned char*>(word.c_str());
  const auto* ptr = start;
  uint32_t prev = utf8NextCodepoint(&ptr);
  while (*ptr) {
    const size_t offset = static_cast<size_t>(ptr - start);
    const uint32_t cur = utf8NextCodepoint(&ptr);
    if ((utf8IsHangul(prev) || utf8IsHangul(cur)) && CjkBreaks::boundaryAllowsBreak(prev, cur)) {
      breaks.push_back({offset, false});
    }
    prev = cur;
  }
  return breaks;
}

int computeJustifyExtra(const int spareSpace, const size_t gapCount) {
  if (gapCount < MIN_JUSTIFY_GAPS || spareSpace <= 0) return 0;
  // Distribute the spare space evenly across gaps. Do NOT bail out to 0 when the
  // per-gap stretch is large: a sparse line (few words on a wide page) legitimately
  // needs big gaps to reach the margin. Returning 0 there disables justification for
  // that line, leaving it right-aligned (RTL) / left-aligned (LTR) — the mismatched
  // alignment bug. Match the un-capped behavior of the old code.
  return spareSpace / static_cast<int>(gapCount);
}

// Removes every soft hyphen in-place so rendered glyphs match measured widths.
void stripSoftHyphensInPlace(std::string& word) {
  size_t pos = 0;
  while ((pos = word.find(SOFT_HYPHEN_UTF8, pos)) != std::string::npos) {
    word.erase(pos, SOFT_HYPHEN_BYTES);
  }
}

constexpr int scaleSpace(const int advance, const uint8_t wordSpacingPercent) {
  return wordSpacingPercent == 100 ? advance : (advance * wordSpacingPercent + 50) / 100;
}

// Returns the advance width for a word while ignoring soft hyphen glyphs and optionally appending a visible hyphen.
// Uses advance width (sum of glyph advances + kerning) rather than bounding box width so that italic glyph overhangs
// don't inflate inter-word spacing.
// `word` is usually NUL-terminated at data()[size()] (arena entries and
// std::string arguments), but focus-split candidates pass PREFIX views of a
// stored word. Probing data()[size()] is in-bounds for every caller (it is
// either the word's own NUL or a mid-word byte of the same arena entry) and
// routes unterminated views through the copying path so the C API never
// measures past the view.
uint16_t measureWordWidth(const GfxRenderer& renderer, const int fontId, const std::string_view word,
                          const EpdFontFamily::Style style, const int8_t characterSpacing,
                          const uint8_t wordSpacingPercent, const bool appendHyphen = false) {
  if (word.size() == 1 && word[0] == ' ' && !appendHyphen) {
    return scaleSpace(renderer.getSpaceWidth(fontId, style), wordSpacingPercent);
  }
  const bool hasSoftHyphen = containsSoftHyphen(word);
  if (!hasSoftHyphen && !appendHyphen && word.data()[word.size()] == '\0') {
    return renderer.getTextAdvanceX(fontId, word.data(), style, characterSpacing);
  }

  std::string sanitized(word);
  if (hasSoftHyphen) {
    stripSoftHyphensInPlace(sanitized);
  }
  if (appendHyphen) {
    sanitized.push_back('-');
  }
  return renderer.getTextAdvanceX(fontId, sanitized.c_str(), style, characterSpacing);
}

// True when a token ends with a hyphen or dash that allows a line break after it. U+00AD is
// excluded because it renders as nothing, so only a hyphenation break -- which substitutes a
// visible '-' -- may use it; U+2011 because forbidding that break is its purpose.
bool endsWithBreakableHyphen(const std::string_view token) {
  if (token.empty()) return false;
  return TokenBoundary::allowsBreakAfterExplicitHyphen(lastCodepoint(token));
}

// Focus Reading renders the first `focusBoundary` bytes of a token bold and the rest at the
// token's own style; 0 means no emphasis. The bold run is at most 9 codepoints (see addWord),
// so it is copied to a stack buffer rather than a substring: this runs once per word during
// pagination and must not allocate.
constexpr size_t FOCUS_PREFIX_BUF_SIZE = 40;

// Bold prefix width plus kerning across the weight change. In LTR this is also
// the offset to the regular suffix; in RTL it contributes to the total word width.
uint16_t measureFocusPrefixAdvance(const GfxRenderer& renderer, const int fontId, const std::string_view word,
                                   const EpdFontFamily::Style style, const uint8_t focusBoundary,
                                   const int8_t characterSpacing) {
  char prefixBuf[FOCUS_PREFIX_BUF_SIZE];
  const size_t prefixLen = std::min<size_t>(focusBoundary, FOCUS_PREFIX_BUF_SIZE - 1);
  memcpy(prefixBuf, word.data(), prefixLen);
  prefixBuf[prefixLen] = '\0';

  const auto boldStyle = static_cast<EpdFontFamily::Style>(style | EpdFontFamily::BOLD);
  const auto* suffixPtr = reinterpret_cast<const unsigned char*>(word.data() + focusBoundary);
  const uint32_t suffixFirst = utf8NextCodepoint(&suffixPtr);
  const bool rtl = BidiUtils::startsWithRtl(prefixBuf);
  const int kerning =
      rtl ? renderer.getKerning(fontId, suffixFirst, lastCodepoint(prefixBuf), style, characterSpacing)
          : renderer.getKerning(fontId, lastCodepoint(prefixBuf), suffixFirst, boldStyle, characterSpacing);
  return static_cast<uint16_t>(renderer.getTextAdvanceX(fontId, prefixBuf, boldStyle, characterSpacing) + kerning);
}

// Advance width of a whole token, accounting for a bold focus prefix when it has one.
uint16_t measureFocusWordWidth(const GfxRenderer& renderer, const int fontId, const std::string_view word,
                               const EpdFontFamily::Style style, const uint8_t focusBoundary,
                               const int8_t characterSpacing, const uint8_t wordSpacingPercent,
                               const bool appendHyphen = false) {
  if (focusBoundary == 0) {
    return measureWordWidth(renderer, fontId, word, style, characterSpacing, wordSpacingPercent, appendHyphen);
  }
  if (focusBoundary >= word.size()) {
    // The bold run covers the whole token, as for a split candidate ending on the boundary.
    return measureWordWidth(renderer, fontId, word, static_cast<EpdFontFamily::Style>(style | EpdFontFamily::BOLD),
                            characterSpacing, wordSpacingPercent, appendHyphen);
  }
  // Through measureWordWidth (not getTextAdvanceX directly): `word` itself can
  // be an unterminated prefix view here, and the suffix view inherits that.
  const uint16_t suffixWidth = measureWordWidth(renderer, fontId, word.substr(focusBoundary), style, characterSpacing,
                                                wordSpacingPercent, appendHyphen);
  return measureFocusPrefixAdvance(renderer, fontId, word, style, focusBoundary, characterSpacing) + suffixWidth;
}

// RTL draws the regular suffix on the left and the bold prefix on the right.
uint16_t measureFocusRtlSplitAdvance(const GfxRenderer& renderer, const int fontId, const std::string_view word,
                                     const EpdFontFamily::Style style, const uint8_t boundary,
                                     const int8_t characterSpacing) {
  const auto suffix = word.substr(boundary);
  const int kerning =
      renderer.getKerning(fontId, firstCodepoint(suffix), lastCodepoint(word.substr(0, boundary)), style,
                          characterSpacing);
  return measureWordWidth(renderer, fontId, suffix, style, characterSpacing, 100) + kerning;
}

// Focus boundaries for the two halves of a token split at `splitOffset`.
uint8_t focusBoundaryBefore(const uint8_t focusBoundary, const size_t splitOffset) {
  return static_cast<uint8_t>(std::min<size_t>(focusBoundary, splitOffset));
}
uint8_t focusBoundaryAfter(const uint8_t focusBoundary, const size_t splitOffset) {
  return focusBoundary > splitOffset ? static_cast<uint8_t>(focusBoundary - splitOffset) : 0;
}

// Checks if a UTF-8 codepoint should be counted as part of a word for Focus Reading
bool isWordCharacter(uint32_t cp) {
  // ASCII range (Catches 95%+ of characters immediately)
  if (cp < 128) {
    // Bitwise trick: (cp | 0x20) converts uppercase ASCII to lowercase.
    // This checks for A-Z and a-z mathematically, avoiding memory lookups and <cctype>
    return ((cp | 0x20) >= 'a' && (cp | 0x20) <= 'z') || cp == '\'';
  }

  // General Punctuation Block, Currency, Math, Arrows, & Symbols (0x2000 - 0x2BFF)
  if (cp >= 0x2000 && cp <= 0x2BFF) {
    // Explicitly allow smart quotes, reject all other general punctuation (em-dashes, etc.)
    return cp == 0x2018 || cp == 0x2019;
  }

  // Latin-1 Punctuation Block (0x00A1 - 0x00BF)
  if (cp >= 0x00A1 && cp <= 0x00BF) {
    // Allow ordinal indicators and micro sign, reject the rest (¡, ¿, «, », etc.)
    return cp == 0x00AA || cp == 0x00B5 || cp == 0x00BA;
  }

  // Rejects Two-em dash, Three-em dash, Double oblique hyphen, etc.
  if (cp >= 0x2E00 && cp <= 0x2E7F) return false;

  // Rejects Modifier Minus (0x02D7), Small Hyphen (0xFE63), and Fullwidth Hyphen (0xFF0D)
  if (cp == 0x02D7 || cp == 0xFE63 || cp == 0xFF0D) return false;
  // Assume all other Unicode ranges (accented letters, Cyrillic, Greek, etc.) are valid

  return true;
}

}  // namespace

uint32_t ParsedText::visibleOffsetBaseAt(const size_t wordIndex) const {
  uint32_t base = visibleOffsetBase;
  for (const auto& rebase : visibleOffsetRebases) {
    if (rebase.wordIndex > wordIndex) break;
    base = rebase.base;
  }
  return base;
}

uint32_t ParsedText::visibleOffsetAt(const size_t wordIndex) const {
  if (wordIndex >= wordVisibleOffsetDeltas.size()) return 0;
  return visibleOffsetBaseAt(wordIndex) + wordVisibleOffsetDeltas[wordIndex];
}

void ParsedText::pushVisibleOffset(const uint32_t offset) {
  uint32_t base = visibleOffsetBase;
  if (wordVisibleOffsetDeltas.empty()) {
    visibleOffsetBase = offset;
    base = offset;
  } else if (!visibleOffsetRebases.empty()) {
    base = visibleOffsetRebases.back().base;
  }

  if (offset < base || offset - base > std::numeric_limits<uint16_t>::max()) {
    visibleOffsetRebases.push_back({wordVisibleOffsetDeltas.size(), offset});
    base = offset;
  }
  wordVisibleOffsetDeltas.push_back(static_cast<uint16_t>(offset - base));
}

void ParsedText::insertVisibleOffset(const size_t wordIndex, const uint32_t offset) {
  const uint32_t base = wordIndex > 0 ? visibleOffsetBaseAt(wordIndex - 1) : visibleOffsetBase;
  for (auto& rebase : visibleOffsetRebases) {
    if (rebase.wordIndex >= wordIndex) rebase.wordIndex++;
  }

  uint32_t insertionBase = base;
  if (offset < base || offset - base > std::numeric_limits<uint16_t>::max()) {
    const auto rebaseIt = std::find_if(visibleOffsetRebases.begin(), visibleOffsetRebases.end(),
                                       [wordIndex](const auto& rebase) { return rebase.wordIndex > wordIndex; });
    visibleOffsetRebases.insert(rebaseIt, {wordIndex, offset});
    insertionBase = offset;
  }
  wordVisibleOffsetDeltas.insert(wordVisibleOffsetDeltas.begin() + wordIndex,
                                 static_cast<uint16_t>(offset - insertionBase));
}

void ParsedText::eraseVisibleOffsetPrefix(const size_t count) {
  if (count >= wordVisibleOffsetDeltas.size()) {
    wordVisibleOffsetDeltas.clear();
    visibleOffsetRebases.clear();
    visibleOffsetBase = 0;
    return;
  }

  const uint32_t newBase = visibleOffsetBaseAt(count);
  wordVisibleOffsetDeltas.erase(wordVisibleOffsetDeltas.begin(), wordVisibleOffsetDeltas.begin() + count);
  size_t writeIndex = 0;
  for (auto rebase : visibleOffsetRebases) {
    if (rebase.wordIndex <= count) continue;
    rebase.wordIndex -= count;
    visibleOffsetRebases[writeIndex++] = rebase;
  }
  visibleOffsetRebases.resize(writeIndex);
  visibleOffsetBase = newBase;
}

bool ParsedText::storeWord(const std::string_view text, WordStore::StoredWord& out) {
  if (wordStore.append(text.data(), text.size(), out)) return true;
  if (!droppedWords) {
    LOG_ERR("PTX", "OOM: dropping paragraph text (arena chunk alloc failed)");
  }
  droppedWords = true;
  return false;
}

// Maps an inline run's face onto this paragraph's slot table (1..3), or 0 for the
// block's own face. Three extra faces per paragraph matches the block-font cap, so a
// section cannot pin more faces than the reader budgeted for.
uint8_t ParsedText::slotForFontId(const int32_t fontId) {
  if (fontId == 0) return 0;
  for (uint8_t i = 0; i < wordFontIdCount; ++i) {
    if (wordFontIds[i] == fontId) return static_cast<uint8_t>(i + 1);
  }
  if (wordFontIdCount >= 3) {
    if (!wordFontSlotOverflowLogged) {
      wordFontSlotOverflowLogged = true;
      LOG_INF("PTX", "word font runs capped at 3 faces; this run keeps the block face");
    }
    return 0;
  }
  wordFontIds[wordFontIdCount] = fontId;
  return ++wordFontIdCount;
}

void ParsedText::pushWordFontSlot(const uint8_t slot) {
  if (wordFontSlots.empty()) {
    // Stay empty while every word uses the block face: that is what keeps a plain
    // paragraph's arena byte-identical to the pre-M5b layout.
    if (slot == 0) return;
    // `words` already holds this token, so every earlier one is a block-face word.
    wordFontSlots.assign(words.size() - 1, 0);
  }
  wordFontSlots.push_back(slot);
}

void ParsedText::insertWordFontSlot(const size_t index, const uint8_t slot) {
  if (wordFontSlots.empty()) return;
  if (index >= wordFontSlots.size()) {
    wordFontSlots.push_back(slot);
  } else {
    wordFontSlots.insert(wordFontSlots.begin() + static_cast<long>(index), slot);
  }
}

int ParsedText::fontIdAt(const size_t index, const int fontId) const {
  if (index >= wordFontSlots.size()) return fontId;
  const uint8_t slot = wordFontSlots[index];
  return slot > 0 && slot <= wordFontIdCount ? static_cast<int>(wordFontIds[slot - 1]) : fontId;
}

void ParsedText::addWord(std::string word, const EpdFontFamily::Style fontStyle, const bool underline,
                         const bool attachToPrevious, const uint32_t visibleTextOffset, const uint8_t linkId,
                         const int32_t fontId) {
  if (word.empty()) return;

  // The reader's indent mode overrides the book, so a paragraph that starts with
  // hand-typed spaces (U+3000 pairs are how most Chinese web novels indent) must
  // not get BOTH that indent and the reader's. Strip the leading run once, on the
  // paragraph's first non-empty word. Auto mode leaves the text untouched, which
  // is what keeps a book's own typography intact.
  if (stripLeadingIndent && paragraphStartPending) {
    size_t skip = 0;
    while (skip < word.size()) {
      const auto c = static_cast<unsigned char>(word[skip]);
      if (c == ' ' || c == '\t') {
        ++skip;
        continue;
      }
      if (c == 0xC2 && skip + 1 < word.size() && static_cast<unsigned char>(word[skip + 1]) == 0xA0) {
        skip += 2;  // U+00A0 no-break space
        continue;
      }
      if (c == 0xE3 && skip + 2 < word.size() && static_cast<unsigned char>(word[skip + 1]) == 0x80 &&
          static_cast<unsigned char>(word[skip + 2]) == 0x80) {
        skip += 3;  // U+3000 ideographic space
        continue;
      }
      break;
    }
    if (skip > 0) word.erase(0, skip);
    if (word.empty()) return;  // the whole word was indent: keep waiting
    paragraphStartPending = false;
  }

  // The device fonts carry no combining-mark positioning, so EPUB text stored in NFD
  // (a base letter followed by separate combining accents -- common for Vietnamese,
  // and used for many EPUB <h1> chapter headings) renders with the marks detached or
  // misplaced. Compose to NFC here, the single funnel every word passes through, so a
  // precomposed glyph is used instead. This runs once per word at layout time (the
  // result is cached in the section file) and is a cheap no-op for mark-free text.
  word = utf8ComposeNfc(word);

  EpdFontFamily::Style baseStyle = fontStyle;
  if (underline) {
    baseStyle = static_cast<EpdFontFamily::Style>(baseStyle | EpdFontFamily::UNDERLINE);
  }
  const bool wordStartsRtl = !hasRtlWord && mayContainRtlBytes(word.c_str()) &&
                             BidiUtils::startsWithRtl(word.c_str(), RTL_PER_WORD_PROBE_DEPTH);

  // All token pushes funnel through here: the arena append is the only
  // fallible step, and a failed append drops the token without touching the
  // parallel arrays (they must stay in lockstep with words).
  const uint8_t fontSlot = slotForFontId(fontId);
  const auto pushStyledToken = [&](std::string_view token, const EpdFontFamily::Style style, const bool continues,
                                   const bool noSpaceBefore, const uint8_t focusBoundary, const uint32_t tokenOffset,
                                   const bool padRuby) {
    WordStore::StoredWord stored;
    if (!storeWord(token, stored)) return;
    words.push_back(stored);
    wordStyles.push_back(style);
    wordContinues.push_back(continues);
    wordNoSpaceBefore.push_back(noSpaceBefore);
    wordFocusBoundary.push_back(focusBoundary);
    if (collectTouchLinks) wordLinkIds.push_back(linkId);
    pushWordFontSlot(fontSlot);
    pushVisibleOffset(tokenOffset);
    if (padRuby && !rubyTexts.empty()) {
      rubyTexts.push_back("");
    }
  };

  const auto pushToken = [&](std::string_view token, const bool continues, const bool noSpaceBefore,
                             const uint8_t focusBoundary, const uint32_t tokenOffset) {
    pushStyledToken(token, baseStyle, continues, noSpaceBefore, focusBoundary, tokenOffset, true);
  };

  bool effectiveAttachToPrevious = attachToPrevious;
  bool effectiveNoSpaceBefore = false;
  // Only a glued token (attachToPrevious == true, i.e. no whitespace separated it from the
  // previous one in the source) may be turned into a gap-less break opportunity. When real
  // whitespace separated the two words, that space is content and must be rendered: Korean
  // is a space-delimited script written in Hangul, which utf8IsCjkBreakable() covers.
  if (attachToPrevious && !words.empty() &&
      CjkBreaks::hasBreakOpportunityBetween(lastCodepoint(wordStore.view(words.back())), firstCodepoint(word))) {
    effectiveAttachToPrevious = false;
    effectiveNoSpaceBefore = true;
  }

  // Bulk-reserve the per-token parallel arrays before a burst of pushes so they
  // don't repeatedly double. Only the std::vector arrays are reserved: words and
  // rubyTexts are std::deque (chunked growth, no reserve()/capacity() and no large
  // contiguous reallocation to avoid). wordStyles' capacity gauges them all since
  // pushToken() keeps every array in lockstep.
  const auto ensureTokenCapacity = [&](const size_t additionalTokens) {
    if (additionalTokens == 0) return;
    const size_t requiredSize = words.size() + additionalTokens;
    if (wordStyles.capacity() >= requiredSize) return;

    size_t newCapacity = wordStyles.capacity() < 16 ? 16 : wordStyles.capacity();
    while (newCapacity < requiredSize) {
      newCapacity *= 2;
    }

    wordStyles.reserve(newCapacity);
    wordContinues.reserve(newCapacity);
    wordNoSpaceBefore.reserve(newCapacity);
    wordFocusBoundary.reserve(newCapacity);
    if (collectTouchLinks) wordLinkIds.reserve(newCapacity);
    wordVisibleOffsetDeltas.reserve(newCapacity);
  };

  if (auto breakOffsets = CjkBreaks::characterBreakByteOffsets(word); !breakOffsets.empty()) {
    // CJK-heavy paragraphs can push hundreds of tiny tokens quickly when CSS toggles
    // inline styles. Reserve once up front to avoid repeated vector growth reallocations.
    ensureTokenCapacity(breakOffsets.size() + 1);
    bool firstToken = true;
    size_t tokenStart = 0;
    uint32_t tokenVisibleOffset = visibleTextOffset;
    for (const size_t breakOffset : breakOffsets) {
      if (breakOffset <= tokenStart || breakOffset > word.size()) continue;
      const std::string_view token(word.data() + tokenStart, breakOffset - tokenStart);
      pushToken(token, firstToken ? effectiveAttachToPrevious : false, firstToken ? effectiveNoSpaceBefore : true,
                /*focusBoundary=*/0, tokenVisibleOffset);
      tokenVisibleOffset += countCodepoints(token);
      firstToken = false;
      tokenStart = breakOffset;
    }
    if (tokenStart < word.size()) {
      pushToken(std::string_view(word).substr(tokenStart), firstToken ? effectiveAttachToPrevious : false,
                firstToken ? effectiveNoSpaceBefore : true, /*focusBoundary=*/0, tokenVisibleOffset);
    }
    if (wordStartsRtl) {
      hasRtlWord = true;
    }
    return;
  }

  if (containsCjkBreakableCodepoint(word)) {
    pushToken(word, effectiveAttachToPrevious, effectiveNoSpaceBefore, /*focusBoundary=*/0, visibleTextOffset);
    if (wordStartsRtl) {
      hasRtlWord = true;
    }
    return;
  }

  // Already-bold text should stay fully bold; focus splitting would make its suffix regular later.
  if (!this->focusReadingEnabled || (baseStyle & EpdFontFamily::BOLD) != 0) {
    pushToken(word, effectiveAttachToPrevious, effectiveNoSpaceBefore, /*focusBoundary=*/0, visibleTextOffset);
    if (wordStartsRtl) {
      hasRtlWord = true;
    }
    return;
  }

  // --- FOCUS READING LOGIC BELOW ---

  // Worst case: a segment boundary on each byte (highly punctuated UTF-8 text).
  ensureTokenCapacity(word.length());

  // Lambda helper to process and push individual sub-segments of the string
  // Use std::string_view to avoid heap allocations when slicing
  auto processSegment = [&](std::string_view segment, bool isWord, bool attach, bool noSpaceBefore) {
    const unsigned char* wordBegin = reinterpret_cast<const unsigned char*>(word.data());
    const unsigned char* segmentBegin = reinterpret_cast<const unsigned char*>(segment.data());
    uint32_t segmentOffset = visibleTextOffset;
    const unsigned char* offsetPtr = wordBegin;
    while (offsetPtr < segmentBegin) {
      utf8NextCodepoint(&offsetPtr);
      segmentOffset++;
    }
    if (!isWord) {
      // Punctuation and Numbers stay regular
      pushStyledToken(segment, baseStyle, attach, noSpaceBefore, /*focusBoundary=*/0, segmentOffset, false);
    } else {
      size_t charCount = 0;
      const unsigned char* countPtr = reinterpret_cast<const unsigned char*>(segment.data());
      const unsigned char* countEnd = countPtr + segment.length();

      while (countPtr < countEnd) {
        utf8NextCodepoint(&countPtr);
        charCount++;
      }

      // Target 45% for 1-bold at 4 chars and 3-bold at 7 chars with floor truncation
      constexpr size_t FOCUS_READING_PERCENT = 45;
      size_t targetBoldChars = (charCount * FOCUS_READING_PERCENT) / 100;
      targetBoldChars = std::clamp<size_t>(targetBoldChars, 1, 9);

      if (targetBoldChars >= charCount) {
        // Whole segment is bold - no suffix split needed
        pushStyledToken(segment, static_cast<EpdFontFamily::Style>(baseStyle | EpdFontFamily::BOLD), attach,
                        noSpaceBefore, /*focusBoundary=*/0, segmentOffset, false);
      } else {
        countPtr = reinterpret_cast<const unsigned char*>(segment.data());
        for (size_t i = 0; i < targetBoldChars; ++i) {
          utf8NextCodepoint(&countPtr);
        }
        size_t splitByteOffset = countPtr - reinterpret_cast<const unsigned char*>(segment.data());

        // One token carrying the emphasis as a byte boundary, so the word stays whole for the
        // hyphenator and the line breaker. The renderer applies BOLD to bytes [0, splitByteOffset).
        pushStyledToken(segment, baseStyle, attach, noSpaceBefore,
                        static_cast<uint8_t>(std::min<size_t>(splitByteOffset, 255)), segmentOffset, false);
      }
    }
  };

  // Tokenize the string by alternating states (Word vs. Non-Word)
  const unsigned char* ptr = reinterpret_cast<const unsigned char*>(word.c_str());
  const unsigned char* end = ptr + word.length();

  const unsigned char* segmentStart = ptr;
  uint32_t firstCp = utf8NextCodepoint(&ptr);  // Consume the first char to determine initial state
  bool inWordSegment = isWordCharacter(firstCp);

  bool isFirstSegment = true;

  while (ptr < end) {
    const unsigned char* currentCpStart = ptr;
    uint32_t cp = utf8NextCodepoint(&ptr);
    bool isWordChar = isWordCharacter(cp);

    // Whenever the character type flips, slice off the segment we just completed and process it
    if (isWordChar != inWordSegment) {
      size_t segmentLen = currentCpStart - segmentStart;
      std::string_view segment(reinterpret_cast<const char*>(segmentStart), segmentLen);

      // Only the very first segment inherits the original attachToPrevious flag.
      // Every subsequent segment glues seamlessly to the prefix. After a visible explicit-hyphen
      // character, continues=true + noSpaceBefore=true records a breakable attachment: it may wrap,
      // but when it stays on the line it receives kerning only, never a space or justification.
      const bool breakAfterPrev =
          !isFirstSegment && !words.empty() && endsWithBreakableHyphen(wordStore.view(words.back()));
      processSegment(segment, inWordSegment, isFirstSegment ? effectiveAttachToPrevious : true,
                     isFirstSegment ? effectiveNoSpaceBefore : breakAfterPrev);

      // Setup for the next segment
      segmentStart = currentCpStart;
      inWordSegment = isWordChar;
      isFirstSegment = false;
    }
  }

  // Process the final remaining segment
  size_t segmentLen = end - segmentStart;
  std::string_view segment(reinterpret_cast<const char*>(segmentStart), segmentLen);
  const bool breakAfterPrev =
      !isFirstSegment && !words.empty() && endsWithBreakableHyphen(wordStore.view(words.back()));
  processSegment(segment, inWordSegment, isFirstSegment ? effectiveAttachToPrevious : true,
                 isFirstSegment ? effectiveNoSpaceBefore : breakAfterPrev);
  if (wordStartsRtl) {
    hasRtlWord = true;
  }
}

uint8_t ParsedText::addLinkTarget(const char* href) {
  if (!collectTouchLinks || !href || href[0] == '\0' || strnlen(href, FOOTNOTE_HREF_LEN) >= FOOTNOTE_HREF_LEN ||
      linkTargets.size() >= UINT8_MAX) {
    return 0;
  }
  linkTargets.emplace_back(href);
  return static_cast<uint8_t>(linkTargets.size());
}

bool ParsedText::linkTargetMatches(const uint8_t linkId, const char* href) const {
  return linkId > 0 && linkId <= linkTargets.size() && href && linkTargets[linkId - 1] == href;
}

void ParsedText::setRubyForWordAt(size_t index, const std::string& ruby) {
  if (index >= words.size()) return;
  if (rubyTexts.size() <= index) {
    rubyTexts.resize(words.size());
  }
  rubyTexts[index] = ruby;
}

void ParsedText::setRubyGroupAt(size_t startIndex, size_t count, const std::string& ruby) {
  if (startIndex >= words.size()) return;
  if (rubyTexts.size() <= startIndex) {
    rubyTexts.resize(words.size());
  }
  rubyTexts[startIndex] = ruby;
  for (size_t i = 1; i < count; i++) {
    size_t idx = startIndex + i;
    if (idx >= words.size()) break;
    if (rubyTexts.size() <= idx) {
      rubyTexts.resize(words.size());
    }
    rubyTexts[idx] = "";
    wordStyles[idx] =
        static_cast<EpdFontFamily::Style>(static_cast<uint8_t>(wordStyles[idx]) | EpdFontFamily::RUBY_CONTINUE);
    wordContinues[idx] = true;       // Prevent page breaker from splitting the Group Ruby!
    wordNoSpaceBefore[idx] = false;  // Ensure allowsBreak returns false!
  }
}

void ParsedText::ensureRubyCapacity() {
  // No-op: rubyTexts is a std::deque (chunked growth, no capacity to pre-reserve
  // and no large contiguous reallocation to avoid). Kept for call-site stability.
}

int ParsedText::resolveFirstLineIndent(const bool isFirstLine, const GfxRenderer& renderer, const int fontId) const {
  if (!isFirstLine || !firstLinePending) {
    return 0;
  }
  // The reader-level first-line-indent control has three states:
  //  - Auto: keep the book's own CSS text-indent (or none when the book does
  //    not set one), the stock behaviour.
  //  - Indent: every paragraph gets the reader's own two-CJK-character /
  //    configured Western-space indent.
  //  - NoIndent: no first-line indent at all, overriding the book's CSS
  //    text-indent whether embedded styles are on or off.
  // Extra paragraph spacing never affects the indent, so turning it on no
  // longer wipes out a book's built-in first-line indent.
  if (firstLineIndent == FirstLineIndent::NoIndent) {
    return std::clamp<int>(firstLineIndentPx, 0, kMaxFirstLineIndentPx);
  }
  if (firstLineIndent == FirstLineIndent::Auto) {
    // Auto keeps the book's own indent, but only for naturally aligned blocks: a
    // centred heading is already positioned and must not be pushed right.
    if (!isNaturalAlign) return 0;
    const int base = blockStyle.textIndentDefined ? blockStyle.textIndent : 0;
    // A negative text-indent is a legitimate hanging indent (lists, footnote
    // markers) and the book compensates with margin-left; clamping it to zero
    // would silently re-indent those paragraphs.
    return std::clamp(base + static_cast<int>(firstLineIndentPx), -kMaxFirstLineIndentPx, kMaxFirstLineIndentPx);
  }
  const int spaceIndent =
      scaleSpace(renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR), wordSpacingPercent) * paragraphIndentSpaces;
  const bool hasCjkText = std::any_of(words.begin(), words.end(), [this](const auto& word) {
    return containsCjkBreakableCodepoint(wordStore.view(word));
  });
  int base = spaceIndent;
  if (hasCjkText) {
    const int cjkAdvance = renderer.getTextAdvanceX(fontId, "我", EpdFontFamily::REGULAR);
    if (cjkAdvance > 0) base = cjkAdvance * 2;
  }
  // The fine adjustment is applied last so it composes with all three modes
  // (Auto keeps the book's own indent but can still be nudged). Clamped to a
  // sane band: negative resolves to flush, and an absurdly large value would
  // starve the line breaker's first line.
  return std::clamp(base + static_cast<int>(firstLineIndentPx), 0, kMaxFirstLineIndentPx);
}
// Consumes data to minimize memory usage
bool ParsedText::layoutAndExtractLines(const GfxRenderer& renderer, const int fontId, const uint16_t viewportWidth,
                                       const std::function<bool(std::unique_ptr<TextBlock>, uint32_t, bool)>& processLine,
                                       const bool includeLastLine, const int8_t characterSpacing,
                                       const uint8_t wordSpacingPercent) {
  if (words.empty()) {
    return true;
  }
  // Stamped here rather than at construction: the parser replaces blockStyle as CSS resolves.
  blockStyle.characterSpacing = characterSpacing;
  this->wordSpacingPercent = wordSpacingPercent;

  // Per-paragraph RTL auto-detection: only when CSS/HTML didn't explicitly set direction.
  // Explicit dir="ltr" must be respected and not overridden by content heuristic.
  if (!blockStyle.directionDefined && hasRtlWord) {
    // Check the first few words for RTL letter codepoints (no heap allocation).
    const size_t wordsToScan = std::min(words.size(), RTL_PARAGRAPH_PROBE_WORDS);
    for (size_t i = 0; i < wordsToScan; ++i) {
      if (BidiUtils::startsWithRtl(wordStore.cstr(words[i]), BidiUtils::RTL_PARAGRAPH_PROBE_DEPTH)) {
        blockStyle.isRtl = true;
        break;
      }
    }
  }

  isNaturalAlign =
      blockStyle.alignment == CssTextAlign::Justify ||
      (blockStyle.isRtl ? blockStyle.alignment == CssTextAlign::Right : blockStyle.alignment == CssTextAlign::Left);

  // A drop cap only reserves space in horizontal, left-to-right text: there is no
  // column for the glyph in vertical writing, and no left edge to hang it from in RTL.
  dropCapActive = dropCapLines > 0 && dropCapWidth > 0 && !blockStyle.isRtl;

  // Ensure SD card font glyph metrics are loaded before measuring word widths.
  // For flash-based fonts isSdCardFont() returns false and this block is skipped
  // entirely — no heap allocation. For SD card fonts this reads glyph metadata
  // (advanceX only, no bitmaps) for all unique codepoints in this paragraph so
  // that calculateWordWidths() can measure text without on-demand SD I/O.
  if (renderer.isSdCardFont(fontId)) {
    // Style mask: only ask the SD font to load advances for styles actually
    // used in this paragraph. Style index is the low two bits (regular/bold/
    // italic/bold-italic); the underline bit is irrelevant to advance metrics.
    uint8_t styleMask = 0;
    for (auto s : wordStyles) {
      styleMask |= static_cast<uint8_t>(1u << (static_cast<uint8_t>(s) & 0x03));
    }
    if (styleMask == 0) styleMask = 0x01;  // defensive: regular only
    // Hand the arena chunks over as packed NUL-separated word runs. Two small
    // pointer tables (~8 B per live chunk) instead of per-word iteration.
    std::vector<const char*> segments;
    std::vector<size_t> segmentLens;
    segments.reserve(wordStore.chunkCount());
    segmentLens.reserve(wordStore.chunkCount());
    for (size_t i = 0; i < wordStore.chunkCount(); ++i) {
      const char* data = wordStore.chunkData(i);
      if (!data) continue;  // retired chunk
      segments.push_back(data);
      segmentLens.push_back(wordStore.chunkUsed(i));
    }
    renderer.ensureSdCardFontReady(fontId, segments.data(), segmentLens.data(), segments.size(), words.size() > 1,
                                   hyphenationEnabled, styleMask);
  }

  const int pageWidth = viewportWidth;
  auto wordWidths = calculateWordWidths(renderer, fontId);

  std::vector<size_t> hyphenatedLineBreaks;
  layout_mem::Buffer lineBreakWorkspace;
  size_t lineBreakCount = 0;
  if (hyphenationEnabled) {
    // Use greedy layout that can split words mid-loop when a hyphenated prefix fits.
    hyphenatedLineBreaks =
        computeHyphenatedLineBreaks(renderer, fontId, pageWidth, wordWidths, wordContinues, wordNoSpaceBefore);
    lineBreakCount = hyphenatedLineBreaks.size();
  } else {
    if (!computeLineBreaks(renderer, fontId, pageWidth, wordWidths, wordContinues, wordNoSpaceBefore,
                           lineBreakWorkspace, lineBreakCount)) {
      return false;
    }
  }
  const size_t lineCount = includeLastLine ? lineBreakCount : (lineBreakCount > 0 ? lineBreakCount - 1 : 0);

  const auto breakAt = [&](const size_t index) {
    return hyphenationEnabled ? hyphenatedLineBreaks[index]
                              : static_cast<LineBreakState*>(lineBreakWorkspace.get())[index].breakIndex;
  };

  for (size_t i = 0; i < lineCount; ++i) {
    // Read by the caller's processLine (orphan/widow control) before it decides
    // whether the line fits at the bottom of the current page.
    linesAfterCurrent = static_cast<int>(lineCount - 1 - i);
    if (!extractLine(i, breakAt(i), i > 0 ? breakAt(i - 1) : 0, lineBreakCount, pageWidth, wordWidths, wordContinues,
                     wordNoSpaceBefore, processLine, renderer, fontId,
                     includeLastLine && i + 1 == lineCount))
      return false;
  }
  linesAfterCurrent = -1;

  if (lineCount > 0) {
    firstLinePending = false;
  }

  // Remove consumed words so size() reflects only remaining words
  if (lineCount > 0) {
    const size_t consumed = breakAt(lineCount - 1);
    for (size_t i = 0; i < consumed; ++i) wordStore.release(words[i]);
    words.erase(words.begin(), words.begin() + consumed);
    wordStyles.erase(wordStyles.begin(), wordStyles.begin() + consumed);
    wordContinues.erase(wordContinues.begin(), wordContinues.begin() + consumed);
    wordNoSpaceBefore.erase(wordNoSpaceBefore.begin(), wordNoSpaceBefore.begin() + consumed);
    wordFocusBoundary.erase(wordFocusBoundary.begin(), wordFocusBoundary.begin() + consumed);
    if (collectTouchLinks) wordLinkIds.erase(wordLinkIds.begin(), wordLinkIds.begin() + consumed);
    if (!wordFontSlots.empty()) {
      const size_t slotConsumed = std::min(consumed, wordFontSlots.size());
      wordFontSlots.erase(wordFontSlots.begin(), wordFontSlots.begin() + slotConsumed);
    }
    eraseVisibleOffsetPrefix(consumed);
    if (!rubyTexts.empty()) {
      const size_t rtConsumed = std::min(consumed, rubyTexts.size());
      rubyTexts.erase(rubyTexts.begin(), rubyTexts.begin() + rtConsumed);
    }
  }
  return true;
}

// The first word of a line may have its ruby characters wider than the word (the base text). In that case, we need to
// move the base text to the right a bit so that ruby text doesn't overflow the left border, and it is still centered
// over the base text. This function calculates how much we need to move the base text to the right.
int ParsedText::calculateRubyExtraStartOffset(const size_t wordIdx, const size_t maxWordIdx,
                                              const GfxRenderer& renderer, const int fontId) const {
  if (rubyTexts.empty() || wordIdx >= rubyTexts.size() || rubyTexts[wordIdx].empty() ||
      (wordStyles[wordIdx] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    return 0;
  }

  size_t groupWordCount = 1;
  while (wordIdx + groupWordCount < maxWordIdx &&
         (wordStyles[wordIdx + groupWordCount] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    groupWordCount++;
  }
  int groupActualWidth = 0;
  for (size_t k = 0; k < groupWordCount; ++k) {
    groupActualWidth += measureWordWidth(renderer, fontIdAt(wordIdx + k, fontId), wordAt(wordIdx + k),
                                         wordStyles[wordIdx + k], blockStyle.characterSpacing, wordSpacingPercent);
  }
  const int rubyWidth =
      renderer.getTextAdvanceX(fontId, rubyTexts[wordIdx].c_str(), EpdFontFamily::SUP, blockStyle.characterSpacing);
  if (rubyWidth <= groupActualWidth) {
    return 0;
  }

  // The ruby extends past the first base character by 1 unit (1 / 2M of the difference).
  // At the start of a line there is no preceding character to absorb overhang, so this
  // 1 unit must be reserved as a visual indent so ruby does not overflow the left margin.
  return (rubyWidth - groupActualWidth) / (2 * static_cast<int>(groupWordCount));
}

// The last ruby group on a line may have its ruby characters wider than the group's base text.
// The right unit of overhang protrudes past the last base character. This function returns
// the amount of right-margin space that must be reserved so the ruby does not overflow the right
// border. It mirrors calculateRubyExtraStartOffset.
int ParsedText::calculateRubyExtraEndOffset(const size_t lineStartIdx, const size_t lineBreakIdx,
                                            const GfxRenderer& renderer, const int fontId) const {
  if (rubyTexts.empty() || lineBreakIdx == 0 || lineStartIdx >= lineBreakIdx) {
    return 0;
  }

  // Walk backwards from the last word to find the leader of the last ruby group on the line.
  size_t leaderIdx = lineBreakIdx - 1;
  while (leaderIdx > lineStartIdx && (wordStyles[leaderIdx] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    leaderIdx--;
  }

  // leaderIdx must be a ruby group leader (non-empty ruby, no RUBY_CONTINUE flag).
  if (leaderIdx >= rubyTexts.size() || rubyTexts[leaderIdx].empty() ||
      (wordStyles[leaderIdx] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    return 0;
  }

  // Measure the group.
  int groupActualWidth = 0;
  for (size_t k = leaderIdx; k < lineBreakIdx; ++k) {
    groupActualWidth += measureWordWidth(renderer, fontIdAt(k, fontId), wordAt(k), wordStyles[k],
                                         blockStyle.characterSpacing, wordSpacingPercent);
  }
  const int rubyWidth =
      renderer.getTextAdvanceX(fontId, rubyTexts[leaderIdx].c_str(), EpdFontFamily::SUP, blockStyle.characterSpacing);
  if (rubyWidth <= groupActualWidth) {
    return 0;
  }

  const int m = static_cast<int>(lineBreakIdx - leaderIdx);
  const int delta = rubyWidth - groupActualWidth;
  return delta - (delta * (2 * m - 1)) / (2 * m);
}

LayoutVec<uint16_t> ParsedText::calculateWordWidths(const GfxRenderer& renderer, const int fontId) {
  LayoutVec<uint16_t> wordWidths;
  wordWidths.reserve(words.size());

  for (size_t i = 0; i < words.size(); ++i) {
    wordWidths.push_back(measureFocusWordWidth(renderer, fontIdAt(i, fontId), wordAt(i), wordStyles[i],
                                               wordFocusBoundary[i], blockStyle.characterSpacing, wordSpacingPercent));
  }

  // Adjust widths for ruby groups to comply with JLReq standards
  if (!rubyTexts.empty()) {
    struct RubyGroupInfo {
      size_t start;
      size_t count;
      int baseWidth;
      int rubyWidth;
      int leftStickOut;
      int rightStickOut;
      int firstCharWidth;
      int lastCharWidth;
    };

    std::vector<RubyGroupInfo> groups;
    for (size_t i = 0; i < words.size(); ++i) {
      if (i < rubyTexts.size() && !rubyTexts[i].empty() && (wordStyles[i] & EpdFontFamily::RUBY_CONTINUE) == 0) {
        RubyGroupInfo g;
        g.start = i;
        g.baseWidth = wordWidths[i];
        g.count = 1;
        while (i + g.count < words.size() && (wordStyles[i + g.count] & EpdFontFamily::RUBY_CONTINUE) != 0) {
          g.baseWidth += wordWidths[i + g.count];
          g.count++;
        }
        g.rubyWidth =
            renderer.getTextAdvanceX(fontId, rubyTexts[i].c_str(), EpdFontFamily::SUP, blockStyle.characterSpacing);

        const int delta = g.rubyWidth - g.baseWidth;
        if (delta > 0) {
          const int totalUnits = 2 * static_cast<int>(g.count);
          g.leftStickOut = delta / totalUnits;
          g.rightStickOut = delta - (delta * (totalUnits - 1)) / totalUnits;
        } else {
          g.leftStickOut = 0;
          g.rightStickOut = 0;
        }

        std::string firstChar, lastChar;
        utf8AppendCodepoint(firstCodepoint(rubyTexts[i]), firstChar);
        utf8AppendCodepoint(lastCodepoint(rubyTexts[i]), lastChar);

        g.firstCharWidth =
            renderer.getTextAdvanceX(fontId, firstChar.c_str(), EpdFontFamily::SUP, blockStyle.characterSpacing);
        g.lastCharWidth =
            renderer.getTextAdvanceX(fontId, lastChar.c_str(), EpdFontFamily::SUP, blockStyle.characterSpacing);

        groups.push_back(g);
        i += g.count - 1;
      }
    }

    // Adjust widths based on adjacent characters and group-to-group spacing
    for (size_t gIdx = 0; gIdx < groups.size(); ++gIdx) {
      const auto& g = groups[gIdx];
      const size_t nextIdx = g.start + g.count;
      const int delta = g.rubyWidth - g.baseWidth;

      // 1. Spacing between base characters inside the group (if M >= 2 and ruby is wider)
      if (g.count >= 2 && delta > 0) {
        const int totalUnits = 2 * static_cast<int>(g.count);
        int prevCumulative = g.leftStickOut;
        for (size_t k = 0; k + 1 < g.count; ++k) {
          const int targetUnits = 1 + 2 * (static_cast<int>(k) + 1);
          const int nextCumulative = (delta * targetUnits) / totalUnits;
          wordWidths[g.start + k] += (nextCumulative - prevCumulative);
          prevCumulative = nextCumulative;
        }
      }

      const bool prevIsAdjacentRuby = (gIdx > 0 && groups[gIdx - 1].start + groups[gIdx - 1].count == g.start);
      const bool nextIsAdjacentRuby = (gIdx + 1 < groups.size() && groups[gIdx + 1].start == nextIdx);

      // 2. Preceding character (left overhang into regular text)
      if (g.start > 0 && !prevIsAdjacentRuby && g.leftStickOut > 0) {
        // Chromium would use something like `wordWidths[g.start - 1] / 2`, but when two text blocks
        // have ruby annotations twice as wide as their base text and are separated by a half-width
        // Latin letter, as in `<ruby>諺<rt>ことわざ</rt></ruby>L<ruby>諺<rt>ことわざ</rt></ruby>`, the
        // two ruby annotation blocks would touch, potentially causing readers to misread them.
        // Chromium has additional code to handle this case; rather than add that complexity, use
        // `wordWidths[g.start - 1] / 4`. A quarter of a kana's width in the base text is equivalent
        // to half a kana's width in the ruby annotation, which is why 4 is the divisor.
        const int maxLeftOverhang = std::min(g.firstCharWidth / 2, wordWidths[g.start - 1] / 4);
        if (g.leftStickOut > maxLeftOverhang) {
          wordWidths[g.start - 1] += (g.leftStickOut - maxLeftOverhang);
        }
      }

      // 3. Succeeding character (adjacent ruby collision or right overhang into regular text)
      if (nextIdx < words.size()) {
        if (nextIsAdjacentRuby) {
          const int collision = g.rightStickOut + groups[gIdx + 1].leftStickOut;
          if (collision > 0) {
            wordWidths[g.start + g.count - 1] += collision;
          }
        } else if (g.rightStickOut > 0) {
          const int maxRightOverhang = std::min(g.lastCharWidth / 2, wordWidths[nextIdx] / 4);
          if (g.rightStickOut > maxRightOverhang) {
            wordWidths[g.start + g.count - 1] += (g.rightStickOut - maxRightOverhang);
          }
        }
      }
    }
  }

  return wordWidths;
}

// Greedy line ends for the lines the enlarged first letter occupies. They are laid out
// against the reduced width here and the optimal breaker is then told about them, so a
// paragraph with a cap never needs the breaker's line-number state. No word is split:
// the design skips hyphenation on those lines.
ParsedText::DropCapBreaks ParsedText::computeDropCapLineBreaks(const GfxRenderer& renderer, const int fontId,
                                                               const int pageWidth,
                                                               const LayoutVec<uint16_t>& wordWidths,
                                                               const LayoutBoolVec& continuesVec,
                                                               const LayoutBoolVec& noSpaceBeforeVec) const {
  DropCapBreaks breaks;
  if (!dropCapActive) return breaks;
  const int firstLineIndent = resolveFirstLineIndent(true, renderer, fontId);
  size_t currentIndex = 0;
  for (uint8_t line = 0; line < dropCapLines && currentIndex < wordWidths.size(); ++line) {
    const int leftReserve =
        line == 0 ? std::max(firstLineIndent, static_cast<int>(dropCapWidth)) : static_cast<int>(dropCapWidth);
    const int lineLimit = pageWidth - leftReserve;
    const size_t lineStart = currentIndex;
    int lineWidth = calculateRubyExtraStartOffset(lineStart, wordWidths.size(), renderer, fontId);
    size_t lastFittingBreak = lineStart;
    while (currentIndex < wordWidths.size()) {
      const bool isFirstWord = currentIndex == lineStart;
      int spacing = 0;
      if (!isFirstWord && continuesVec[currentIndex]) {
        spacing =
            renderer.getKerning(fontIdAt(currentIndex - 1, fontId), lastCodepoint(wordAt(currentIndex - 1)),
                                firstCodepoint(wordAt(currentIndex)), wordStyles[currentIndex - 1],
                                blockStyle.characterSpacing);
      } else if (!isFirstWord && noSpaceBeforeVec[currentIndex]) {
        spacing = blockStyle.characterSpacing;
      } else if (!isFirstWord) {
        spacing = scaleSpace(
            renderer.getSpaceAdvance(fontIdAt(currentIndex - 1, fontId), lastCodepoint(wordAt(currentIndex - 1)),
                                     firstCodepoint(wordAt(currentIndex)), wordStyles[currentIndex - 1]),
            wordSpacingPercent);
      }
      const int hangingAllowance =
          LineBreakRules::hangableAllowance(lastCodepoint(wordAt(currentIndex)), wordWidths[currentIndex]);
      if (lineWidth + spacing + wordWidths[currentIndex] > lineLimit + hangingAllowance) break;
      lineWidth += spacing + wordWidths[currentIndex];
      ++currentIndex;
      if (lineWidth + calculateRubyExtraEndOffset(lineStart, currentIndex, renderer, fontId) <= lineLimit) {
        lastFittingBreak = currentIndex;
      }
    }
    if (lastFittingBreak > lineStart) currentIndex = lastFittingBreak;
    while (currentIndex > lineStart + 1 && currentIndex < wordWidths.size() &&
           !TokenBoundary::allowsBreak(continuesVec[currentIndex], noSpaceBeforeVec[currentIndex])) {
      --currentIndex;
    }
    // One word per line at minimum, or an oversized word would stall the loop.
    if (currentIndex == lineStart) currentIndex = lineStart + 1;
    breaks.push(currentIndex);
  }
  return breaks;
}

bool ParsedText::computeLineBreaks(const GfxRenderer& renderer, const int fontId, const int pageWidth,
                                   LayoutVec<uint16_t>& wordWidths, LayoutBoolVec& continuesVec,
                                   LayoutBoolVec& noSpaceBeforeVec, layout_mem::Buffer& workspace,
                                   size_t& lineBreakCount) {
  if (words.empty()) {
    lineBreakCount = 0;
    return true;
  }

  const int firstLineIndent = resolveFirstLineIndent(true, renderer, fontId);

  // Ensure any word that would overflow even as the first entry on a line is split using fallback hyphenation.
  // First word needs to fit in reduced width if there's an indent, or in the lane left of
  // the cap; the greedy cap breaker never splits, so this is the only guard against a
  // first word running under the glyph.
  const int firstLineWidth = pageWidth - (dropCapActive ? std::max(firstLineIndent, static_cast<int>(dropCapWidth))
                                                        : firstLineIndent);
  for (size_t i = 0; i < wordWidths.size(); ++i) {
    const int effectiveWidth = i == 0 ? firstLineWidth : pageWidth;
    while (wordWidths[i] > effectiveWidth) {
      if (!hyphenateWordAtIndex(i, effectiveWidth, renderer, fontId, wordWidths, /*allowFallbackBreaks=*/true)) {
        break;
      }
    }
  }

  const size_t totalWordCount = words.size();

  // One fallible allocation holds both the DP cost and chosen break for every
  // word. Each entry takes 8 bytes on ESP32; the count can grow when splitting
  // overwide words or retaining an intact Ruby group. The block comes from
  // layout_mem (PSRAM first on PSRAM targets), so a whole-paragraph DP does not
  // take the internal pool the radio and image decode need.
  workspace = layout_mem::Buffer(totalWordCount * sizeof(LineBreakState));
  LineBreakState* const ws = static_cast<LineBreakState*>(workspace.get());
  if (ws == nullptr) {
    LOG_ERR("PTX", "OOM: line-break workspace (%u words, %u bytes, free=%u, maxAlloc=%u)",
            static_cast<unsigned>(totalWordCount), static_cast<unsigned>(totalWordCount * sizeof(LineBreakState)),
            static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getMaxAllocHeap()));
    lineBreakCount = 0;
    return false;
  }

  // Base Case
  ws[totalWordCount - 1].cost = 0;
  ws[totalWordCount - 1].breakIndex = totalWordCount - 1;

  for (int i = totalWordCount - 2; i >= 0; --i) {
    int currlen = 0;
    ws[i].cost = MAX_COST;

    // First line has reduced width due to text-indent
    const int effectivePageWidth = i == 0 ? pageWidth - firstLineIndent : pageWidth;

    for (size_t j = i; j < totalWordCount; ++j) {
      // Add space before word j, unless it's the first word on the line or a continuation
      int gap = 0;
      if (j > static_cast<size_t>(i) && continuesVec[j]) {
        // Attached and breakable-attached boundaries both use kerning when kept on one line.
        gap = renderer.getKerning(fontIdAt(j - 1, fontId), lastCodepoint(wordAt(j - 1)), firstCodepoint(wordAt(j)),
                                  wordStyles[j - 1], blockStyle.characterSpacing);
      } else if (j > static_cast<size_t>(i) && noSpaceBeforeVec[j]) {
        gap = blockStyle.characterSpacing;
      } else if (j > static_cast<size_t>(i)) {
        gap = scaleSpace(renderer.getSpaceAdvance(fontIdAt(j - 1, fontId), lastCodepoint(wordAt(j - 1)),
                                                  firstCodepoint(wordAt(j)), wordStyles[j - 1]),
                         wordSpacingPercent);
      }

      // Calculate extraStartOffset for the first word on the line (i) (protect left margin)
      const int extraStartOffset = (j == i) ? calculateRubyExtraStartOffset(i, totalWordCount, renderer, fontId) : 0;

      currlen += wordWidths[j] + gap + (j == i ? extraStartOffset : 0);

      // Kinsoku hanging: a trailing sentence mark may overhang the right margin
      // by half an em instead of being pushed to the next line. The glyph still
      // draws at its normal position, so the overflow lands in the page margin.
      const int hangingAllowance = LineBreakRules::hangableAllowance(lastCodepoint(wordAt(j)), wordWidths[j]);
      if (currlen > effectivePageWidth + hangingAllowance) {
        break;
      }

      // A normal continuation is unbreakable. continues=true + noSpaceBefore=true is the compact
      // breakable-attachment state used after explicit hyphen characters.
      if (j + 1 < totalWordCount && !TokenBoundary::allowsBreak(continuesVec[j + 1], noSpaceBeforeVec[j + 1])) {
        continue;
      }

      // Kinsoku prohibitions: never break before a closing mark, never break
      // after an opening mark. `j == i` stays allowed so a paragraph that
      // starts with such a mark still gets a line instead of falling through to
      // the oversized-word fallback below.
      if (j + 1 < totalWordCount && j > static_cast<size_t>(i) &&
          (LineBreakRules::isLineStartForbidden(firstCodepoint(wordAt(j + 1))) ||
           LineBreakRules::isLineEndForbidden(lastCodepoint(wordAt(j))))) {
        continue;
      }

      const int extraEndOffset = calculateRubyExtraEndOffset(i, j + 1, renderer, fontId);

      if (currlen + extraEndOffset > effectivePageWidth) {
        continue;  // Cannot split here as it would overflow the right margin
      }

      int cost;
      if (j == totalWordCount - 1) {
        cost = 0;  // Last line
      } else {
        const int remainingSpace = effectivePageWidth - currlen;
        // Use long long for the square to prevent overflow
        const long long cost_ll = static_cast<long long>(remainingSpace) * remainingSpace + ws[j + 1].cost;

        if (cost_ll > MAX_COST) {
          cost = MAX_COST;
        } else {
          cost = static_cast<int>(cost_ll);
        }
      }

      // Favor longer lines when line-breaking costs are equal, to avoid unnecessary short lines in Chinese and Japanese
      // text.
      if (cost <= ws[i].cost) {
        ws[i].cost = cost;
        ws[i].breakIndex = j;
      }
    }

    // Handle oversized word: if no valid configuration found, force single-word line
    // This prevents cascade failure where one oversized word breaks all preceding words
    if (ws[i].cost == MAX_COST) {
      ws[i].breakIndex = i;
      // Inherit cost from next word to allow subsequent words to find valid configurations
      if (i + 1 < static_cast<int>(totalWordCount)) {
        ws[i].cost = ws[i + 1].cost;
      } else {
        ws[i].cost = 0;
      }
    }
  }

  // Compact chosen breaks into the front of the same workspace.
  lineBreakCount = 0;
  size_t currentWordIndex = 0;

  // The capped lines were broken against their reduced width already; overriding just
  // their entries leaves the optimal breaks of everything after them intact, because a
  // workspace entry only describes the words from that index onwards.
  if (dropCapActive) {
    size_t start = 0;
    for (const size_t end :
         computeDropCapLineBreaks(renderer, fontId, pageWidth, wordWidths, continuesVec, noSpaceBeforeVec)) {
      if (start >= totalWordCount || end <= start || end > totalWordCount) break;
      ws[start].breakIndex = end - 1;
      start = end;
    }
  }

  while (currentWordIndex < totalWordCount) {
    size_t nextBreakIndex = ws[currentWordIndex].breakIndex + 1;

    // Safety check: prevent infinite loop if nextBreakIndex doesn't advance
    if (nextBreakIndex <= currentWordIndex) {
      // Force advance by at least one word to avoid infinite loop
      nextBreakIndex = currentWordIndex + 1;
    }

    ws[lineBreakCount++].breakIndex = nextBreakIndex;
    currentWordIndex = nextBreakIndex;
  }

  return true;
}

// Builds break indices while opportunistically splitting the word that would overflow the current line.
std::vector<size_t> ParsedText::computeHyphenatedLineBreaks(const GfxRenderer& renderer, const int fontId,
                                                            const int pageWidth, LayoutVec<uint16_t>& wordWidths,
                                                            LayoutBoolVec& continuesVec,
                                                            LayoutBoolVec& noSpaceBeforeVec) {
  const int firstLineIndent = resolveFirstLineIndent(true, renderer, fontId);

  std::vector<size_t> lineBreakIndices;
  size_t currentIndex = 0;
  bool isFirstLine = true;

  // The capped lines are broken first, against their reduced width and without word
  // splitting; the greedy splitter carries on from where they ended.
  for (const size_t end : computeDropCapLineBreaks(renderer, fontId, pageWidth, wordWidths, continuesVec,
                                                   noSpaceBeforeVec)) {
    lineBreakIndices.push_back(end);
    currentIndex = end;
    isFirstLine = false;
  }

  while (currentIndex < wordWidths.size()) {
    const size_t lineStart = currentIndex;
    // Reserve the right-hand half of a ruby group that is wider than its base on
    // the line's first word: nothing precedes it to absorb that overhang. Mirrors
    // computeLineBreaks(), which folds the same offset into its running width.
    int lineWidth = calculateRubyExtraStartOffset(lineStart, wordWidths.size(), renderer, fontId);
    // Last word index that both fits and leaves room for the ruby overhang to its
    // right. The greedy loop below may accept a word it has to give back, so the
    // line ends here when that happens.
    size_t lastFittingBreak = lineStart;

    // First line has reduced width due to text-indent
    const int effectivePageWidth = isFirstLine ? pageWidth - firstLineIndent : pageWidth;

    // Consume as many words as possible for current line, splitting when prefixes fit
    while (currentIndex < wordWidths.size()) {
      const bool isFirstWord = currentIndex == lineStart;
      int spacing = 0;
      if (!isFirstWord && continuesVec[currentIndex]) {
        // Attached and breakable-attached boundaries both use kerning when kept on one line.
        spacing = renderer.getKerning(fontIdAt(currentIndex - 1, fontId), lastCodepoint(wordAt(currentIndex - 1)),
                                      firstCodepoint(wordAt(currentIndex)), wordStyles[currentIndex - 1],
                                      blockStyle.characterSpacing);
      } else if (!isFirstWord && noSpaceBeforeVec[currentIndex]) {
        spacing = blockStyle.characterSpacing;
      } else if (!isFirstWord) {
        spacing = scaleSpace(
            renderer.getSpaceAdvance(fontIdAt(currentIndex - 1, fontId), lastCodepoint(wordAt(currentIndex - 1)),
                                     firstCodepoint(wordAt(currentIndex)), wordStyles[currentIndex - 1]),
            wordSpacingPercent);
      }
      const int candidateWidth = spacing + wordWidths[currentIndex];

      // Kinsoku hanging, as in computeLineBreaks(): a closing sentence mark may
      // overhang the right margin by half its advance instead of spilling onto
      // the next line. The glyph still draws where it normally would, so the
      // overhang lands in the page margin.
      const int hangingAllowance =
          LineBreakRules::hangableAllowance(lastCodepoint(wordAt(currentIndex)), wordWidths[currentIndex]);

      // Word fits on current line
      if (lineWidth + candidateWidth <= effectivePageWidth + hangingAllowance) {
        lineWidth += candidateWidth;
        ++currentIndex;
        // Ruby on the group that would end the line protrudes to the right; only
        // treat this as a legal line end when it still fits once that is reserved
        // and the boundary allows a break.
        const int extraEndOffset = calculateRubyExtraEndOffset(lineStart, currentIndex, renderer, fontId);
        if (lineWidth + extraEndOffset <= effectivePageWidth &&
            (currentIndex == wordWidths.size() ||
             TokenBoundary::allowsBreak(continuesVec[currentIndex], noSpaceBeforeVec[currentIndex]))) {
          lastFittingBreak = currentIndex;
        }
        continue;
      }

      // Word would overflow — try to split based on hyphenation points
      const int availableWidth = effectivePageWidth - lineWidth - spacing;
      const bool allowFallbackBreaks = isFirstWord;  // Only for first word on line

      if (availableWidth > 0 &&
          hyphenateWordAtIndex(currentIndex, availableWidth, renderer, fontId, wordWidths, allowFallbackBreaks)) {
        // Prefix now fits; append it to this line and move to next line
        ++currentIndex;
        lastFittingBreak = currentIndex;
        break;
      }

      // Could not split: force at least one word per line to avoid infinite loop
      if (currentIndex == lineStart) {
        ++currentIndex;
      }
      break;
    }

    // Fall back to the last word whose ruby overhang still fitted, so a line
    // never ends with ruby poking past the margin.
    if (lastFittingBreak > lineStart) currentIndex = lastFittingBreak;

    // Don't break before a continuation word (e.g., orphaned "?" after "question").
    // Backtrack to the start of the continuation group so the whole group moves to the next line.
    while (currentIndex > lineStart + 1 && currentIndex < wordWidths.size() &&
           !TokenBoundary::allowsBreak(continuesVec[currentIndex], noSpaceBeforeVec[currentIndex])) {
      --currentIndex;
    }

    lineBreakIndices.push_back(currentIndex);
    isFirstLine = false;
  }

  return lineBreakIndices;
}

// Splits words[wordIndex] into prefix (adding a hyphen only when needed) and remainder when a legal breakpoint fits the
// available width.
bool ParsedText::hyphenateWordAtIndex(const size_t wordIndex, const int availableWidth, const GfxRenderer& renderer,
                                      const int fontId, LayoutVec<uint16_t>& wordWidths,
                                      const bool allowFallbackBreaks) {
  // Guard against invalid indices or zero available width before attempting to split.
  if (availableWidth <= 0 || wordIndex >= words.size()) {
    return false;
  }

  // Stable copy: Hyphenator and the prefix measurements below want std::string
  // semantics. Bounded by one word.
  const std::string word{wordAt(wordIndex)};  // brace-init: `word(` is an Arduino macro
  const auto style = wordStyles[wordIndex];
  const int wordFontId = fontIdAt(wordIndex, fontId);
  const uint8_t fontSlot = wordIndex < wordFontSlots.size() ? wordFontSlots[wordIndex] : 0;

  const uint8_t focusBoundary = wordFocusBoundary[wordIndex];

  size_t chosenOffset = 0;
  int chosenWidth = -1;
  bool chosenNeedsHyphen = true;

  const auto chooseWidestFittingBreak = [&](const bool includeFallback) {
    auto breaks = hangulLineEndBreaks(word);
    const auto hyphenBreaks = Hyphenator::breakOffsets(word, includeFallback);
    breaks.insert(breaks.end(), hyphenBreaks.begin(), hyphenBreaks.end());
    for (const auto& info : breaks) {
      const size_t offset = info.byteOffset;
      if (offset == 0 || offset >= word.size()) continue;

      const bool needsHyphen = info.requiresInsertedHyphen;
      const int prefixWidth = measureFocusWordWidth(renderer, wordFontId, word.substr(0, offset), style,
                                                    focusBoundaryBefore(focusBoundary, offset),
                                                    blockStyle.characterSpacing, wordSpacingPercent, needsHyphen);
      if (prefixWidth > availableWidth || prefixWidth <= chosenWidth) {
        continue;  // Skip if too wide or not an improvement
      }

      chosenWidth = prefixWidth;
      chosenOffset = offset;
      chosenNeedsHyphen = needsHyphen;
    }
  };

  chooseWidestFittingBreak(/*includeFallback=*/false);
  if (chosenWidth < 0 && allowFallbackBreaks) {
    chooseWidestFittingBreak(/*includeFallback=*/true);
  }

  if (chosenWidth < 0) {
    // No hyphenation point produced a prefix that fits in the remaining space.
    return false;
  }

  uint32_t remainderOffset = visibleOffsetAt(wordIndex);
  const unsigned char* offsetPtr = reinterpret_cast<const unsigned char*>(word.data());
  const unsigned char* splitPtr = offsetPtr + chosenOffset;
  while (offsetPtr < splitPtr) {
    utf8NextCodepoint(&offsetPtr);
    remainderOffset++;
  }

  // Split the word at the selected breakpoint. The prefix is materialized as a
  // fresh arena entry (with its visible hyphen, so it stays NUL-terminated);
  // the remainder aliases the original word's tail bytes and inherits the
  // original entry's release obligation via WordStore::suffix().
  // Stack buffer, not std::string: this runs mid-pagination, exactly when the
  // heap is under section-build pressure. The parser caps words at
  // MAX_WORD_SIZE (200) bytes; anything larger skips the split rather than
  // overflow (the word then breaks whole, as when no breakpoint fits).
  char prefixBuf[208];
  if (chosenOffset + 1 > sizeof(prefixBuf)) {
    return false;
  }
  memcpy(prefixBuf, word.data(), chosenOffset);
  size_t prefixLen = chosenOffset;
  if (chosenNeedsHyphen) {
    prefixBuf[prefixLen++] = '-';
  }
  WordStore::StoredWord prefixStored;
  if (!wordStore.append(prefixBuf, prefixLen, prefixStored)) {
    // OOM: skip the split; the word stays whole and the line breaks without it.
    return false;
  }
  const WordStore::StoredWord remainderStored = WordStore::suffix(words[wordIndex], chosenOffset);
  words[wordIndex] = prefixStored;

  // Insert the remainder word (with matching style and continuation flag) directly after the prefix.
  words.insert(words.begin() + wordIndex + 1, remainderStored);
  wordStyles.insert(wordStyles.begin() + wordIndex + 1, style);
  insertVisibleOffset(wordIndex + 1, remainderOffset);
  // Emphasis follows the text across the split, so a break at or after the boundary leaves the
  // remainder fully regular.
  wordFocusBoundary.insert(wordFocusBoundary.begin() + wordIndex + 1, focusBoundaryAfter(focusBoundary, chosenOffset));
  insertWordFontSlot(wordIndex + 1, fontSlot);
  if (collectTouchLinks) wordLinkIds.insert(wordLinkIds.begin() + wordIndex + 1, wordLinkIds[wordIndex]);
  wordFocusBoundary[wordIndex] = focusBoundaryBefore(focusBoundary, chosenOffset);
  // Invariant: a boundary is always strictly inside its token, so an all-bold part carries BOLD in
  // its style with boundary 0 and nothing downstream special-cases boundary == size.
  // An inserted '-' counts as covered: measureFocusWordWidth() measured the
  // hyphen bold whenever the boundary spans the whole text before it, so the
  // rendered styling must match or justified spacing drifts by the bold/
  // regular hyphen advance delta.
  if (wordFocusBoundary[wordIndex] + (chosenNeedsHyphen ? 1u : 0u) >= words[wordIndex].len) {
    wordStyles[wordIndex] = static_cast<EpdFontFamily::Style>(wordStyles[wordIndex] | EpdFontFamily::BOLD);
    wordFocusBoundary[wordIndex] = 0;
  }
  if (wordIndex + 1 <= rubyTexts.size()) {
    rubyTexts.insert(rubyTexts.begin() + wordIndex + 1, "");
  }

  // Continuation flag handling after splitting a word into prefix + remainder.
  //
  // The prefix keeps the original word's continuation flag so that no-break-space groups
  // stay linked. The remainder always gets continues=false because it starts on the next
  // line and is not attached to the prefix.
  //
  // Example: "200&#xA0;Quadratkilometer" produces tokens:
  //   [0] "200"               continues=false
  //   [1] " "                 continues=true
  //   [2] "Quadratkilometer"  continues=true   <-- the word being split
  //
  // After splitting "Quadratkilometer" at "Quadrat-" / "kilometer":
  //   [0] "200"         continues=false
  //   [1] " "           continues=true
  //   [2] "Quadrat-"    continues=true   (KEPT — still attached to the no-break group)
  //   [3] "kilometer"   continues=false  (NEW — starts fresh on the next line)
  //
  // This lets the backtracking loop keep the entire prefix group ("200 Quadrat-") on one
  // line, while "kilometer" moves to the next line.
  // wordContinues[wordIndex] is intentionally left unchanged — the prefix keeps its original attachment.
  wordContinues.insert(wordContinues.begin() + wordIndex + 1, false);
  wordNoSpaceBefore.insert(wordNoSpaceBefore.begin() + wordIndex + 1, false);

  // Update cached widths to reflect the new prefix/remainder pairing.
  wordWidths[wordIndex] = static_cast<uint16_t>(chosenWidth);
  const uint16_t remainderWidth =
      measureFocusWordWidth(renderer, wordFontId, wordStore.view(remainderStored), style,
                            wordFocusBoundary[wordIndex + 1], blockStyle.characterSpacing, wordSpacingPercent);
  wordWidths.insert(wordWidths.begin() + wordIndex + 1, remainderWidth);
  return true;
}

bool ParsedText::extractLine(const size_t lineIndex, const size_t lineBreak, size_t lastBreakAt,
                             const size_t lineCount, const int pageWidth, const LayoutVec<uint16_t>& wordWidths,
                             const LayoutBoolVec& continuesVec, const LayoutBoolVec& noSpaceBeforeVec,
                             const std::function<bool(std::unique_ptr<TextBlock>, uint32_t, bool)>& processLine,
                             const GfxRenderer& renderer, const int fontId, const bool paragraphFinal) {
  // A no-break space (or any carried attached space) at the head of a wrapped line is an
  // artifact of the break, not content: dropping it keeps the next line flush with the
  // margin instead of indenting it by one space. Only a wrapped line is adjusted; the first
  // line of a paragraph keeps its explicit leading spaces and its first-line indent.
  if (lineIndex > 0) {
    while (lastBreakAt + 1 < lineBreak && continuesVec[lastBreakAt] && wordAt(lastBreakAt) == " ") {
      ++lastBreakAt;
    }
  }
  const size_t lineWordCount = lineBreak - lastBreakAt;
  const uint32_t lineVisibleOffset = visibleOffsetAt(lastBreakAt);

  const int firstLineIndent = resolveFirstLineIndent(lineIndex == 0, renderer, fontId);
  // Lines inside the cap's span start after the glyph; the first-line indent shares that
  // left edge rather than stacking on it.
  const int capIndent = (dropCapActive && lineIndex < dropCapLines) ? static_cast<int>(dropCapWidth) : 0;
  const int leftReserve = std::max(firstLineIndent, capIndent);

  std::vector<std::string> lineRubyTexts(lineWordCount);
  if (!rubyTexts.empty() && lastBreakAt < rubyTexts.size()) {
    const size_t copyCount = std::min(lineBreak, rubyTexts.size()) - lastBreakAt;
    std::copy(rubyTexts.begin() + lastBreakAt, rubyTexts.begin() + lastBreakAt + copyCount, lineRubyTexts.begin());
  }

  const int extraStartOffset = calculateRubyExtraStartOffset(lastBreakAt, lineBreak, renderer, fontId);
  const int extraEndOffset = calculateRubyExtraEndOffset(lastBreakAt, lineBreak, renderer, fontId);

  std::vector<std::string> lineWords;
  lineWords.reserve(lineWordCount);
  std::vector<EpdFontFamily::Style> lineWordStyles;
  lineWordStyles.reserve(lineWordCount);

  for (size_t i = 0; i < lineWordCount; ++i) {
    // Copy out of the arena: TextBlock construction and bidi reorder below
    // want owning strings. Bounded by one line; the arena bytes are released
    // by the consumed-prefix pass in layoutAndExtractLines.
    std::string word{wordAt(lastBreakAt + i)};  // brace-init: `word(` is an Arduino macro
    if (containsSoftHyphen(word)) {
      stripSoftHyphensInPlace(word);
    }
    lineWords.push_back(std::move(word));
    lineWordStyles.push_back(wordStyles[lastBreakAt + i]);
  }

  // Calculate total word width for this line, count actual word gaps,
  // and accumulate total natural gap widths (including space kerning adjustments).
  int lineWordWidthSum = 0;
  size_t actualGapCount = 0;
  int totalNaturalGaps = 0;

  for (size_t wordIdx = 0; wordIdx < lineWordCount; wordIdx++) {
    lineWordWidthSum += wordWidths[lastBreakAt + wordIdx];
    if (wordIdx == 0) continue;
    const size_t boundaryIdx = lastBreakAt + wordIdx;
    // A literal space token only stretches when the word after it continues the attachment;
    // a trailing space or a no-break space that ends a run is not a justifyable gap.
    const bool isStretchableSpace =
        lineWords[wordIdx] == " " && wordIdx + 1 < lineWordCount && continuesVec[boundaryIdx + 1];
    if (TokenBoundary::isJustifiableGap(continuesVec[boundaryIdx], isStretchableSpace)) {
      actualGapCount++;
    }
    if (continuesVec[boundaryIdx]) {
      totalNaturalGaps +=
          renderer.getKerning(fontIdAt(boundaryIdx - 1, fontId), lastCodepoint(lineWords[wordIdx - 1]),
                              firstCodepoint(lineWords[wordIdx]), lineWordStyles[wordIdx - 1],
                              blockStyle.characterSpacing);
    } else if (noSpaceBeforeVec[boundaryIdx]) {
      totalNaturalGaps += blockStyle.characterSpacing;
    } else {
      totalNaturalGaps += scaleSpace(renderer.getSpaceAdvance(fontIdAt(boundaryIdx - 1, fontId),
                                                              lastCodepoint(lineWords[wordIdx - 1]),
                                                              firstCodepoint(lineWords[wordIdx]),
                                                              lineWordStyles[wordIdx - 1]),
                                     wordSpacingPercent);
    }
  }

  // Calculate spacing (account for indent reducing effective page width on first line)
  const int effectivePageWidth = pageWidth - leftReserve;
  const bool isLastLine = lineIndex == lineCount - 1;

  // For RTL, implicit/default Left alignment becomes Right alignment.
  // Explicit text-align:left must remain left for CSS correctness.
  const CssTextAlign effectiveAlignment =
      (blockStyle.isRtl && !blockStyle.textAlignDefined && blockStyle.alignment == CssTextAlign::Left)
          ? CssTextAlign::Right
          : blockStyle.alignment;

  // For justified text, compute per-gap extra to distribute remaining space evenly.
  // extraEndOffset reserves space for any ruby group at the right edge of the line.
  const int spareSpace = effectivePageWidth - extraStartOffset - extraEndOffset - lineWordWidthSum - totalNaturalGaps;
  const int justifyExtra = (effectiveAlignment == CssTextAlign::Justify && !isLastLine)
                               ? computeJustifyExtra(spareSpace, actualGapCount)
                               : 0;

  // BiDi processing: reorder words with UAX#9 in full-line context.
  visualOrderScratch.clear();
  visualOrderScratch.reserve(lineWordCount);
  // Skip expensive visual-order resolution for pure LTR paragraphs that have no RTL words.
  const bool shouldResolveVisualOrder = blockStyle.isRtl || hasRtlWord;
  const bool willReorder =
      shouldResolveVisualOrder && BidiUtils::computeVisualWordOrder(lineWords, blockStyle.isRtl, visualOrderScratch);

  std::vector<int16_t> lineXPos;
  lineXPos.reserve(lineWordCount);

  if (willReorder) {
    reorderedWordsScratch.clear();
    reorderedStylesScratch.clear();
    reorderedWidthsScratch.clear();
    reorderedContinuesScratch.clear();
    reorderedNoSpaceBeforeScratch.clear();
    reorderedFocusBoundaryScratch.clear();
    reorderedWordsScratch.reserve(visualOrderScratch.size());
    reorderedStylesScratch.reserve(visualOrderScratch.size());
    reorderedWidthsScratch.reserve(visualOrderScratch.size());
    reorderedContinuesScratch.reserve(visualOrderScratch.size());
    reorderedNoSpaceBeforeScratch.reserve(visualOrderScratch.size());
    reorderedFocusBoundaryScratch.reserve(visualOrderScratch.size());

    for (size_t i = 0; i < visualOrderScratch.size(); ++i) {
      const uint16_t src = visualOrderScratch[i];
      reorderedWordsScratch.push_back(std::move(lineWords[src]));
      reorderedStylesScratch.push_back(lineWordStyles[src]);
      reorderedWidthsScratch.push_back(wordWidths[lastBreakAt + src]);
      reorderedFocusBoundaryScratch.push_back(wordFocusBoundary[lastBreakAt + src]);

      // Continuation means "no break/gap between two adjacent logical tokens".
      // After visual reordering (common in RTL), an adjacent logical pair can appear
      // as either (prev -> curr) or (curr -> prev) in visual order; preserve both.
      bool continues = false;
      if (i > 0) {
        const size_t prevSrc = visualOrderScratch[i - 1];
        const size_t currSrc = src;
        const bool forwardAdjacent = currSrc == prevSrc + 1;
        const bool reverseAdjacent = prevSrc == currSrc + 1;

        if (forwardAdjacent && continuesVec[lastBreakAt + currSrc]) {
          continues = true;
        } else if (reverseAdjacent && continuesVec[lastBreakAt + prevSrc]) {
          continues = true;
        }
      }
      reorderedContinuesScratch.push_back(continues);
      reorderedNoSpaceBeforeScratch.push_back(!continues && noSpaceBeforeVec[lastBreakAt + src]);
    }

    int reorderedWordWidthSum = 0;
    size_t reorderedGapCount = 0;
    int reorderedNaturalGaps = 0;
    for (size_t wordIdx = 0; wordIdx < reorderedWidthsScratch.size(); wordIdx++) {
      reorderedWordWidthSum += reorderedWidthsScratch[wordIdx];
      if (wordIdx > 0 && reorderedNoSpaceBeforeScratch[wordIdx]) {
        // Unicode break opportunity with no inserted Latin-style space. It is still
        // a stretchable gap for justified CJK/Korean text.
        reorderedGapCount++;
        reorderedNaturalGaps += blockStyle.characterSpacing;
      } else if (wordIdx > 0 && !reorderedContinuesScratch[wordIdx]) {
        reorderedGapCount++;
        reorderedNaturalGaps +=
            scaleSpace(renderer.getSpaceAdvance(fontIdAt(lastBreakAt + visualOrderScratch[wordIdx - 1], fontId),
                                                lastCodepoint(reorderedWordsScratch[wordIdx - 1]),
                                                firstCodepoint(reorderedWordsScratch[wordIdx]),
                                                reorderedStylesScratch[wordIdx - 1]),
                       wordSpacingPercent);
      } else if (wordIdx > 0 && reorderedContinuesScratch[wordIdx]) {
        if (reorderedWordsScratch[wordIdx] == " " && wordIdx + 1 < reorderedWidthsScratch.size() &&
            reorderedContinuesScratch[wordIdx + 1]) {
          reorderedGapCount++;
        }
        reorderedNaturalGaps +=
            renderer.getKerning(fontIdAt(lastBreakAt + visualOrderScratch[wordIdx - 1], fontId),
                                lastCodepoint(reorderedWordsScratch[wordIdx - 1]),
                                firstCodepoint(reorderedWordsScratch[wordIdx]), reorderedStylesScratch[wordIdx - 1],
                                blockStyle.characterSpacing);
      }
    }

    const int reorderedSpare =
        effectivePageWidth - extraStartOffset - extraEndOffset - reorderedWordWidthSum - reorderedNaturalGaps;
    const int reorderedJustifyExtra = (effectiveAlignment == CssTextAlign::Justify && !isLastLine)
                                          ? computeJustifyExtra(reorderedSpare, reorderedGapCount)
                                          : 0;

    const int justifyContribution = (effectiveAlignment == CssTextAlign::Justify && !isLastLine)
                                        ? reorderedJustifyExtra * static_cast<int>(reorderedGapCount)
                                        : 0;
    const int contentWidth = reorderedWordWidthSum + reorderedNaturalGaps + justifyContribution;

    int xpos = 0;
    if (blockStyle.isRtl) {
      if (effectiveAlignment == CssTextAlign::Right || effectiveAlignment == CssTextAlign::Justify) {
        xpos = effectivePageWidth - contentWidth;
      } else if (effectiveAlignment == CssTextAlign::Center) {
        xpos = (effectivePageWidth - contentWidth) / 2;
      }
    } else {
      xpos = leftReserve;
      if (effectiveAlignment == CssTextAlign::Right) {
        xpos = effectivePageWidth - contentWidth;
      } else if (effectiveAlignment == CssTextAlign::Center) {
        xpos = (effectivePageWidth - contentWidth) / 2;
      }
    }

    for (size_t wordIdx = 0; wordIdx < reorderedWidthsScratch.size(); wordIdx++) {
      lineXPos.push_back(static_cast<int16_t>(xpos));
      xpos += reorderedWidthsScratch[wordIdx];

      const bool nextIsContinuation =
          wordIdx + 1 < reorderedWidthsScratch.size() && reorderedContinuesScratch[wordIdx + 1];
      if (nextIsContinuation) {
        int advance = renderer.getKerning(fontIdAt(lastBreakAt + visualOrderScratch[wordIdx], fontId),
                                          lastCodepoint(reorderedWordsScratch[wordIdx]),
                                          firstCodepoint(reorderedWordsScratch[wordIdx + 1]),
                                          reorderedStylesScratch[wordIdx], blockStyle.characterSpacing);
        // wordIdx > 0 mirrors the gap accounting above (which skips index 0): a leading
        // no-break space must not receive justifyExtra, or the line over-stretches by one
        // gap and the last word is pushed past the right margin (issue #2185).
        if (wordIdx > 0 && reorderedWordsScratch[wordIdx] == " " && reorderedContinuesScratch[wordIdx] &&
            effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
          advance += reorderedJustifyExtra;
        }
        xpos += advance;
      } else if (wordIdx + 1 < reorderedWidthsScratch.size()) {
        const bool nextNoSpace = reorderedNoSpaceBeforeScratch[wordIdx + 1];
        int gap = nextNoSpace
                      ? blockStyle.characterSpacing
                      : scaleSpace(renderer.getSpaceAdvance(fontIdAt(lastBreakAt + visualOrderScratch[wordIdx], fontId),
                                                            lastCodepoint(reorderedWordsScratch[wordIdx]),
                                                            firstCodepoint(reorderedWordsScratch[wordIdx + 1]),
                                                            reorderedStylesScratch[wordIdx]),
                                   wordSpacingPercent);
        if (effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
          gap += reorderedJustifyExtra;
        }
        xpos += gap;
      }
    }

    lineWords.swap(reorderedWordsScratch);
    lineWordStyles.swap(reorderedStylesScratch);
  } else {
    // Standard LTR/RTL positioning loop when no visual reordering is needed
    if (blockStyle.isRtl) {
      // RTL: position words from right to left
      int xpos = effectivePageWidth;
      if (effectiveAlignment == CssTextAlign::Left) {
        // Explicit left alignment in RTL context
        xpos = lineWordWidthSum + totalNaturalGaps;
      } else if (effectiveAlignment == CssTextAlign::Center) {
        xpos = (effectivePageWidth + lineWordWidthSum + totalNaturalGaps) / 2;
      }
      // For Right and Justify, start from right edge (xpos = effectivePageWidth)

      for (size_t wordIdx = 0; wordIdx < lineWordCount; wordIdx++) {
        xpos -= wordWidths[lastBreakAt + wordIdx];
        lineXPos.push_back(static_cast<int16_t>(xpos));

        const bool nextIsContinuation = wordIdx + 1 < lineWordCount && continuesVec[lastBreakAt + wordIdx + 1];
        if (nextIsContinuation) {
          // Cross-boundary kerning for continuation words
          int advance =
              renderer.getKerning(fontIdAt(lastBreakAt + wordIdx, fontId), lastCodepoint(lineWords[wordIdx]),
                                  firstCodepoint(lineWords[wordIdx + 1]), lineWordStyles[wordIdx],
                                  blockStyle.characterSpacing);
          // wordIdx > 0: see the LTR branch — a leading no-break space is not a justifiable gap.
          if (wordIdx > 0 && lineWords[wordIdx] == " " && continuesVec[lastBreakAt + wordIdx] &&
              effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
            advance += justifyExtra;
          }
          xpos -= advance;
        } else {
          int gap = 0;
          bool nextNoSpace = false;
          if (wordIdx + 1 < lineWordCount) {
            nextNoSpace = noSpaceBeforeVec[lastBreakAt + wordIdx + 1];
            gap = nextNoSpace ? blockStyle.characterSpacing
                              : scaleSpace(renderer.getSpaceAdvance(fontIdAt(lastBreakAt + wordIdx, fontId),
                                                                    lastCodepoint(lineWords[wordIdx]),
                                                                    firstCodepoint(lineWords[wordIdx + 1]),
                                                                    lineWordStyles[wordIdx]),
                                           wordSpacingPercent);
          }
          if (wordIdx + 1 < lineWordCount && effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
            gap += justifyExtra;
          }
          xpos -= gap;
        }
      }
    } else {
      // LTR: position words from left to right
      int xpos = leftReserve + extraStartOffset;
      if (effectiveAlignment == CssTextAlign::Right) {
        xpos = effectivePageWidth - lineWordWidthSum - totalNaturalGaps;
      } else if (effectiveAlignment == CssTextAlign::Center) {
        xpos = (effectivePageWidth - lineWordWidthSum - totalNaturalGaps) / 2;
      }

      for (size_t wordIdx = 0; wordIdx < lineWordCount; wordIdx++) {
        lineXPos.push_back(static_cast<int16_t>(xpos));

        const bool nextIsContinuation = wordIdx + 1 < lineWordCount && continuesVec[lastBreakAt + wordIdx + 1];
        if (nextIsContinuation) {
          int advance = wordWidths[lastBreakAt + wordIdx];
          advance += renderer.getKerning(fontIdAt(lastBreakAt + wordIdx, fontId), lastCodepoint(lineWords[wordIdx]),
                                         firstCodepoint(lineWords[wordIdx + 1]), lineWordStyles[wordIdx],
                                         blockStyle.characterSpacing);
          // wordIdx > 0 mirrors the gap accounting above (which skips index 0): a leading
          // no-break space must not receive justifyExtra, or the line over-stretches by one
          // gap and the last word is pushed past the right margin (issue #2185).
          if (wordIdx > 0 && lineWords[wordIdx] == " " && continuesVec[lastBreakAt + wordIdx] &&
              effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
            advance += justifyExtra;
          }
          xpos += advance;
        } else {
          int gap = 0;
          bool nextNoSpace = false;
          if (wordIdx + 1 < lineWordCount) {
            nextNoSpace = noSpaceBeforeVec[lastBreakAt + wordIdx + 1];
            gap = nextNoSpace ? blockStyle.characterSpacing
                              : scaleSpace(renderer.getSpaceAdvance(fontIdAt(lastBreakAt + wordIdx, fontId),
                                                                    lastCodepoint(lineWords[wordIdx]),
                                                                    firstCodepoint(lineWords[wordIdx + 1]),
                                                                    lineWordStyles[wordIdx]),
                                           wordSpacingPercent);
          }
          if (wordIdx + 1 < lineWordCount && effectiveAlignment == CssTextAlign::Justify && !isLastLine) {
            gap += justifyExtra;
          }
          xpos += wordWidths[lastBreakAt + wordIdx] + gap;
        }
      }
    }
  }

  const auto focusBoundaryAt = [&](const size_t idx) {
    return willReorder ? reorderedFocusBoundaryScratch[idx] : wordFocusBoundary[lastBreakAt + idx];
  };
  const auto fontAt = [&](const size_t idx) {
    return fontIdAt(lastBreakAt + (willReorder ? visualOrderScratch[idx] : idx), fontId);
  };

  // Per-word faces of this line, renumbered so the block's table is not carried whole.
  // Slots stay in `lineWords` order, which is visual order after a BiDi reorder.
  TextBlock::WordFonts lineFonts;
  std::vector<uint8_t> lineSlots;
  int32_t lineFontIds[3] = {0, 0, 0};
  uint8_t lineSlotCount = 0;
  if (!wordFontSlots.empty()) {
    lineSlots.assign(lineWordCount, 0);
    for (size_t i = 0; i < lineWordCount; ++i) {
      const int32_t id = fontAt(i);
      if (id == fontId) continue;  // the line's own face needs no slot
      uint8_t mapped = 0;
      for (uint8_t k = 0; k < lineSlotCount; ++k) {
        if (lineFontIds[k] == id) {
          mapped = static_cast<uint8_t>(k + 1);
          break;
        }
      }
      if (mapped == 0) {
        if (lineSlotCount >= 3) continue;
        lineFontIds[lineSlotCount++] = id;
        mapped = lineSlotCount;
      }
      lineSlots[i] = mapped;
    }
    if (lineSlotCount > 0) {
      lineFonts.slots = lineSlots.data();
      lineFonts.ids = lineFontIds;
      lineFonts.count = lineSlotCount;
    }
  }

  std::vector<TextBlock::LinkSpan> lineLinks;
  std::vector<uint8_t> lineLinkIdsSeen;
  for (size_t i = 0; collectTouchLinks && i < lineWordCount; i++) {
    const uint8_t linkId = wordLinkIds[lastBreakAt + (willReorder ? visualOrderScratch[i] : i)];
    if (linkId == 0 || linkId > linkTargets.size()) continue;

    size_t spanIndex = 0;
    while (spanIndex < lineLinkIdsSeen.size() && lineLinkIdsSeen[spanIndex] != linkId) spanIndex++;
    int width = willReorder ? reorderedWidthsScratch[i] : wordWidths[lastBreakAt + i];
    const int right = lineXPos[i] + width;
    const int topLift =
        (lineWordStyles[i] & EpdFontFamily::SUP) != 0 ? renderer.getFontAscenderSize(fontId) * 2 / 5 : 0;

    if (spanIndex == lineLinkIdsSeen.size()) {
      lineLinks.emplace_back();
      auto& span = lineLinks.back();
      strncpy(span.href, linkTargets[linkId - 1].c_str(), sizeof(span.href) - 1);
      span.href[sizeof(span.href) - 1] = '\0';
      span.x = lineXPos[i];
      span.width = static_cast<int16_t>(width);
      span.topLift = static_cast<int16_t>(topLift);
      lineLinkIdsSeen.push_back(linkId);
    } else {
      auto& span = lineLinks[spanIndex];
      const int left = std::min<int>(span.x, lineXPos[i]);
      const int mergedRight = std::max<int>(span.x + span.width, right);
      span.x = static_cast<int16_t>(left);
      span.width = static_cast<int16_t>(mergedRight - left);
      span.topLift = std::max<int16_t>(span.topLift, static_cast<int16_t>(topLift));
    }
  }

  // Fast path: no word on this line carries focus emphasis, so pass empty boundary/suffixX
  // vectors. TextBlock pays zero per-word RAM cost for these annotations when they are empty.
  bool lineHasFocusSplit = false;
  for (size_t i = 0; i < lineWordCount; i++) {
    if (focusBoundaryAt(i) != 0) {
      lineHasFocusSplit = true;
      break;
    }
  }

  if (!lineHasFocusSplit) {
    // TextBlock flattens the vectors into its arena; they stay owned here and die at return.
    auto block = makeUniqueNoThrow<TextBlock>(lineWords, lineXPos, lineWordStyles, std::vector<uint8_t>{},
                                              std::vector<uint16_t>{}, blockStyle, std::move(lineRubyTexts),
                                              std::move(lineLinks), lineFonts);
    if (!block || !block->valid()) {
      LOG_ERR("PTX", "OOM: TextBlock arena allocation failed");
      return false;
    }
    block->setVisibleOffset(lineVisibleOffset);
    return callbacks::callOr<bool>("epub.processLine", processLine, false, std::move(block), lineVisibleOffset,
                                     paragraphFinal);
  }

  // Each word is one TextBlock entry carrying its own boundary and an offset
  // to the second visual run: the bold prefix in RTL, the regular suffix in LTR.
  std::vector<uint8_t> outBoundaries;
  std::vector<uint16_t> outSplitX;
  outBoundaries.reserve(lineWordCount);
  outSplitX.reserve(lineWordCount);
  for (size_t i = 0; i < lineWordCount; i++) {
    const uint8_t boundary = focusBoundaryAt(i);
    outBoundaries.push_back(boundary);
    const bool rtl = BidiUtils::startsWithRtl(lineWords[i].c_str());
    const int wordFont = fontAt(i);
    outSplitX.push_back(boundary == 0 ? 0
                        : rtl         ? measureFocusRtlSplitAdvance(renderer, wordFont, lineWords[i], lineWordStyles[i],
                                                                    boundary, blockStyle.characterSpacing)
                                      : measureFocusPrefixAdvance(renderer, wordFont, lineWords[i], lineWordStyles[i],
                                                                  boundary, blockStyle.characterSpacing));
  }

  auto block = makeUniqueNoThrow<TextBlock>(lineWords, lineXPos, lineWordStyles, outBoundaries, outSplitX, blockStyle,
                                            std::move(lineRubyTexts), std::move(lineLinks), lineFonts);
  if (!block || !block->valid()) {
    LOG_ERR("PTX", "OOM: TextBlock arena allocation failed");
    return false;
  }
  block->setVisibleOffset(lineVisibleOffset);
  return callbacks::callOr<bool>("epub.processLine", processLine, false, std::move(block), lineVisibleOffset,
                                   paragraphFinal);
}
