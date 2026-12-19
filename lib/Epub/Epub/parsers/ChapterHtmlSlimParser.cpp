#include "ChapterHtmlSlimParser.h"

#include <LayoutMemory.h>

#include <Arduino.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <MemoryManager.h>
#include <Utf8.h>
#include <XmlParserUtils.h>
#include <expat.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <new>

#include "../../../../src/fontIds.h"
#include "Epub.h"
#include "Epub/Page.h"
#include "Epub/PageBottomAlign.h"
#include "Epub/VisibleTextUtils.h"
#include "Epub/converters/ImageDecoderFactory.h"
#include "Epub/converters/ImageDimsProbe.h"
#include "Epub/converters/ImageToFramebufferDecoder.h"
#include "Epub/htmlEntities.h"
#include "TextWhitespace.h"

using textws::isWhitespace;

// Minimum file size (in bytes) to show indexing popup - smaller chapters don't benefit from it
constexpr size_t MIN_SIZE_FOR_POPUP = 10 * 1024;  // 10KB
constexpr size_t PARSE_BUFFER_SIZE = 1024;

// Soft flush bounds the pending text block only so that its working set stays
// affordable in the internal heap. That working set now lives in layout_mem
// (PSRAM first when the pool exists -- see lib/Memory/LayoutMemory.h), so a
// device with PSRAM lays out the whole paragraph exactly and this threshold is
// disabled. The check is a runtime probe on purpose: metalio_plus defines
// BOARD_HAS_PSRAM per component, and a compile-time test here would make the
// behaviour depend on which component happened to compile this file.
constexpr size_t TEXT_BLOCK_SOFT_FLUSH_WORDS = 750;
constexpr size_t TEXT_BLOCK_SOFT_FLUSH_WORDS_CONSTRAINED = 320;

// Hard cap on the number of anchor IDs recorded per chapter. Legitimate navigation
// anchors (TOC entries, footnotes, cross-references) rarely exceed a few hundred per
// chapter. A runaway count usually means a converter injected machine-generated IDs on
// every text fragment (e.g. Kobo KePub spans). The cap prevents unbounded heap growth
// on resource-constrained devices (~380KB heap). TOC anchors bypass this cap.
constexpr size_t MAX_ANCHORS_PER_CHAPTER = 1024;

// Reuse serializable PageLine/PageHorizontalRule elements for a small grid.
constexpr int16_t TABLE_CELL_HORIZONTAL_PADDING = 4;
constexpr int16_t TABLE_ROW_SEPARATOR_GAP = 4;
constexpr uint8_t TABLE_ROW_SEPARATOR_THICKNESS = 1;
constexpr int16_t TABLE_MIN_CELL_WIDTH_LINE_HEIGHTS = 3;

constexpr const char* HEADER_TAGS[] = {"h1", "h2", "h3", "h4", "h5", "h6"};
constexpr const char* BLOCK_TAGS[] = {"p", "li", "div", "br", "blockquote", "ul", "ol", "pre"};
constexpr const char* BOLD_TAGS[] = {"b", "strong"};
constexpr const char* ITALIC_TAGS[] = {"i", "em"};
constexpr const char* UNDERLINE_TAGS[] = {"u", "ins"};
constexpr const char* LINETHROUGH_TAGS[] = {"del", "s", "strike"};
constexpr const char* IMAGE_TAGS[] = {"img", "image"};

// Kept for call sites that only have a collapsed form to work with (ruby annotations).
std::string trimAndNormalize(const std::string& str) { return textws::normalizeWhitespace(str, false); }

bool matches(const char* tag_name, const char* const* possible_tags, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (strcmp(tag_name, possible_tags[i]) == 0) {
      return true;
    }
  }
  return false;
}

bool isNonVisibleTextTag(const char* name) { return VisibleTextUtils::isNonVisibleElement(name); }

const char* getAttribute(const XML_Char** atts, const char* attrName) {
  if (!atts) return nullptr;
  for (int i = 0; atts[i]; i += 2) {
    if (strcmp(atts[i], attrName) == 0) return atts[i + 1];
  }
  return nullptr;
}

uint16_t parseTableSpan(const char* value) {
  if (!value || value[0] == '\0') return 1;

  uint32_t span = 0;
  for (const char* current = value; *current != '\0'; ++current) {
    if (*current < '0' || *current > '9') return 1;
    const uint32_t digit = static_cast<uint32_t>(*current - '0');
    if (span > (UINT16_MAX - digit) / 10) return UINT16_MAX;
    span = span * 10 + digit;
  }
  return span == 0 ? UINT16_MAX : static_cast<uint16_t>(span);
}

// Returns true if the HTML element is a purely inline, non-navigable wrapper.
// IDs on these elements are never meaningful navigation targets in epub content.
// Reading-system converters (Kobo KePub, Calibre, etc.) frequently inject thousands
// of such IDs for progress tracking or internal bookkeeping, and recording each one
// as a navigation anchor exhausts the heap on memory-constrained devices.
// Block-level, sectioning, and structural elements are always considered navigable.
bool isNonNavigableInlineElement(const char* name) { return strcmp(name, "span") == 0; }

bool isInternalEpubLink(const char* href) {
  if (!href || href[0] == '\0') return false;
  if (strncmp(href, "http://", 7) == 0 || strncmp(href, "https://", 8) == 0) return false;
  if (strncmp(href, "mailto:", 7) == 0) return false;
  if (strncmp(href, "ftp://", 6) == 0) return false;
  if (strncmp(href, "tel:", 4) == 0) return false;
  if (strncmp(href, "javascript:", 11) == 0) return false;
  return true;
}

bool isHeaderOrBlock(const char* name) {
  return matches(name, HEADER_TAGS, std::size(HEADER_TAGS)) || matches(name, BLOCK_TAGS, std::size(BLOCK_TAGS));
}

bool isTableStructuralTag(const char* name) {
  return strcmp(name, "table") == 0 || strcmp(name, "tr") == 0 || strcmp(name, "td") == 0 || strcmp(name, "th") == 0;
}

void ChapterHtmlSlimParser::applyDirectionToEntry(StyleStackEntry& entry, const CssStyle& css) {
  if (css.hasDirection()) {
    entry.hasDirection = true;
    entry.direction = css.direction;
  }
}

EpdFontFamily::Style ChapterHtmlSlimParser::fontStyleForTextDecoration(const CssTextDecoration decoration) {
  EpdFontFamily::Style style = EpdFontFamily::REGULAR;
  if ((decoration & CssTextDecoration::Underline) != CssTextDecoration::None) {
    style = static_cast<EpdFontFamily::Style>(style | EpdFontFamily::UNDERLINE);
  }
  if ((decoration & CssTextDecoration::LineThrough) != CssTextDecoration::None) {
    style = static_cast<EpdFontFamily::Style>(style | EpdFontFamily::STRIKETHROUGH);
  }
  return style;
}

void ChapterHtmlSlimParser::applyTextDecorationToEntry(StyleStackEntry& entry, const CssStyle& css) {
  if (css.hasTextDecoration()) {
    entry.hasTextDecoration = true;
    entry.textDecoration = css.textDecoration;
  }
}

void ChapterHtmlSlimParser::applyVerticalAlignToEntry(StyleStackEntry& entry, const CssStyle& css) {
  if (!css.hasVerticalAlign()) return;
  if (css.verticalAlign == CssVerticalAlign::Super) {
    entry.hasSup = true;
    entry.sup = true;
  } else if (css.verticalAlign == CssVerticalAlign::Sub) {
    entry.hasSub = true;
    entry.sub = true;
  }
}

void ChapterHtmlSlimParser::pushTableTextStyleEntry(const CssStyle& cssStyle) {
  if (!cssStyle.hasFontWeight() && !cssStyle.hasFontStyle() && !cssStyle.hasTextDecoration() &&
      !cssStyle.hasDirection() && !cssStyle.hasTextAlign()) {
    return;
  }

  StyleStackEntry entry;
  entry.depth = depth;
  if (cssStyle.hasFontWeight()) {
    entry.hasBold = true;
    entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
  }
  if (cssStyle.hasFontStyle()) {
    entry.hasItalic = true;
    entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
  }
  if (cssStyle.hasSmallCaps()) {
    entry.hasSmallCaps = true;
    entry.smallCaps = cssStyle.smallCaps;
  }
  applyTextDecorationToEntry(entry, cssStyle);
  applyDirectionToEntry(entry, cssStyle);
  entry.setsParagraphDirection = true;
  if (cssStyle.hasTextAlign()) {
    entry.hasTextAlign = true;
    entry.textAlign = cssStyle.textAlign;
  }
  inlineStyleStack.push_back(entry);
  updateEffectiveInlineStyle();
}

void ChapterHtmlSlimParser::pushDecorationStyleEntry(const CssTextDecoration defaultDecoration,
                                                     const CssStyle& cssStyle) {
  StyleStackEntry entry;
  entry.depth = depth;
  entry.hasTextDecoration = true;
  entry.textDecoration = cssStyle.hasTextDecoration() ? cssStyle.textDecoration : defaultDecoration;
  if (cssStyle.hasFontWeight()) {
    entry.hasBold = true;
    entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
  }
  if (cssStyle.hasFontStyle()) {
    entry.hasItalic = true;
    entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
  }
  if (cssStyle.hasSmallCaps()) {
    entry.hasSmallCaps = true;
    entry.smallCaps = cssStyle.smallCaps;
  }
  applyDirectionToEntry(entry, cssStyle);
  inlineStyleStack.push_back(entry);
  updateEffectiveInlineStyle();
}

// Update effective bold/italic/decorations based on block style and inline style stack
void ChapterHtmlSlimParser::updateEffectiveInlineStyle() {
  // Start with block-level styles
  effectiveBold = currentCssStyle.hasFontWeight() && currentCssStyle.fontWeight == CssFontWeight::Bold;
  effectiveItalic = currentCssStyle.hasFontStyle() && currentCssStyle.fontStyle == CssFontStyle::Italic;
  effectiveTextDecoration =
      currentCssStyle.hasTextDecoration() ? currentCssStyle.textDecoration : CssTextDecoration::None;
  bool paragraphDirectionDefined = false;
  bool paragraphIsRtl = false;
  if (!blockStyleStack.empty()) {
    const auto& blockStyle = blockStyleStack.back();
    paragraphDirectionDefined = blockStyle.directionDefined;
    paragraphIsRtl = blockStyle.isRtl;
  }
  effectiveDirectionDefined = paragraphDirectionDefined;
  effectiveDirection = paragraphIsRtl ? CssTextDirection::Rtl : CssTextDirection::Ltr;
  effectiveTextAlignDefined = currentCssStyle.hasTextAlign();
  effectiveTextAlign = currentCssStyle.textAlign;
  effectiveSup = false;
  effectiveSub = false;
  // font-variant inherits in CSS; the block's own rule plus any open inline span
  // covers the way EPUBs use it (an ancestor block rule is not inherited here).
  effectiveSmallCaps = currentCssStyle.hasSmallCaps() && currentCssStyle.smallCaps;

  // Apply inline style stack in order
  for (const auto& entry : inlineStyleStack) {
    if (entry.hasBold) {
      effectiveBold = entry.bold;
    }
    if (entry.hasItalic) {
      effectiveItalic = entry.italic;
    }
    // CSS line decorations propagate through descendants; child entries add
    // their own lines but cannot cancel an ancestor's already active line.
    if (entry.hasTextDecoration) {
      effectiveTextDecoration = effectiveTextDecoration | entry.textDecoration;
    }
    if (entry.hasDirection) {
      effectiveDirectionDefined = true;
      effectiveDirection = entry.direction;
      if (entry.setsParagraphDirection) {
        paragraphDirectionDefined = true;
        paragraphIsRtl = entry.direction == CssTextDirection::Rtl;
      }
    }
    if (entry.hasTextAlign) {
      effectiveTextAlignDefined = true;
      effectiveTextAlign = entry.textAlign;
    }
    if (entry.hasSup) {
      effectiveSup = entry.sup;
      if (entry.sup) effectiveSub = false;
    }
    if (entry.hasSub) {
      effectiveSub = entry.sub;
      if (entry.sub) effectiveSup = false;
    }
    if (entry.hasSmallCaps) {
      effectiveSmallCaps = entry.smallCaps;
    }
  }

  // Keep flow direction in the active empty text block. Inline direction remains
  // available for CSS inheritance without replacing the paragraph's base direction.
  if (currentTextBlock && currentTextBlock->isEmpty()) {
    auto& style = currentTextBlock->getBlockStyle();
    style.directionDefined = paragraphDirectionDefined;
    style.isRtl = paragraphIsRtl;
  }
}

void ChapterHtmlSlimParser::flushPendingAnchor() {
  if (hasFailed()) return;
  if (pendingAnchorId.empty()) return;

  // If the pending anchor is a TOC chapter boundary, force a page break after the previous
  // block is flushed so the chapter starts on a fresh page.
  if (txtChapterBoundaries || std::find(tocAnchors.begin(), tocAnchors.end(), pendingAnchorId) != tocAnchors.end()) {
    if (currentPage && !currentPage->elements.empty()) {
      // A page closed at a chapter boundary stays top-aligned: the next chapter
      // starts a fresh page, so distributing this one would be a visible jump.
      completeCurrentPage(false);
      if (hasFailed()) return;
      completedPageCount++;
      if (!allocatePage()) return;
    }
  }

  // Record deferred anchor after previous block is flushed (and any TOC page break)
  if (!txtChapterBoundaries)
    anchorData.push_back({std::move(pendingAnchorId), static_cast<uint16_t>(completedPageCount)});
  pendingAnchorId.clear();
}

bool ChapterHtmlSlimParser::allocatePage() {
  if (hasFailed()) return false;
  auto page = makeUniqueNoThrow<Page>();
  if (!page) {
    LOG_ERR("EHP", "OOM: Page (%u bytes)", static_cast<unsigned>(sizeof(Page)));
    failAllocation("page layout");
    return false;
  }
  currentPage = std::move(page);
  currentPageNextY = 0;
  currentPageContentBottom = 0;
  currentLineHeight = 0;
  currentPageHasGridTable = false;
  currentPageVisibleOffsetSet = false;
  paragraphLinesOnPage = 0;
  keepWithNextLines = 0;
  recentLineCount = 0;
  return true;
}

void ChapterHtmlSlimParser::setCurrentPageVisibleOffset(const uint32_t offset) {
  if (currentPageVisibleOffsetSet) return;
  // The first page always begins at the start of the body, even when the XHTML
  // contains leading formatting whitespace before its first rendered word.
  currentPageVisibleOffset = completedPageCount == 0 ? 0 : offset;
  currentPageVisibleOffsetSet = true;
}

// flush the contents of partWordBuffer to currentTextBlock
void ChapterHtmlSlimParser::flushPartWordBuffer() {
  if (hasFailed()) return;
  if (!currentTextBlock) {
    partWordBufferIndex = 0;
    nextWordContinues = false;
    return;
  }

  // Determine font style from depth-based tracking and CSS effective style
  const bool isBold = boldUntilDepth < depth || effectiveBold;
  const bool isItalic = italicUntilDepth < depth || effectiveItalic;

  // Combine style flags using bitwise OR
  EpdFontFamily::Style fontStyle = EpdFontFamily::REGULAR;
  if (isBold) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::BOLD);
  }
  if (isItalic) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::ITALIC);
  }
  fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | fontStyleForTextDecoration(effectiveTextDecoration));
  if (effectiveSup) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::SUP);
  } else if (effectiveSub) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::SUB);
  }
  if (effectiveSmallCaps) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::SMALL_CAPS);
  }

  // flush the buffer
  partWordBuffer[partWordBufferIndex] = '\0';
  // The cap owns the block's first visible character, so it never reaches addWord. A
  // block whose text is preceded by something else (a list bullet) keeps no cap.
  if (dropCap.scale256 != 0 && dropCap.letterPending) {
    if (insideTableCell || currentTextBlock->size() > 0) {
      dropCap.scale256 = 0;
    } else if (consumeDropCapLetter()) {
      // The whole word was the letter: the paragraph starts with the next word.
      if (partWordBufferIndex == 0) {
        nextWordContinues = false;
        listItemBulletOnly = false;
        return;
      }
    }
  }
  const size_t wordBytes = static_cast<size_t>(partWordBufferIndex);
  if (insideTableCell && !tableRowStacked && tableCellTextBytes + wordBytes > MAX_GRID_TABLE_CELL_BYTES) {
    fallbackTableRowToStacked();
    if (hasFailed()) return;
  }

  uint8_t linkId = 0;
  if (collectTouchLinks && insideFootnoteLink) {
    if (!currentTextBlock->linkTargetMatches(currentFootnoteLinkId, currentFootnote.href)) {
      currentFootnoteLinkId = currentTextBlock->addLinkTarget(currentFootnote.href);
    }
    linkId = currentFootnoteLinkId;
  }
  currentTextBlock->addWord(partWordBuffer, fontStyle, false, nextWordContinues, partWordVisibleOffset, linkId,
                            effectiveWordFontId);
  if (insideTableCell && !tableRowStacked) {
    tableCellTextBytes += wordBytes;
    if (currentTextBlock->size() > MAX_GRID_TABLE_CELL_WORDS) {
      fallbackTableRowToStacked();
      if (hasFailed()) return;
    }
  }
  partWordBufferIndex = 0;
  nextWordContinues = false;
  listItemBulletOnly = false;
}

// Emit a preserved-whitespace run as one word token that attaches on both sides. Because the
// token carries literal space glyphs and `attachToPrevious` suppresses the inter-word gap, the
// run measures exactly as many spaces as the source wrote (no Page/TextBlock change needed).
void ChapterHtmlSlimParser::flushPreservedRun() {
  if (partWordBufferIndex == 0) return;
  nextWordContinues = true;
  flushPartWordBuffer();
  if (hasFailed()) return;
  // Keep the following text attached to the run, so `   word` stays one unbroken visual unit.
  nextWordContinues = true;
}

// A newline inside preserved whitespace ends the line. `white-space: pre` does not wrap, so the
// following text starts a fresh block with the container's vertical margins stripped, exactly
// like <br>.
void ChapterHtmlSlimParser::breakPreservedLine() {
  if (hasFailed()) return;
  // Flush the pending run with its natural attach flag: text before the newline must keep
  // whatever spacing it already had.
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
    if (hasFailed()) return;
  }
  BlockStyle style = blockStyleStack.empty() ? BlockStyle() : blockStyleStack.back().withoutTop().withoutBottom();
  style.fromBrElement = true;
  nextWordContinues = false;
  startNewTextBlock(style);
}

// CSS font-size is applied at block level only; a block that is not text (image,
// horizontal rule) ignores it. Clamped to the reader's supported 10..34 pt range,
// which is 0.5x..3x of the smallest and largest reader sizes.
constexpr float MIN_BLOCK_FONT_SCALE = 0.5f;
constexpr float MAX_BLOCK_FONT_SCALE = 3.0f;

// Drop caps (layout milestone M6): a ::first-letter size of at least 2x the block's own
// text, capped at the 3x the bilinear resampler still reads cleanly, and never fewer
// than two text lines so the glyph cannot swallow the whole first line.
constexpr float MIN_DROP_CAP_RATIO = 2.0f;
constexpr float MAX_DROP_CAP_RATIO = 3.0f;
constexpr uint8_t MIN_DROP_CAP_LINES = 2;
constexpr uint8_t MAX_DROP_CAP_LINES = 3;

// Leading whitespace is indentation, not the first letter, so a drop cap takes the first
// visible character after it.
constexpr bool isDropCapSkippable(const uint32_t cp) { return cp == ' ' || cp == '\t' || cp == 0xA0 || cp == 0x3000; }

// Browser default sizes for <h1>..<h6>, relative to the parent block.
constexpr float HEADING_FONT_SCALES[] = {2.0f, 1.5f, 1.17f, 1.0f, 0.83f, 0.67f};

// start a new text block if needed
void ChapterHtmlSlimParser::startNewTextBlock(const BlockStyle& blockStyle) {
  if (hasFailed()) return;
  nextWordContinues = false;  // New block = new paragraph, no continuation
  if (currentTextBlock) {
    // already have a text block running and it is empty - just reuse it
    if (currentTextBlock->isEmpty()) {
      // The stack accumulates horizontal margins and text properties from ancestors.
      // Vertical margins are per-element and not inherited through the stack, but
      // container elements deposit their vertical margins on the empty block when they
      // open. Merge those into the new style so the first child in a container inherits
      // the container's vertical spacing.
      const auto style = currentTextBlock->getBlockStyle();
      BlockStyle incoming = blockStyle;
      if (style.fromBrElement) {
        // The empty block was created by a <br> section separator. Inject a full line of
        // blank space before the following paragraph so the scene/section break is visible.
        // This only fires when the <br> block stayed empty (i.e. no inline text was added).
        const int16_t lineHeight = static_cast<int16_t>(renderer.getLineHeight(fontId, lineCompression));
        incoming.marginTop = static_cast<int16_t>(incoming.marginTop + lineHeight);
      }

      currentTextBlock->setBlockStyle(
          style.getCombinedBlockStyle(incoming, BlockStyle::CombineAxis::Vertical).withBoxFrom(incoming));
      applyPendingDropCap();
      // The reused block may have been created on the other side of a heading boundary.
      currentTextBlock->setHyphenationEnabled(blockHyphenationEnabled());
      currentBlockParagraphIndex = activeParagraphIndex;
      inlineSize = InlineSizeState{};

      flushPendingAnchor();
      return;
    }

    // <li> added a bullet as the first word, making the block non-empty. When a nested
    // block-level child (<p>, <div>, etc.) opens, reuse the block instead of flushing
    // the bullet to its own line. The bullet stays inline with the child's text.
    if (listItemBulletOnly) {
      const auto style = currentTextBlock->getBlockStyle();
      currentTextBlock->setBlockStyle(
          style.getCombinedBlockStyle(blockStyle, BlockStyle::CombineAxis::Vertical).withBoxFrom(blockStyle));
      listItemBulletOnly = false;
      currentBlockParagraphIndex = activeParagraphIndex;
      inlineSize = InlineSizeState{};
      flushPendingAnchor();
      return;
    }

    makePages();
    if (hasFailed()) return;
  }
  // If the pending anchor is a TOC chapter boundary, force a page break after the previous
  // block is flushed so the chapter starts on a fresh page.
  flushPendingAnchor();
  if (hasFailed()) return;
  // The previous block was just laid out (makePages used inlineSize); the new block
  // starts with its own sizing state.
  inlineSize = InlineSizeState{};
  applyPendingDropCap();
  currentTextBlock =
      makeUniqueNoThrow<ParsedText>(extraParagraphSpacing, firstLineIndent, blockHyphenationEnabled(),
                                    focusReadingEnabled, blockStyle, collectTouchLinks, paragraphIndentSpaces,
                                    firstLineIndentPx);
  if (!currentTextBlock) {
    LOG_ERR("EHP", "OOM: ParsedText (%u bytes)", static_cast<unsigned>(sizeof(ParsedText)));
    failAllocation("page layout");
    return;
  }
  wordsExtractedInBlock = 0;
  listItemBulletOnly = false;
  currentBlockParagraphIndex = activeParagraphIndex;
}

void ChapterHtmlSlimParser::emitHorizontalRule(const BlockStyle& blockStyle) {
  if (hasFailed()) return;
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
    if (hasFailed()) return;
  }

  if (currentTextBlock) {
    const BlockStyle parentBlockStyle = currentTextBlock->getBlockStyle();
    startNewTextBlock(parentBlockStyle);
    if (hasFailed()) return;
  }

  if (!currentPage) {
    if (!allocatePage()) return;
  }
  // The rule is not a text block, so hand its own forced break to the shared path
  // through the empty block that stands for it here.
  if (currentTextBlock) {
    currentTextBlock->getBlockStyle().pageBreakBefore |= blockStyle.pageBreakBefore;
    applyPendingPageBreak();
    if (hasFailed()) return;
  }

  const int16_t lineHeight = static_cast<int16_t>(renderer.getLineHeight(fontId, lineCompression));
  const int16_t defaultVerticalSpacing = static_cast<int16_t>(lineHeight / 2);
  const int16_t topSpacing =
      static_cast<int16_t>((blockStyle.marginTop > 0 ? blockStyle.marginTop : defaultVerticalSpacing) +
                           (blockStyle.paddingTop > 0 ? blockStyle.paddingTop : 0));
  const int16_t bottomSpacing =
      static_cast<int16_t>((blockStyle.marginBottom > 0 ? blockStyle.marginBottom : defaultVerticalSpacing) +
                           (blockStyle.paddingBottom > 0 ? blockStyle.paddingBottom : 0));
  constexpr uint8_t ruleThickness = 2;
  const int16_t availableWidth =
      std::max<int16_t>(1, static_cast<int16_t>(viewportWidth - blockStyle.totalHorizontalInset()));
  const int16_t width = std::max<int16_t>(1, static_cast<int16_t>(availableWidth / 4));
  const int16_t xPos = static_cast<int16_t>(blockStyle.leftInset() + ((availableWidth - width) / 2));
  const int16_t totalHeight = static_cast<int16_t>(topSpacing + ruleThickness + bottomSpacing);

  if (!currentPage->elements.empty() && currentPageNextY + totalHeight > viewportHeight) {
    setCurrentPageVisibleOffset(visibleTextOffset);
    completeCurrentPage(true);
    if (hasFailed()) return;
    completedPageCount++;
    if (!allocatePage()) return;
  }

  currentPageNextY += topSpacing;

  auto pageRule = makeUniqueNoThrow<PageHorizontalRule>(width, ruleThickness, xPos, currentPageNextY);
  if (!pageRule) {
    LOG_ERR("EHP", "Failed to create PageHorizontalRule");
    failAllocation("PageHorizontalRule");
    return;
  }
  currentPage->elements.push_back(std::move(pageRule));
  setCurrentPageVisibleOffset(visibleTextOffset);
  currentPageNextY = static_cast<int16_t>(currentPageNextY + ruleThickness + bottomSpacing);

  if (!pendingAnchorId.empty()) {
    if (!txtChapterBoundaries)
      anchorData.push_back({std::move(pendingAnchorId), static_cast<uint16_t>(completedPageCount)});
    pendingAnchorId.clear();
  }
}

void ChapterHtmlSlimParser::fallbackTableRowToStacked() {
  if (hasFailed()) return;
  if (tableRowStacked) {
    return;
  }

  auto activeCell = std::move(currentTextBlock);
  tableRowStacked = true;

  for (auto& cell : tableRowCells) {
    currentTextBlock = std::move(cell);
    wordsExtractedInBlock = 0;
    if (currentTextBlock && !currentTextBlock->isEmpty()) {
      makePages();
      if (hasFailed()) return;
    }
  }
  tableRowCells.clear();
  currentTextBlock = std::move(activeCell);
  wordsExtractedInBlock = 0;
}

void ChapterHtmlSlimParser::closeTableCell() {
  if (hasFailed()) return;
  if (!insideTableCell) {
    return;
  }
  insideTableCell = false;

  if (!currentTextBlock) {
    return;
  }

  // Latch before the cell leaves currentTextBlock: parseStep()'s dropped-word
  // check only inspects currentTextBlock, so a cell parsed and moved (or reset
  // while empty) within one XML buffer would otherwise lose its OOM flag.
  if (currentTextBlock->hadDroppedWords()) {
    layoutOom = true;
  }

  if (!tableRowStacked &&
      (tableRowCells.size() >= MAX_GRID_TABLE_COLUMNS || currentTextBlock->size() > MAX_GRID_TABLE_CELL_WORDS)) {
    fallbackTableRowToStacked();
    if (hasFailed()) return;
  }

  if (tableRowStacked) {
    wordsExtractedInBlock = 0;
    if (!currentTextBlock->isEmpty()) {
      makePages();
      if (hasFailed()) return;
    }
    currentTextBlock.reset();
    return;
  }

  tableRowCells.push_back(std::move(currentTextBlock));
}

void ChapterHtmlSlimParser::addTableRowSeparator() {
  if (hasFailed()) return;
  if (!currentPage || currentPage->elements.empty() || viewportWidth == 0 ||
      currentPageNextY + TABLE_ROW_SEPARATOR_GAP > viewportHeight) {
    return;
  }

  auto separator =
      makeUniqueNoThrow<PageHorizontalRule>(viewportWidth, TABLE_ROW_SEPARATOR_THICKNESS, 0, currentPageNextY + 1);
  if (!separator) {
    LOG_ERR("EHP", "OOM: table row separator");
    failAllocation("table row separator");
    return;
  }
  if (currentPage->elements.capacity() == currentPage->elements.size()) {
    currentPage->elements.reserve(currentPage->elements.size() + 1);
  }
  currentPage->elements.push_back(std::move(separator));
  currentPageNextY += TABLE_ROW_SEPARATOR_GAP;
}

void ChapterHtmlSlimParser::finishTableRow() {
  if (hasFailed()) return;
  closeTableCell();
  if (hasFailed()) return;

  if (tableRowCells.empty()) {
    if (tableRowStacked) {
      addTableRowSeparator();
      if (hasFailed()) return;
    }
    tableRowStacked = false;
    return;
  }

  const int16_t lineHeight =
      std::max<int16_t>(1, static_cast<int16_t>(renderer.getLineHeight(fontId) * lineCompression));
  const size_t columnCount = tableRowCells.size();
  const uint16_t cellWidth = static_cast<uint16_t>(viewportWidth / columnCount);

  // Keep enough width for a few glyphs while allowing ordinary three-column
  // tables to remain tabular at the default font size in portrait.
  if (columnCount < 2 || cellWidth <= TABLE_CELL_HORIZONTAL_PADDING * 2 ||
      cellWidth < lineHeight * TABLE_MIN_CELL_WIDTH_LINE_HEIGHTS) {
    fallbackTableRowToStacked();
    if (hasFailed()) return;
    addTableRowSeparator();
    if (hasFailed()) return;
    tableRowStacked = false;
    return;
  }

  const uint16_t textWidth = static_cast<uint16_t>(cellWidth - TABLE_CELL_HORIZONTAL_PADDING * 2);
  for (auto& lines : tableCellLines) {
    lines.clear();
  }
  tableLineVisibleOffsets.clear();
  if (tableLineVisibleOffsets.capacity() < MAX_GRID_TABLE_CELL_WORDS * 2) {
    tableLineVisibleOffsets.reserve(MAX_GRID_TABLE_CELL_WORDS * 2);
  }
  size_t maxLineCount = 0;
  const bool rowRtl = tableRowRtl;

  for (size_t column = 0; column < columnCount; ++column) {
    auto& lines = tableCellLines[column];
    // Two wrapped lines per buffered word avoids normal vector growth (max 64).
    if (lines.capacity() < MAX_GRID_TABLE_CELL_WORDS * 2) {
      lines.reserve(MAX_GRID_TABLE_CELL_WORDS * 2);
    }
    if (!tableRowCells[column]->layoutAndExtractLines(
            renderer, fontId, textWidth,
            [this, &lines](std::unique_ptr<TextBlock> line, const uint32_t offset, const bool paragraphFinal) {
              line->setParagraphIndex(currentBlockParagraphIndex);
              line->setParagraphFinal(paragraphFinal);
              const size_t lineIndex = lines.size();
              lines.push_back(std::move(line));
              if (tableLineVisibleOffsets.size() <= lineIndex) {
                tableLineVisibleOffsets.resize(lineIndex + 1, UINT32_MAX);
              }
              tableLineVisibleOffsets[lineIndex] = std::min(tableLineVisibleOffsets[lineIndex], offset);
              return true;
            },
            true, characterSpacing, wordSpacingPercent)) {
      failAllocation("table layout");
      return;
    }
    maxLineCount = std::max(maxLineCount, lines.size());
  }
  // Cell layout itself can drop lines (TextBlock arena OOM in extractLine);
  // latch that before the cells are destroyed.
  for (const auto& cell : tableRowCells) {
    if (cell && cell->hadDroppedWords()) layoutOom = true;
  }
  tableRowCells.clear();
  const auto clearLayoutLines = [this]() {
    for (auto& lines : tableCellLines) {
      lines.clear();
    }
    tableLineVisibleOffsets.clear();
  };

  for (size_t lineIndex = 0; lineIndex < maxLineCount; ++lineIndex) {
    const uint32_t lineVisibleOffset =
        lineIndex < tableLineVisibleOffsets.size() ? tableLineVisibleOffsets[lineIndex] : visibleTextOffset;
    int16_t rowLineHeight = lineHeight;
    for (size_t column = 0; column < columnCount; ++column) {
      if (lineIndex < tableCellLines[column].size()) {
        rowLineHeight = std::max<int16_t>(
            rowLineHeight, static_cast<int16_t>(lineHeight + tableCellLines[column][lineIndex]->getRubyShift(
                                                                 renderer.getFontAscenderSize(fontId))));
      }
    }

    const bool pageFull =
        currentPage && !currentPage->elements.empty() && currentPageNextY + rowLineHeight > viewportHeight;
    if (!currentPage || pageFull) {
      if (pageFull) {
        setCurrentPageVisibleOffset(lineVisibleOffset);
        completeCurrentPage(true);
        if (hasFailed()) return;
        completedPageCount++;
      }
      if (!allocatePage()) {
        LOG_ERR("EHP", "OOM: page for table row");
        clearLayoutLines();
        return;
      }
      currentPageNextY = 0;
      currentPageVisibleOffsetSet = false;
    }

    const int16_t rowY = currentPageNextY;
    // Mark before any cell line is pushed: rows reset the cursor per column, so
    // this page's cursor no longer describes a single text column.
    currentPageHasGridTable = true;
    const size_t requiredCapacity = currentPage->elements.size() + columnCount;
    if (currentPage->elements.capacity() < requiredCapacity) {
      const size_t linesThatFit =
          std::max<size_t>(1, static_cast<size_t>((viewportHeight - currentPageNextY) / rowLineHeight));
      const size_t linesToReserve = std::min(maxLineCount - lineIndex, linesThatFit);
      currentPage->elements.reserve(currentPage->elements.size() + linesToReserve * columnCount + 1);
    }
    for (size_t column = 0; column < columnCount; ++column) {
      if (lineIndex >= tableCellLines[column].size()) {
        continue;
      }

      auto& line = tableCellLines[column][lineIndex];
      auto style = line->getBlockStyle();
      const size_t physicalColumn = rowRtl ? columnCount - column - 1 : column;
      style.marginLeft = static_cast<int16_t>(physicalColumn * cellWidth + TABLE_CELL_HORIZONTAL_PADDING);
      style.paddingLeft = 0;
      line->setBlockStyle(style);

      // Reset Y so every cell in this slice shares one baseline.
      currentPageNextY = rowY;
      if (!addLineToPage(std::move(line), lineVisibleOffset)) return;
    }
    currentPageNextY = static_cast<int16_t>(rowY + rowLineHeight);
  }

  addTableRowSeparator();
  if (hasFailed()) return;
  tableRowStacked = false;
  clearLayoutLines();
}

void XMLCALL ChapterHtmlSlimParser::startElement(void* userData, const XML_Char* name, const XML_Char** atts) {
  auto* self = static_cast<ChapterHtmlSlimParser*>(userData);
  if (!self->checkMemory()) return;
  if (strcasecmp(name, "body") == 0) {
    // Case-insensitive to match ParagraphStreamer's tag matching (ProgressMapper). A case
    // mismatch here would leave visibleTextOffset at 0 for the whole section, so every page
    // would record offset 0 while the sync resolver still counts a non-zero offset.
    self->insideBody = true;
  }
  if (self->insideBody && (self->nonVisibleTextDepth > 0 || isNonVisibleTextTag(name))) {
    self->nonVisibleTextDepth++;
  }

  // Middle of skip
  if (self->skipUntilDepth < self->depth) {
    self->depth += 1;
    return;
  }

  if (strcmp(name, "p") == 0) {
    self->xpathParagraphIndex++;
    self->activeParagraphIndex = self->xpathParagraphIndex;
  }
  if (strcmp(name, "li") == 0) {
    self->xpathListItemIndex++;
  }

  // Extract class, style, id, dir and hidden attributes for CSS/RTL processing
  std::string classAttr;
  std::string styleAttr;
  std::string dirAttr;
  std::string idAttr;
  bool hasHiddenAttr = false;
  if (atts != nullptr) {
    for (int i = 0; atts[i]; i += 2) {
      if (self->cssParser && strcmp(atts[i], "class") == 0) {
        classAttr = atts[i + 1];
      } else if (self->cssParser && strcmp(atts[i], "style") == 0) {
        styleAttr = atts[i + 1];
      } else if (strcmp(atts[i], "id") == 0) {
        idAttr = atts[i + 1];
        // Defer both anchor recording and TOC page breaks until startNewTextBlock,
        // after the previous block is flushed to pages via makePages().
        //
        // Skip IDs on non-navigable inline elements (e.g. <span>): these are never
        // link targets in epub content, but reading-system converters can inject tens
        // of thousands of them per chapter, exhausting the heap. TOC anchors are
        // always recorded regardless of element type, since they drive page breaks.
        const char* idValue = atts[i + 1];
        const bool isTocAnchor =
            (self->txtChapterBoundaries && strncmp(idValue, "txt-", 4) == 0) ||
            std::find(self->tocAnchors.begin(), self->tocAnchors.end(), idValue) != self->tocAnchors.end();
        if (isTocAnchor || (!isNonNavigableInlineElement(name) && self->anchorData.size() < MAX_ANCHORS_PER_CHAPTER)) {
          // Flush a displaced anchor before overwriting. Consecutive non-block elements
          // (e.g. <aside id="fn1">text</aside><aside id="fn2">) with no intervening block
          // never trigger startNewTextBlock, so fn1 gets silently overwritten. That leaves
          // fn1 missing from the anchor map -> getPageForAnchor returns nullopt -> reader
          // lands at page 0 (section start) instead of the footnote.
          if (!self->pendingAnchorId.empty()) {
            self->flushPendingAnchor();
            if (self->hasFailed()) return;
          }
          self->pendingAnchorId = idValue;
        }
      } else if (strcmp(atts[i], "dir") == 0) {
        dirAttr = atts[i + 1];
      } else if (strcmp(atts[i], "hidden") == 0) {
        hasHiddenAttr = true;
      }
    }
  }

  auto centeredBlockStyle = BlockStyle();
  centeredBlockStyle.textAlignDefined = true;
  centeredBlockStyle.alignment = CssTextAlign::Center;

  // Compute CSS style for this element early so display:none can short-circuit
  // before tag-specific branches emit any content or metadata.
  CssStyle cssStyle;
  if (self->cssParser) {
    // Ancestors are the open elements above this one: entry [depth] belongs to this element,
    // so [0, depth) is exactly the ancestor chain (outermost first). Deeper than the fixed
    // stack the lookup runs without context, which keeps descendant rules conservative instead
    // of matching against a truncated (wrong) prefix.
    const auto elementDepth = static_cast<size_t>(self->depth);
    const size_t ancestorCount = elementDepth < MAX_CSS_ANCESTORS ? elementDepth : 0;
    cssStyle = self->cssParser->resolveStyle(name, classAttr, idAttr, self->cssAncestors.data(), ancestorCount);
    if (elementDepth < MAX_CSS_ANCESTORS) {
      self->cssAncestors[elementDepth] = CssParser::makeAncestor(name, classAttr, idAttr);
    }
    if (!styleAttr.empty()) {
      CssStyle inlineStyle = CssParser::parseInlineStyle(styleAttr);
      cssStyle.applyOver(inlineStyle);
    }
  }

  // Browser default sizes the engine has to supply itself: <small>/<big> are inline
  // elements with no author rule, and per-word runs are a later milestone, so they
  // matter through the whole-block heuristic below. Only added when CSS did not
  // already size the element.
  if (!cssStyle.hasFontSize()) {
    if (strcmp(name, "small") == 0) {
      cssStyle.fontSize = CssLength(0.83f, CssUnit::Em);
      cssStyle.defined.fontSize = 1;
    } else if (strcmp(name, "big") == 0) {
      cssStyle.fontSize = CssLength(1.25f, CssUnit::Em);
      cssStyle.defined.fontSize = 1;
    }
  }

  // ::first-letter is stored by the parser and resolved here only when the stylesheet has such
  // rules; applying it needs the drop-cap layout of a later milestone. Resetting per block keeps
  // the value tied to the block that owns it.
  if (isHeaderOrBlock(name)) {
    const auto elementDepth = static_cast<size_t>(self->depth);
    const size_t ancestorCount = elementDepth < MAX_CSS_ANCESTORS ? elementDepth : 0;
    if (self->cssParser && self->cssParser->hasFirstLetterRules()) {
      self->firstLetterStyle =
          self->cssParser->resolveStyle(name, classAttr, idAttr, self->cssAncestors.data(), ancestorCount, true);
    } else {
      self->firstLetterStyle = CssStyle{};
    }
  }

  // white-space: the HTML <pre> element implies preservation unless CSS overrides it, and the
  // value inherits. Only effective changes are pushed so the bounded stack tracks boundaries.
  {
    const bool inherited = self->effectivePreserveWhitespace;
    bool preserve = inherited;
    if (cssStyle.hasPreserveWhitespace()) {
      preserve = cssStyle.preserveWhitespace;
    } else if (strcmp(name, "pre") == 0) {
      preserve = true;
      cssStyle.preserveWhitespace = true;
      cssStyle.defined.preserveWhitespace = 1;
    }
    if (preserve != inherited) {
      if (self->whitespaceStackSize < MAX_WHITESPACE_FRAMES) {
        self->whitespaceStack[self->whitespaceStackSize++] = {self->depth, preserve};
        self->effectivePreserveWhitespace = preserve;
      } else {
        // Pathologically deep nesting: keep the parent's value rather than leaking this one.
        LOG_DBG("EHP", "white-space stack full at depth %d; ignoring change", self->depth);
      }
    }
  }

  // HTML hidden attribute overrides CSS display.
  if (hasHiddenAttr) {
    cssStyle.display = CssDisplay::None;
    cssStyle.defined.display = 1;
  }

  // HTML dir attribute overrides CSS direction (case-insensitive per HTML spec)
  if (!dirAttr.empty()) {
    if (strcasecmp(dirAttr.c_str(), "rtl") == 0) {
      cssStyle.direction = CssTextDirection::Rtl;
      cssStyle.defined.direction = 1;
    } else if (strcasecmp(dirAttr.c_str(), "ltr") == 0) {
      cssStyle.direction = CssTextDirection::Ltr;
      cssStyle.defined.direction = 1;
    }
  }

  // Direction is inherited in HTML/CSS. If this element does not define one, carry
  // the currently active inherited direction into its computed style.
  if (!cssStyle.hasDirection() && self->effectiveDirectionDefined) {
    cssStyle.direction = self->effectiveDirection;
    cssStyle.defined.direction = 1;
  }

  // Resolve explicit `font-weight: inherit` / `font-style: inherit` after the cascade and
  // before this element (or its table-cell path below) changes the active style. The parent's
  // emphasis is whatever is already in effect here: the block style, the inline stack, or a
  // still-open <b>/<i>/<strong>/<em> tracked by the depth watermarks.
  switch (cssStyle.fontWeight) {
    case CssFontWeight::Normal:
    case CssFontWeight::Bold:
      break;
    case CssFontWeight::Inherit:
      cssStyle.fontWeight =
          (self->effectiveBold || self->boldUntilDepth < self->depth) ? CssFontWeight::Bold : CssFontWeight::Normal;
      break;
  }
  switch (cssStyle.fontStyle) {
    case CssFontStyle::Normal:
    case CssFontStyle::Italic:
      break;
    case CssFontStyle::Inherit:
      cssStyle.fontStyle =
          (self->effectiveItalic || self->italicUntilDepth < self->depth) ? CssFontStyle::Italic : CssFontStyle::Normal;
      break;
  }

  // Skip elements with display:none before all fast paths (tables, links, etc.).
  if (cssStyle.hasDisplay() && cssStyle.display == CssDisplay::None) {
    self->skipUntilDepth = self->depth;
    self->depth += 1;
    return;
  }

  // Buffer one simple row; oversized rows fall back to full-width flow.
  if (strcmp(name, "table") == 0) {
    // Flatten nested content without allocating a recursive row buffer.
    if (self->tableDepth > 0) {
      if (self->tableDepth == 1 && self->insideTableCell && self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
      }
      self->nextWordContinues = false;
      self->tableDepth += 1;
      self->depth += 1;
      return;
    }

    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
    }
    if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) {
      self->makePages();
      if (self->hasFailed()) return;
      self->currentTextBlock.reset();
    }
    self->flushPendingAnchor();
    if (self->hasFailed()) return;
    self->pushTableTextStyleEntry(cssStyle);
    self->tableDepth = 1;
    self->insideTableCell = false;
    self->tableRowStacked = false;
    self->tableRowRtl = cssStyle.hasDirection() && cssStyle.direction == CssTextDirection::Rtl;
    self->tableRowsSpannedRemaining = 0;
    self->tableCellTextBytes = 0;
    self->tableRowCells.clear();
    self->tableRowCells.reserve(MAX_GRID_TABLE_COLUMNS);
    self->depth += 1;
    return;
  }

  if (self->tableDepth == 1 && strcmp(name, "tr") == 0) {
    self->finishTableRow();
    if (self->hasFailed()) return;
    if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) {
      // Text before the first row is typically a <caption>.
      self->makePages();
      if (self->hasFailed()) return;
    }
    self->currentTextBlock.reset();
    self->tableRowStacked = self->tableRowsSpannedRemaining > 0;
    self->tableRowRtl = cssStyle.hasDirection() && cssStyle.direction == CssTextDirection::Rtl;
    if (self->tableRowsSpannedRemaining != UINT16_MAX && self->tableRowsSpannedRemaining > 0) {
      self->tableRowsSpannedRemaining--;
    }
    self->pushTableTextStyleEntry(cssStyle);
    self->depth += 1;
    return;
  }

  if (self->tableDepth == 1 && (strcmp(name, "td") == 0 || strcmp(name, "th") == 0)) {
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
    }
    self->closeTableCell();
    if (self->hasFailed()) return;
    if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) {
      self->makePages();
      if (self->hasFailed()) return;
    }
    self->currentTextBlock.reset();

    const uint16_t columnSpan = parseTableSpan(getAttribute(atts, "colspan"));
    const uint16_t rowSpan = parseTableSpan(getAttribute(atts, "rowspan"));
    if (columnSpan > 1 || rowSpan > 1) {
      self->fallbackTableRowToStacked();
      if (self->hasFailed()) return;
    }
    if (rowSpan > 1) {
      const uint16_t remaining = rowSpan == UINT16_MAX ? UINT16_MAX : static_cast<uint16_t>(rowSpan - 1);
      self->tableRowsSpannedRemaining = std::max(self->tableRowsSpannedRemaining, remaining);
    }

    auto tableCellBlockStyle = BlockStyle();
    tableCellBlockStyle.textAlignDefined = true;
    tableCellBlockStyle.alignment =
        cssStyle.hasTextAlign()
            ? cssStyle.textAlign
            : (self->effectiveTextAlignDefined
                   ? self->effectiveTextAlign
                   : (cssStyle.hasDirection() && cssStyle.direction == CssTextDirection::Rtl ? CssTextAlign::Right
                                                                                             : CssTextAlign::Left));
    if (cssStyle.hasDirection()) {
      tableCellBlockStyle.directionDefined = true;
      tableCellBlockStyle.isRtl = cssStyle.direction == CssTextDirection::Rtl;
    }

    self->currentTextBlock = makeUniqueNoThrow<ParsedText>(
        self->extraParagraphSpacing, self->firstLineIndent, self->blockHyphenationEnabled(), self->focusReadingEnabled,
        tableCellBlockStyle, self->collectTouchLinks, self->paragraphIndentSpaces, self->firstLineIndentPx);
    if (!self->currentTextBlock) {
      LOG_ERR("EHP", "OOM: table cell");
      self->failAllocation("table cell");
      return;
    }
    self->insideTableCell = true;
    self->tableCellTextBytes = 0;
    self->wordsExtractedInBlock = 0;
    self->flushPendingAnchor();
    if (self->hasFailed()) return;
    self->pushTableTextStyleEntry(cssStyle);

    if (strcmp(name, "th") == 0 && (!cssStyle.hasFontWeight() || cssStyle.fontWeight == CssFontWeight::Bold)) {
      self->boldUntilDepth = std::min(self->boldUntilDepth, self->depth);
    }

    self->depth += 1;
    return;
  }

  if (self->tableDepth >= 1 && strcmp(name, "hr") == 0) {
    self->depth += 1;
    return;
  }

  if (self->tableDepth >= 1 && self->insideTableCell && isHeaderOrBlock(name)) {
    // Collapse block markup inside a cell to a word boundary.
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
    }
    self->nextWordContinues = false;
    self->depth += 1;
    return;
  }

  if (self->tableDepth >= 1 && self->insideTableCell && matches(name, IMAGE_TAGS, std::size(IMAGE_TAGS))) {
    // Preserve alt text without allocating an image framebuffer in the row.
    const char* alt = getAttribute(atts, "alt");
    if (alt && alt[0] != '\0') {
      self->syntheticCharacterData = true;
      self->characterData(userData, alt, strlen(alt));
      if (self->hasFailed()) return;
      self->syntheticCharacterData = false;
    }
    self->skipUntilDepth = self->depth;
    self->depth += 1;
    return;
  }

  if (matches(name, IMAGE_TAGS, std::size(IMAGE_TAGS))) {
    std::string src;
    std::string alt;
    if (atts != nullptr) {
      for (int i = 0; atts[i]; i += 2) {
        if (strcmp(atts[i], "src") == 0) {
          src = atts[i + 1];
        } else if (src.empty() && (strcmp(atts[i], "href") == 0 || strcmp(atts[i], "xlink:href") == 0)) {
          src = atts[i + 1];
        } else if (strcmp(atts[i], "alt") == 0) {
          alt = atts[i + 1];
        }
      }

      const size_t fragmentPos = src.find('#');
      if (fragmentPos != std::string::npos) {
        src.resize(fragmentPos);
      }

      // imageRendering: 0=display, 1=placeholder (alt text only), 2=suppress entirely
      if (self->imageRendering == 2) {
        self->skipUntilDepth = self->depth;
        self->depth += 1;
        return;
      }

      if (!src.empty() && self->imageRendering != 1) {
        LOG_DBG("EHP", "Found image: src=%s", src.c_str());

        {
          // Resolve the image path relative to the HTML file
          std::string resolvedPath = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(self->contentBase + src));

          // Read the entry's first bytes before deciding anything. They carry both
          // the dimensions AND the real format, and an EPUB may name an image
          // without an extension or with a misleading one — while the decoder
          // lookup is extension-based. Deciding on the href alone dropped those
          // images silently: no log, no placeholder, the picture just vanished.
          // The header therefore decides; the path extension is only the fallback.
          ImageDimensions dims = {0, 0};
          ImageDimsProbe headerProbe;
          self->epub->readItemContentsToStream(resolvedPath, headerProbe, 1024, /*allowEarlyStop=*/true);
          bool gotDimensions = headerProbe.getDimensions(dims);
          ImageDimsProbe::Format sniffedFormat = headerProbe.detectedFormat();

          if (!gotDimensions) {
            // Retry with the framebuffer lent as scratch when the heap cannot fit the
            // inflate window: a failed probe used to fall through to extracting the whole
            // image, which is seconds of SD work for a header we could parse in RAM.
            GfxRenderer::FrameBufferLoan probeLoan(self->renderer);
            ImageDimsProbe retryProbe;
            self->epub->readItemContentsToStream(resolvedPath, retryProbe, 1024, /*allowEarlyStop=*/true);
            gotDimensions = retryProbe.getDimensions(dims);
            if (gotDimensions) sniffedFormat = retryProbe.detectedFormat();
          }
          const char* sniffedExtension = ImageDimsProbe::extensionForFormat(sniffedFormat);
          const bool recognised = sniffedExtension != nullptr || ImageDecoderFactory::isFormatSupported(resolvedPath);

          if (!recognised) {
            LOG_ERR("EHP", "Unsupported image entry (neither JPEG/PNG/GIF content nor a known extension): %s",
                    resolvedPath.c_str());
          } else {
            // Create a unique filename for the cached image. Prefer the sniffed
            // format so the cached file always carries an extension the decoder
            // can act on, whatever the href said.
            std::string ext;
            if (sniffedExtension != nullptr) {
              ext = sniffedExtension;
            } else {
              const size_t extPos = resolvedPath.rfind('.');
              if (extPos != std::string::npos) {
                ext = resolvedPath.substr(extPos);
              }
            }
            std::string cachedImagePath = self->imageBasePath + std::to_string(self->imageCounter++) + ext;

            {
              if (!gotDimensions) {
                // No header within the stream (rare) — fall back to extracting the
                // whole image and probing the file. That can take seconds, so
                // surface the indexing popup first (single-shot per parser).
                if (self->popupFn && !self->imagePopupFired) {
                  self->imagePopupFired = true;
                  self->popupFn();
                }
                bool extractSuccess = false;
                {
                  // Same 32 KB inflate window as the probe; the popup is already up, so the
                  // buffer this may blank is not holding a page the reader still needs.
                  GfxRenderer::FrameBufferLoan extractLoan(self->renderer);
                  extractSuccess = self->epub->extractItemToFile(resolvedPath, cachedImagePath);
                }
                if (extractSuccess) {
                  // Retry to absorb SD-card sync latency on slow cards, and to close
                  // the silent-drop bug where a single getDimensions failure was fatal.
                  ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(cachedImagePath);
                  for (int attempt = 0; attempt < 3 && !gotDimensions; attempt++) {
                    if (attempt > 0) {
                      delay(50);  // Give a slow SD card time to finish syncing before retrying
                    }
                    gotDimensions = decoder && decoder->getDimensions(cachedImagePath, dims);
                  }
                } else {
                  LOG_ERR("EHP", "Failed to extract image");
                }
              }

              if (gotDimensions) {
                LOG_DBG("EHP", "Image dimensions: %dx%d", dims.width, dims.height);

                int displayWidth = 0;
                int displayHeight = 0;
                const float emSize = static_cast<float>(self->renderer.getFontAscenderSize(self->fontId));
                const CssStyle& imgStyle = cssStyle;
                const bool hasCssHeight = imgStyle.hasImageHeight();
                const bool hasCssWidth = imgStyle.hasImageWidth();

                // Compute effective container width for percentage-based image sizes.
                // If the image is inside a block with horizontal margins/padding (e.g.
                // <div style="margin: 1em 40%">), percentage widths like width:100%
                // should resolve against the container width, not the full viewport.
                int containerWidth = self->viewportWidth;
                if (self->currentTextBlock) {
                  const int inset = self->currentTextBlock->getBlockStyle().totalHorizontalInset();
                  if (inset > 0 && inset < self->viewportWidth) {
                    containerWidth = self->viewportWidth - inset;
                  }
                }

                if (hasCssHeight && hasCssWidth && dims.width > 0 && dims.height > 0) {
                  // Both CSS height and width set: resolve both, then clamp to viewport preserving requested ratio
                  displayHeight = static_cast<int>(
                      imgStyle.imageHeight.toPixels(emSize, static_cast<float>(self->viewportHeight)) + 0.5f);
                  displayWidth =
                      static_cast<int>(imgStyle.imageWidth.toPixels(emSize, static_cast<float>(containerWidth)) + 0.5f);
                  if (displayHeight < 1) displayHeight = 1;
                  if (displayWidth < 1) displayWidth = 1;
                  if (displayWidth > containerWidth || displayHeight > self->viewportHeight) {
                    float scaleX =
                        (displayWidth > containerWidth) ? static_cast<float>(containerWidth) / displayWidth : 1.0f;
                    float scaleY = (displayHeight > self->viewportHeight)
                                       ? static_cast<float>(self->viewportHeight) / displayHeight
                                       : 1.0f;
                    float scale = (scaleX < scaleY) ? scaleX : scaleY;
                    displayWidth = static_cast<int>(displayWidth * scale + 0.5f);
                    displayHeight = static_cast<int>(displayHeight * scale + 0.5f);
                    if (displayWidth < 1) displayWidth = 1;
                    if (displayHeight < 1) displayHeight = 1;
                  }
                  LOG_DBG("EHP", "Display size from CSS height+width: %dx%d", displayWidth, displayHeight);
                } else if (hasCssHeight && !hasCssWidth && dims.width > 0 && dims.height > 0) {
                  // Use CSS height (resolve % against viewport height) and derive width from aspect ratio
                  displayHeight = static_cast<int>(
                      imgStyle.imageHeight.toPixels(emSize, static_cast<float>(self->viewportHeight)) + 0.5f);
                  if (displayHeight < 1) displayHeight = 1;
                  displayWidth =
                      static_cast<int>(displayHeight * (static_cast<float>(dims.width) / dims.height) + 0.5f);
                  if (displayHeight > self->viewportHeight) {
                    displayHeight = self->viewportHeight;
                    // Rescale width to preserve aspect ratio when height is clamped
                    displayWidth =
                        static_cast<int>(displayHeight * (static_cast<float>(dims.width) / dims.height) + 0.5f);
                    if (displayWidth < 1) displayWidth = 1;
                  }
                  if (displayWidth > containerWidth) {
                    displayWidth = containerWidth;
                    // Rescale height to preserve aspect ratio when width is clamped
                    displayHeight =
                        static_cast<int>(displayWidth * (static_cast<float>(dims.height) / dims.width) + 0.5f);
                    if (displayHeight < 1) displayHeight = 1;
                  }
                  if (displayWidth < 1) displayWidth = 1;
                  LOG_DBG("EHP", "Display size from CSS height: %dx%d", displayWidth, displayHeight);
                } else if (hasCssWidth && !hasCssHeight && dims.width > 0 && dims.height > 0) {
                  // Use CSS width (resolve % against container width) and derive height from aspect ratio
                  displayWidth =
                      static_cast<int>(imgStyle.imageWidth.toPixels(emSize, static_cast<float>(containerWidth)) + 0.5f);
                  if (displayWidth > containerWidth) displayWidth = containerWidth;
                  if (displayWidth < 1) displayWidth = 1;
                  displayHeight =
                      static_cast<int>(displayWidth * (static_cast<float>(dims.height) / dims.width) + 0.5f);
                  if (displayHeight > self->viewportHeight) {
                    displayHeight = self->viewportHeight;
                    // Rescale width to preserve aspect ratio when height is clamped
                    displayWidth =
                        static_cast<int>(displayHeight * (static_cast<float>(dims.width) / dims.height) + 0.5f);
                    if (displayWidth < 1) displayWidth = 1;
                  }
                  if (displayHeight < 1) displayHeight = 1;
                  LOG_DBG("EHP", "Display size from CSS width: %dx%d", displayWidth, displayHeight);
                } else {
                  // Scale to fit container while maintaining aspect ratio
                  int maxWidth = containerWidth;
                  int maxHeight = self->viewportHeight;
                  float scaleX = (dims.width > maxWidth) ? (float)maxWidth / dims.width : 1.0f;
                  float scaleY = (dims.height > maxHeight) ? (float)maxHeight / dims.height : 1.0f;
                  float scale = (scaleX < scaleY) ? scaleX : scaleY;
                  if (scale > 1.0f) scale = 1.0f;

                  displayWidth = (int)(dims.width * scale);
                  displayHeight = (int)(dims.height * scale);
                  LOG_DBG("EHP", "Display size: %dx%d (scale %.2f)", displayWidth, displayHeight, scale);
                }

                // Flush any pending text block so it appears before the image
                if (self->partWordBufferIndex > 0) {
                  self->flushPartWordBuffer();
                  if (self->hasFailed()) return;
                }
                if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) {
                  const BlockStyle parentBlockStyle = self->currentTextBlock->getBlockStyle();
                  self->startNewTextBlock(parentBlockStyle);
                  if (self->hasFailed()) return;
                }

                // Apply vertical margins from the container to the image.
                // Top margin lives on the empty text block (deposited via vertical merge
                // in startNewTextBlock). Bottom margin was stripped by withoutBottom() for
                // deferred application at element close, so read it from the stack.
                int16_t imageMarginTop = 0;
                int16_t imageMarginBottom = 0;
                if (self->currentTextBlock && self->currentTextBlock->isEmpty()) {
                  const auto& bs = self->currentTextBlock->getBlockStyle();
                  imageMarginTop = bs.topInset();
                  if (self->blockStyleStack.size() > 1) {
                    imageMarginBottom = self->blockStyleStack.back().bottomInset();
                  }
                }

                // A figure inside a block with page-break-before starts a page.
                self->applyPendingPageBreak();
                if (self->hasFailed()) return;

                // Create page for image - only break if image won't fit remaining space
                if (self->currentPage && !self->currentPage->elements.empty() &&
                    (self->currentPageNextY + imageMarginTop + displayHeight + imageMarginBottom >
                     self->viewportHeight)) {
                  self->completeCurrentPage(true);
                  if (self->hasFailed()) return;
                  self->completedPageCount++;
                  if (!self->allocatePage()) return;
                } else if (!self->currentPage) {
                  if (!self->allocatePage()) return;
                }

                // Apply top margin from container block. Clamp it so the image never
                // overflows the page bottom: a full-viewport-height image leaves no room
                // for the margin, and the break above only fires on non-empty pages, so a
                // fresh page would otherwise place the image at y=marginTop and run
                // marginTop pixels past viewportHeight. A large bottom reserve (status
                // bar / big screen margin) absorbs that overflow silently, but with a
                // thin reserve it crosses the physical screen edge and fails
                // ImageBlock::render's bounds check, dropping the image entirely.
                if (self->currentPageNextY + imageMarginTop + displayHeight > self->viewportHeight) {
                  const int room = self->viewportHeight - displayHeight - self->currentPageNextY;
                  imageMarginTop = static_cast<int16_t>(room > 0 ? room : 0);
                }
                self->currentPageNextY += imageMarginTop;

                // Create ImageBlock and add to page
                auto imageBlock =
                    makeUniqueNoThrow<ImageBlock>(cachedImagePath, resolvedPath, displayWidth, displayHeight);
                if (!imageBlock) {
                  LOG_ERR("EHP", "Failed to create ImageBlock");
                  self->failAllocation("image block");
                  return;
                }
                int xPos = (self->viewportWidth - displayWidth) / 2;
                auto pageImage = makeUniqueNoThrow<PageImage>(std::move(imageBlock), xPos, self->currentPageNextY);
                if (!pageImage) {
                  LOG_ERR("EHP", "Failed to create PageImage");
                  self->failAllocation("PageImage");
                  return;
                }
                self->currentPage->elements.push_back(std::move(pageImage));
                self->setCurrentPageVisibleOffset(self->visibleTextOffset);
                self->currentPageNextY += displayHeight + imageMarginBottom;
                // The figure is what the heading was waiting for.
                self->keepWithNextLines = 0;

                // The image consumed the empty block's accumulated vertical spacing.
                // Reset the block so the Vertical merge in startNewTextBlock doesn't
                // re-apply the same margins to the next text paragraph.
                if (self->currentTextBlock && self->currentTextBlock->isEmpty()) {
                  BlockStyle resetStyle;
                  resetStyle.alignment = (self->paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                                             ? CssTextAlign::Justify
                                             : static_cast<CssTextAlign>(self->paragraphAlignment);
                  self->currentTextBlock->setBlockStyle(resetStyle);
                }

                self->depth += 1;
                return;
              } else {
                LOG_ERR("EHP", "Failed to get image dimensions");
                Storage.remove(cachedImagePath.c_str());
              }
            }
          }  // isFormatSupported
        }
      }

      // Fallback to alt text if image processing fails
      if (!alt.empty()) {
        alt = "[Image: " + alt + "]";
        self->startNewTextBlock(self->blockStyleStack.back()
                                    .getCombinedBlockStyle(centeredBlockStyle, BlockStyle::CombineAxis::Horizontal)
                                    .withoutBottom());
        if (self->hasFailed()) return;
        self->italicUntilDepth = std::min(self->italicUntilDepth, self->depth);
        self->depth += 1;
        self->syntheticCharacterData = true;
        self->characterData(userData, alt.c_str(), alt.length());
        if (self->hasFailed()) return;
        self->syntheticCharacterData = false;
        // Skip any child content (skip until parent as we pre-advanced depth above)
        self->skipUntilDepth = self->depth - 1;
        return;
      }

      // No alt text, skip
      self->skipUntilDepth = self->depth;
      self->depth += 1;
      return;
    }
  }

  // Ruby tag handling
  if (strcmp(name, "ruby") == 0) {
    // <ruby> is an inline element: a base that follows text with no whitespace between them
    // continues the same visual word, exactly like <b>/<i> handling in endElement().
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
      self->nextWordContinues = true;
    }
    self->inRuby = true;
    self->rubyStartWordIndex = self->currentTextBlock ? static_cast<int>(self->currentTextBlock->size()) : 0;
    self->rubyTextBuffer.clear();
    self->depth += 1;
    return;
  }
  if (strcmp(name, "rt") == 0) {
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
    }
    self->collectingRubyText = true;
    self->depth += 1;
    return;
  }

  if (VisibleTextUtils::isNonVisibleElement(name)) {
    // start skip
    self->skipUntilDepth = self->depth;
    self->depth += 1;
    return;
  }

  // Skip blocks with role="doc-pagebreak" and epub:type="pagebreak"
  if (atts != nullptr) {
    for (int i = 0; atts[i]; i += 2) {
      if (strcmp(atts[i], "role") == 0 && strcmp(atts[i + 1], "doc-pagebreak") == 0 ||
          strcmp(atts[i], "epub:type") == 0 && strcmp(atts[i + 1], "pagebreak") == 0) {
        self->skipUntilDepth = self->depth;
        self->depth += 1;
        return;
      }
    }
  }

  // Detect internal <a href="..."> links (footnotes, cross-references)
  // Note: <aside epub:type="footnote"> elements are rendered as normal content
  // without special handling. Links pointing to them are collected as footnotes.
  if (strcmp(name, "a") == 0) {
    const char* href = getAttribute(atts, "href");

    bool isInternalLink = isInternalEpubLink(href);

    // Special case: javascript:void(0) links with data attributes
    // Example: <a href="javascript:void(0)"
    // data-xyz="{&quot;name&quot;:&quot;OPS/ch2.xhtml&quot;,&quot;frag&quot;:&quot;id46&quot;}">
    if (href && strncmp(href, "javascript:", 11) == 0) {
      isInternalLink = false;
      // TODO: Parse data-* attributes to extract actual href
    }

    if (isInternalLink) {
      // Footnote indices are block-relative, so linked rows use ordinary flow.
      if (self->tableDepth >= 1 && self->insideTableCell && !self->tableRowStacked) {
        self->fallbackTableRowToStacked();
        if (self->hasFailed()) return;
      }

      // Flush buffer before style change
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
        self->nextWordContinues = true;
      }
      self->insideFootnoteLink = true;
      self->footnoteLinkDepth = self->depth;
      self->currentFootnoteLinkId = self->currentTextBlock ? self->currentTextBlock->addLinkTarget(href) : 0;
      self->currentFootnote.href[0] = '\0';
      if (strnlen(href, sizeof(self->currentFootnote.href)) < sizeof(self->currentFootnote.href)) {
        strcpy(self->currentFootnote.href, href);
      }
      self->currentFootnote.number[0] = '\0';
      self->currentFootnoteLinkTextLen = 0;

      // Apply underline style to visually indicate the link.
      StyleStackEntry entry;
      entry.depth = self->depth;
      entry.hasTextDecoration = true;
      entry.textDecoration = CssTextDecoration::Underline;
      applyDirectionToEntry(entry, cssStyle);
      applyVerticalAlignToEntry(entry, cssStyle);
      self->inlineStyleStack.push_back(entry);
      self->updateEffectiveInlineStyle();

      // Skip CSS resolution — we already handled styling for this <a> tag
      self->depth += 1;
      return;
    }
  }

  const float emSize = static_cast<float>(self->renderer.getFontAscenderSize(self->fontId));
  auto userAlignmentBlockStyle = BlockStyle::fromCssStyle(
      cssStyle, emSize, static_cast<CssTextAlign>(self->paragraphAlignment), self->viewportWidth);
  // Block-level font-size (layout milestone M2). Inline elements that do not open a
  // block ignore this helper; their whole-block case is the InlineSizeState branch.
  self->applyBlockFontScale(userAlignmentBlockStyle, cssStyle, name);
  // An inline element that only changes size keeps the block's face at block level and
  // gets a per-word run instead (layout milestone M5b).
  self->beginInlineFontRun(name, cssStyle);
  if (cssStyle.hasPreserveWhitespace() && cssStyle.preserveWhitespace) {
    // A preserved block carries its own indentation; a first-line indent would shift it.
    userAlignmentBlockStyle.textIndentDefined = true;
    userAlignmentBlockStyle.textIndent = 0;
  }

  if (strcmp(name, "hr") == 0) {
    auto hrBlockStyle = BlockStyle::fromCssStyle(cssStyle, emSize, CssTextAlign::Left, self->viewportWidth);
    if (!self->embeddedStyle) {
      hrBlockStyle.marginLeft = 0;
      hrBlockStyle.marginRight = 0;
      hrBlockStyle.marginTop = 0;
      hrBlockStyle.marginBottom = 0;
      hrBlockStyle.paddingLeft = 0;
      hrBlockStyle.paddingRight = 0;
      hrBlockStyle.paddingTop = 0;
      hrBlockStyle.paddingBottom = 0;
      hrBlockStyle.textIndentDefined = false;
      hrBlockStyle.textIndent = 0;
    }
    self->emitHorizontalRule(hrBlockStyle);
    if (self->hasFailed()) return;
    self->depth += 1;
    return;
  }

  if (matches(name, HEADER_TAGS, std::size(HEADER_TAGS))) {
    // Text running straight into a block ("text<h3>...") is still in the part-word
    // buffer; flush it into the block it belongs to before that block is replaced.
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
    }
    self->currentCssStyle = cssStyle;
    // The design's chapter headings are left-aligned (the mock's h2 has no
    // text-center); centered was the old default. A book that declares its
    // own alignment still wins below.
    auto headerBlockStyle = BlockStyle::fromCssStyle(cssStyle, emSize, CssTextAlign::Left, self->viewportWidth);
    self->applyBlockFontScale(headerBlockStyle, cssStyle, name);
    headerBlockStyle.textAlignDefined = true;
    if (self->embeddedStyle && cssStyle.hasTextAlign()) {
      headerBlockStyle.alignment = cssStyle.textAlign;
    }
    headerBlockStyle.keepWithNext = true;
    const auto accumulated =
        self->blockStyleStack.back().getCombinedBlockStyle(headerBlockStyle, BlockStyle::CombineAxis::Horizontal);
    // Mark the heading before the block opens so its own text is not hyphenated.
    self->headingDepth = std::min(self->headingDepth, self->depth);
    // The break belongs to this heading only: the stack entry must not re-arm it for
    // blocks that restart from it.
    auto stackEntry = accumulated;
    stackEntry.pageBreakBefore = false;
    self->requestDropCap(self->firstLetterStyle, accumulated.fontScale);
    self->blockStyleStack.push_back(stackEntry);
    self->startNewTextBlock(accumulated.withoutBottom());
    if (self->hasFailed()) return;
    self->boldUntilDepth = std::min(self->boldUntilDepth, self->depth);
    self->updateEffectiveInlineStyle();
  } else if (matches(name, BLOCK_TAGS, std::size(BLOCK_TAGS))) {
    if (strcmp(name, "br") == 0) {
      if (self->partWordBufferIndex > 0) {
        // flush word preceding <br/> to currentTextBlock before calling startNewTextBlock
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
      }
      // A <br> after text is a line break: start the next block with the container's
      // vertical margins stripped, matching browsers, which never apply paragraph
      // margins at a <br>. This is what keeps <br>-per-paragraph books (common CJK
      // web-novel formatting) from re-adding container spacing at every paragraph
      // and collapsing page capacity.
      // A <br> on an empty block (consecutive <br>s, or a standalone <br> between
      // blocks) is a scene-break separator: keep the container margins so deposited
      // vertical spacing survives. Either way the block is tagged so that if it
      // stays empty, startNewTextBlock injects a full line-height gap when the next
      // block opens; once text follows the tag is inert.
      // Style comes from the block style stack, not the current block, so a closed
      // element's style can't leak through (#2679).
      BlockStyle brStyle = self->blockStyleStack.back();
      if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) {
        brStyle = brStyle.withoutTop().withoutBottom();
      }
      brStyle.fromBrElement = true;
      self->startNewTextBlock(brStyle);
      if (self->hasFailed()) return;
    } else {
      // Flush pending text before the new block, as the header and <br/> branches do;
      // otherwise inline text immediately before <p>/<div> is attached to the new block.
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
      }
      self->currentCssStyle = cssStyle;
      const auto accumulated = self->blockStyleStack.back().getCombinedBlockStyle(userAlignmentBlockStyle,
                                                                                  BlockStyle::CombineAxis::Horizontal);
      auto stackEntry = accumulated;
      stackEntry.pageBreakBefore = false;
      self->requestDropCap(self->firstLetterStyle, accumulated.fontScale);
      self->blockStyleStack.push_back(stackEntry);
      self->startNewTextBlock(accumulated.withoutBottom());
      if (self->hasFailed()) return;
      if (!self->currentTextBlock) {
        // OOM: layoutOom is latched; bail before the <li> marker path below
        // dereferences the missing block. parseStep() fails the build.
        return;
      }
      self->updateEffectiveInlineStyle();

      if (strcmp(name, "li") == 0) {
        // Innermost open <ul>/<ol> (if any) decides whether this item gets a bullet,
        // a number, or no marker at all (list-style-type: none). A malformed <li>
        // with no enclosing list falls back to the plain bullet.
        if (!self->listStack.empty() && self->listStack.back().styleNone) {
          // No marker: leave the block empty so it behaves like a normal paragraph.
        } else if (!self->listStack.empty() && self->listStack.back().ordered) {
          self->listStack.back().counter += 1;
          char marker[16];
          snprintf(marker, sizeof(marker), "%d.", self->listStack.back().counter);
          self->currentTextBlock->addWord(marker, EpdFontFamily::REGULAR, false, false, self->visibleTextOffset);
          self->listItemBulletOnly = true;
        } else {
          self->currentTextBlock->addWord("\xe2\x80\xa2", EpdFontFamily::REGULAR, false, false,
                                          self->visibleTextOffset);
          self->listItemBulletOnly = true;
        }
      } else if (strcmp(name, "ul") == 0 || strcmp(name, "ol") == 0) {
        // <ul>/<ol> container accumulation: pushing the block-style stack here includes
        // the container's own margin/padding in the inset children combine with, so a
        // hanging text-indent on <li><p> children keeps the first line on the page.
        ChapterHtmlSlimParser::ListContext ctx;
        ctx.ordered = strcmp(name, "ol") == 0;
        ctx.styleNone = cssStyle.hasListStyleType() && cssStyle.listStyleType == CssListStyleType::None;
        ctx.depth = self->depth;
        self->listStack.push_back(ctx);
      }
    }
  } else if (matches(name, UNDERLINE_TAGS, std::size(UNDERLINE_TAGS))) {
    // Flush buffer before style change so preceding text gets current style
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
      self->nextWordContinues = true;
    }
    self->pushDecorationStyleEntry(CssTextDecoration::Underline, cssStyle);
  } else if (matches(name, LINETHROUGH_TAGS, std::size(LINETHROUGH_TAGS))) {
    // Flush buffer before style change so preceding text gets current style
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
      self->nextWordContinues = true;
    }
    self->pushDecorationStyleEntry(CssTextDecoration::LineThrough, cssStyle);
  } else if (matches(name, BOLD_TAGS, std::size(BOLD_TAGS))) {
    // Flush buffer before style change so preceding text gets current style
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
      self->nextWordContinues = true;
    }
    self->boldUntilDepth = std::min(self->boldUntilDepth, self->depth);
    // Push inline style entry for bold tag
    StyleStackEntry entry;
    entry.depth = self->depth;  // Track depth for matching pop
    entry.hasBold = true;
    entry.bold = true;
    if (cssStyle.hasFontStyle()) {
      entry.hasItalic = true;
      entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
    }
    applyTextDecorationToEntry(entry, cssStyle);
    applyDirectionToEntry(entry, cssStyle);
    self->inlineStyleStack.push_back(entry);
    self->updateEffectiveInlineStyle();
  } else if (matches(name, ITALIC_TAGS, std::size(ITALIC_TAGS))) {
    // Flush buffer before style change so preceding text gets current style
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
      self->nextWordContinues = true;
    }
    self->italicUntilDepth = std::min(self->italicUntilDepth, self->depth);
    // Push inline style entry for italic tag
    StyleStackEntry entry;
    entry.depth = self->depth;  // Track depth for matching pop
    entry.hasItalic = true;
    entry.italic = true;
    if (cssStyle.hasFontWeight()) {
      entry.hasBold = true;
      entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
    }
    applyTextDecorationToEntry(entry, cssStyle);
    applyDirectionToEntry(entry, cssStyle);
    self->inlineStyleStack.push_back(entry);
    self->updateEffectiveInlineStyle();
  } else if (strcmp(name, "sup") == 0 || strcmp(name, "sub") == 0) {
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
      self->nextWordContinues = true;
    }
    StyleStackEntry entry;
    entry.depth = self->depth;
    if (strcmp(name, "sup") == 0) {
      entry.hasSup = true;
      entry.sup = true;
    } else {
      entry.hasSub = true;
      entry.sub = true;
    }
    self->inlineStyleStack.push_back(entry);
    self->updateEffectiveInlineStyle();
  } else if (strcmp(name, "span") == 0 || !isHeaderOrBlock(name)) {
    // Whole-block sizing (upstream 0305aaa6): a font-size span that opens an empty
    // block and holds all of its text sizes the block, e.g.
    // <p><span class="big">Chapter One</span></p>. Body text following the span
    // cancels it in characterData(), so the heuristic never touches ordinary text.
    if (cssStyle.hasFontSize() && self->tableDepth == 0 && self->partWordBufferIndex == 0 &&
        self->currentTextBlock && self->currentTextBlock->isEmpty() &&
        (!self->inlineSize.valid || self->inlineSize.open)) {
      const float base =
          self->inlineSize.valid ? self->inlineSize.scale : self->currentTextBlock->getBlockStyle().fontScale;
      self->inlineSize.scale =
          std::clamp(cssStyle.fontSize.unit == CssUnit::Rem ? cssStyle.fontSize.value
                                                           : base * cssStyle.fontSize.value,
                     MIN_BLOCK_FONT_SCALE, MAX_BLOCK_FONT_SCALE);
      if (!self->inlineSize.valid) self->inlineSize.depth = self->depth;
      self->inlineSize.valid = true;
      self->inlineSize.open = true;
    }
    // Handle span and other inline elements for CSS styling.
    const bool inheritedTableTextAlign = self->tableDepth >= 1 && cssStyle.hasTextAlign();
    if (cssStyle.hasFontWeight() || cssStyle.hasFontStyle() || cssStyle.hasTextDecoration() ||
        cssStyle.hasDirection() || cssStyle.hasVerticalAlign() || cssStyle.hasSmallCaps() ||
        inheritedTableTextAlign) {
      // Flush buffer before style change so preceding text gets current style
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
        self->nextWordContinues = true;
      }
      StyleStackEntry entry;
      entry.depth = self->depth;  // Track depth for matching pop
      if (cssStyle.hasFontWeight()) {
        entry.hasBold = true;
        entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
      }
      if (cssStyle.hasFontStyle()) {
        entry.hasItalic = true;
        entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
      }
      // font-variant does not change metrics, but it must still open an entry: it is the
      // only signal the word run gets for shrinking into capitals.
      if (cssStyle.hasSmallCaps()) {
        entry.hasSmallCaps = true;
        entry.smallCaps = cssStyle.smallCaps;
      }
      applyTextDecorationToEntry(entry, cssStyle);
      applyDirectionToEntry(entry, cssStyle);
      entry.setsParagraphDirection = strcmp(name, "html") == 0 || strcmp(name, "body") == 0;
      if (inheritedTableTextAlign) {
        entry.hasTextAlign = true;
        entry.textAlign = cssStyle.textAlign;
      }
      applyVerticalAlignToEntry(entry, cssStyle);
      self->inlineStyleStack.push_back(entry);
      self->updateEffectiveInlineStyle();
    }
  }

  // Unprocessed tag, just increasing depth and continue forward
  self->depth += 1;
}

void XMLCALL ChapterHtmlSlimParser::characterData(void* userData, const XML_Char* s, const int len) {
  auto* self = static_cast<ChapterHtmlSlimParser*>(userData);
  if (!self->checkMemory()) return;
  const bool countVisibleOffsets = self->insideBody && self->nonVisibleTextDepth == 0 && !self->syntheticCharacterData;
  const uint32_t callbackVisibleOffset = self->visibleTextOffset;
  if (countVisibleOffsets) {
    const unsigned char* ptr = reinterpret_cast<const unsigned char*>(s);
    const unsigned char* end = ptr + len;
    while (ptr < end) {
      utf8NextCodepoint(&ptr);
      self->visibleTextOffset++;
    }
  }

  // Nested content needs an enclosing bounded cell collector.
  if (self->tableDepth > 1 && !self->insideTableCell) {
    return;
  }

  // Middle of skip
  if (self->skipUntilDepth < self->depth) {
    return;
  }

  // Text after the sizing span closes means the span was not the whole block, so the
  // block keeps its own font size and the span's words simply render at the reader
  // size until per-word runs land (layout milestone M5).
  if (self->inlineSize.valid && !self->inlineSize.open) {
    for (int i = 0; i < len; ++i) {
      if (!isWhitespace(s[i])) {
        self->inlineSize.valid = false;
        break;
      }
    }
  }

  // Collect ruby text instead of normal word processing.
  if (self->collectingRubyText) {
    self->rubyTextBuffer.append(s, len);
    return;
  }

  if (self->tableDepth == 1 && !self->insideTableCell) {
    bool onlyWhitespace = true;
    for (int i = 0; i < len; ++i) {
      if (!isWhitespace(s[i])) {
        onlyWhitespace = false;
        break;
      }
    }
    if (onlyWhitespace) {
      return;
    }
  }

  // Recreate flow storage for valid text (for example a caption) after a row.
  if (!self->currentTextBlock) {
    const BlockStyle flowStyle =
        self->blockStyleStack.empty() ? BlockStyle() : self->blockStyleStack.back().withoutBottom();
    self->currentTextBlock = makeUniqueNoThrow<ParsedText>(
        self->extraParagraphSpacing, self->firstLineIndent, self->blockHyphenationEnabled(), self->focusReadingEnabled,
        flowStyle, self->collectTouchLinks, self->paragraphIndentSpaces, self->firstLineIndentPx);
    if (!self->currentTextBlock) {
      LOG_ERR("EHP", "OOM: text block for character data");
      self->failAllocation("text block for character data");
      return;
    }
    self->wordsExtractedInBlock = 0;
  }

  // Collect footnote link display text (for the number label)
  // Skip whitespace and brackets to normalize noterefs like "[1]" → "1"
  if (self->insideFootnoteLink) {
    int start = 0;
    int end = len - 1;

    // Example input and output texts:
    // "     [  12  ]   " => "12"
    // "   turn to 256  " => "turn to 256"

    // Ignore leading whitespaces and left square brackets
    while (start < len && (isWhitespace(s[start]) || (s[start] == '['))) {
      ++start;
    }

    // Ignore trailing whitespaces and right square brackets
    while (end >= start && (isWhitespace(s[end]) || (s[end] == ']'))) {
      --end;
    }

    // Extract footnote link text
    for (int i = start; (self->currentFootnoteLinkTextLen < sizeof(self->currentFootnote.number) - 1) && (i <= end);
         ++i) {
      self->currentFootnote.number[self->currentFootnoteLinkTextLen++] = s[i];
    }
    self->currentFootnote.number[self->currentFootnoteLinkTextLen] = '\0';
  }

  uint32_t nextCodepointOffset = callbackVisibleOffset;
  for (int i = 0; i < len; i++) {
    // Only completed tokens are extracted; the pending UTF-8 word and last line
    // stay intact. Check inside the callback so a large text node cannot grow
    // the whole paragraph before yielding memory.
    if ((static_cast<uint8_t>(s[i]) & 0xC0) != 0x80) {
      self->softFlushTextBlock();
      if (self->hasFailed()) return;
    }
    const uint32_t codepointOffset = nextCodepointOffset;
    if (countVisibleOffsets && (static_cast<uint8_t>(s[i]) & 0xC0) != 0x80) {
      nextCodepointOffset++;
    }

    if (isWhitespace(s[i])) {
      if (self->effectivePreserveWhitespace) {
        // white-space: pre keeps the run verbatim; '\n' ends the line and spaces keep their
        // exact width (the run becomes one attached word token, see flushPreservedRun()).
        if (s[i] == '\r') continue;
        if (s[i] == '\n') {
          self->breakPreservedLine();
          if (self->hasFailed()) return;
          continue;
        }
        // No tab-stop model: XML/HTML conventionally expand a tab to four spaces.
        const int spaces = s[i] == '\t' ? 4 : 1;
        if (self->partWordBufferIndex + spaces >= MAX_WORD_SIZE) {
          self->flushPreservedRun();
          if (self->hasFailed()) return;
        }
        if (self->partWordBufferIndex == 0) self->partWordVisibleOffset = codepointOffset;
        for (int space = 0; space < spaces; ++space) {
          self->partWordBuffer[self->partWordBufferIndex++] = ' ';
        }
        continue;
      }
      // Currently looking at whitespace, if there's anything in the partWordBuffer, flush it
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
      }
      // Whitespace is a real word boundary — reset continuation state
      self->nextWordContinues = false;
      // Skip the whitespace char
      continue;
    }

    // Detect U+00A0 (non-breaking space, UTF-8: 0xC2 0xA0) or
    //        U+202F (narrow no-break space, UTF-8: 0xE2 0x80 0xAF).
    //
    // Both are rendered as a visible space but must never allow a line break around them.
    // We split the no-break space into its own word token and link the surrounding words
    // with continuation flags so the layout engine treats them as an indivisible group.
    //
    // Example: "200&#xA0;Quadratkilometer" or "200&#x202F;Quadratkilometer"
    //   Input bytes:  "200\xC2\xA0Quadratkilometer"  (or 0xE2 0x80 0xAF for U+202F)
    //   Tokens produced:
    //     [0] "200"               continues=false
    //     [1] " "                 continues=true   (attaches to "200", no gap)
    //     [2] "Quadratkilometer"  continues=true   (attaches to " ", no gap)
    //
    //   The continuation flags prevent the line-breaker from inserting a line break
    //   between "200" and "Quadratkilometer". However, "Quadratkilometer" is now a
    //   standalone word for hyphenation purposes, so Liang patterns can produce
    //   "200 Quadrat-" / "kilometer" instead of the unusable "200" / "Quadratkilometer".
    if (static_cast<uint8_t>(s[i]) == 0xC2 && i + 1 < len && static_cast<uint8_t>(s[i + 1]) == 0xA0) {
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
      }

      self->partWordBuffer[0] = ' ';
      self->partWordBuffer[1] = '\0';
      self->partWordBufferIndex = 1;
      self->partWordVisibleOffset = codepointOffset;
      self->nextWordContinues = true;  // Attach space to previous word (no break).
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;

      self->nextWordContinues = true;  // Next real word attaches to this space (no break).

      i++;  // Skip the second byte (0xA0)
      continue;
    }

    // U+202F (narrow no-break space) — identical logic to U+00A0 above.
    if (static_cast<uint8_t>(s[i]) == 0xE2 && i + 2 < len && static_cast<uint8_t>(s[i + 1]) == 0x80 &&
        static_cast<uint8_t>(s[i + 2]) == 0xAF) {
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
      }

      self->partWordBuffer[0] = ' ';
      self->partWordBuffer[1] = '\0';
      self->partWordBufferIndex = 1;
      self->partWordVisibleOffset = codepointOffset;
      self->nextWordContinues = true;
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;

      self->nextWordContinues = true;

      i += 2;  // Skip the remaining two bytes (0x80 0xAF)
      continue;
    }

    // Skip Zero Width No-Break Space / BOM (U+FEFF) = 0xEF 0xBB 0xBF
    const XML_Char FEFF_BYTE_1 = static_cast<XML_Char>(0xEF);
    const XML_Char FEFF_BYTE_2 = static_cast<XML_Char>(0xBB);
    const XML_Char FEFF_BYTE_3 = static_cast<XML_Char>(0xBF);

    if (s[i] == FEFF_BYTE_1) {
      // Check if the next two bytes complete the 3-byte sequence
      if ((i + 2 < len) && (s[i + 1] == FEFF_BYTE_2) && (s[i + 2] == FEFF_BYTE_3)) {
        // Sequence 0xEF 0xBB 0xBF found!
        i += 2;    // Skip the next two bytes
        continue;  // Move to the next iteration
      }
    }

    // If we're about to run out of space, then cut the word off and start a new one.
    // For CJK text (no spaces), this is the primary word-breaking mechanism.
    // We must avoid splitting multi-byte UTF-8 sequences across word boundaries,
    // otherwise the trailing bytes become orphaned continuation bytes that the
    // decoder can't interpret.
    if (self->partWordBufferIndex >= MAX_WORD_SIZE) {
      int safeLen = utf8SafeTruncateBuffer(self->partWordBuffer, self->partWordBufferIndex);

      if (safeLen < self->partWordBufferIndex && safeLen > 0) {
        // Incomplete UTF-8 sequence at the end — save it before flushing
        int overflow = self->partWordBufferIndex - safeLen;
        uint32_t overflowVisibleOffset = self->partWordVisibleOffset;
        const unsigned char* offsetPtr = reinterpret_cast<const unsigned char*>(self->partWordBuffer);
        const unsigned char* const safeEnd = offsetPtr + safeLen;
        while (offsetPtr < safeEnd) {
          utf8NextCodepoint(&offsetPtr);
          overflowVisibleOffset++;
        }
        char saved[4];
        for (int j = 0; j < overflow; j++) {
          saved[j] = self->partWordBuffer[safeLen + j];
        }
        self->partWordBufferIndex = safeLen;
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
        self->nextWordContinues = true;
        for (int j = 0; j < overflow; j++) {
          self->partWordBuffer[j] = saved[j];
        }
        self->partWordBufferIndex = overflow;
        self->partWordVisibleOffset = overflowVisibleOffset;
      } else {
        self->flushPartWordBuffer();
        if (self->hasFailed()) return;
        self->nextWordContinues = true;
      }
    }

    if (self->partWordBufferIndex == 0) {
      self->partWordVisibleOffset = codepointOffset;
    }
    self->partWordBuffer[self->partWordBufferIndex++] = s[i];
  }

  self->softFlushTextBlock();
}

void ChapterHtmlSlimParser::softFlushTextBlock() {
  if (hasFailed() || !currentTextBlock || inRuby || (insideTableCell && !tableRowStacked)) return;
  const size_t bounded = embeddedStyle ? TEXT_BLOCK_SOFT_FLUSH_WORDS_CONSTRAINED : TEXT_BLOCK_SOFT_FLUSH_WORDS;
  // On a PSRAM device the content window is not a typography rule: it is only the
  // resource guard for a block too large to hold in the pool. max() keeps the
  // no-PSRAM window as the floor, so a tiny free pool degrades to the old bounded
  // layout instead of aborting an allocation.
  const size_t threshold =
      layout_mem::unboundedLayoutEnabled() ? std::max(bounded, unboundedWordBudget_) : bounded;
  const size_t wordCount = currentTextBlock->size();
  if (wordCount <= threshold) return;
  LOG_DBG("EHP", "Text block soft flush (%u words)", static_cast<unsigned>(wordCount));
  const int inset = currentTextBlock->getBlockStyle().totalHorizontalInset();
  const uint16_t width = inset < viewportWidth ? static_cast<uint16_t>(viewportWidth - inset) : viewportWidth;
  if (!currentTextBlock->layoutAndExtractLines(
          renderer, fontId, width,
          [this](std::unique_ptr<TextBlock> line, const uint32_t offset, const bool paragraphFinal) {
            line->setParagraphIndex(currentBlockParagraphIndex);
            line->setParagraphFinal(paragraphFinal);
            return addLineToPage(std::move(line), offset);
          },
          false, characterSpacing, wordSpacingPercent)) {
    failAllocation("page layout");
  }
}

void XMLCALL ChapterHtmlSlimParser::defaultHandlerExpand(void* userData, const XML_Char* s, const int len) {
  if (!static_cast<ChapterHtmlSlimParser*>(userData)->checkMemory()) return;
  // Check if this looks like an entity reference (&...;)
  if (len >= 3 && s[0] == '&' && s[len - 1] == ';') {
    const char* utf8Value = lookupHtmlEntity(s, static_cast<size_t>(len));
    if (utf8Value != nullptr) {
      // Known entity: expand to its UTF-8 value
      characterData(userData, utf8Value, strlen(utf8Value));
      return;
    }
    // Unknown entity: preserve original &...; sequence
    characterData(userData, s, len);
    return;
  }
  // Not an entity we recognize - skip it
}

void XMLCALL ChapterHtmlSlimParser::endElement(void* userData, const XML_Char* name) {
  auto* self = static_cast<ChapterHtmlSlimParser*>(userData);
  if (!self->checkMemory()) return;

  // Leave the white-space state this element pushed (startElement). Done before every early
  // return so a skipped subtree cannot leave the parser stuck in preserved mode. `depth` is
  // still the child-depth here (startElement already incremented it), so this element's own
  // index is depth - 1.
  if (self->whitespaceStackSize > 0 &&
      self->whitespaceStack[self->whitespaceStackSize - 1].depth == self->depth - 1) {
    --self->whitespaceStackSize;
    self->effectivePreserveWhitespace =
        self->whitespaceStackSize > 0 ? self->whitespaceStack[self->whitespaceStackSize - 1].preserve : false;
  }

  if (strcmp(name, "p") == 0) self->activeParagraphIndex = 0xFFFF;
  if (self->nonVisibleTextDepth > 0) {
    self->nonVisibleTextDepth--;
  }

  // Ruby text: </rt> distributes ruby to base words, </ruby> resets ruby state
  if (strcmp(name, "rt") == 0) {
    self->collectingRubyText = false;
    if (self->inRuby && self->currentTextBlock) {
      const int currentWordCount = static_cast<int>(self->currentTextBlock->size());
      const int baseWordCount = currentWordCount - self->rubyStartWordIndex;
      std::string cleanRuby = trimAndNormalize(self->rubyTextBuffer);
      if (!cleanRuby.empty()) {
        if (baseWordCount > 0) {
          self->currentTextBlock->setRubyGroupAt(self->rubyStartWordIndex, baseWordCount, cleanRuby);
          self->rubyStartWordIndex = currentWordCount;
        } else if (self->rubyStartWordIndex > 0) {
          int leaderIdx = self->rubyStartWordIndex - 1;
          while (leaderIdx >= 0 &&
                 (self->currentTextBlock->getWordStyleAt(leaderIdx) & EpdFontFamily::RUBY_CONTINUE) != 0) {
            leaderIdx--;
          }
          if (leaderIdx >= 0) {
            std::string prevRuby = self->currentTextBlock->getRubyTextAt(leaderIdx);
            self->currentTextBlock->setRubyForWordAt(leaderIdx, prevRuby + cleanRuby);
          }
        }
      }
    }
    self->rubyTextBuffer.clear();
    // Inline close: the next base (e.g. 字 in <ruby>漢<rt>かん</rt>字<rt>じ</rt></ruby>) joins the
    // preceding one with no space. Whitespace in the source resets this in characterData().
    if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) {
      self->nextWordContinues = true;
    }
    self->depth -= 1;
    return;
  }
  if (strcmp(name, "ruby") == 0 && self->inRuby) {
    self->inRuby = false;
    self->rubyStartWordIndex = -1;
    self->rubyTextBuffer.clear();
    // Inline close: text following </ruby> joins the annotated base with no space.
    if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) {
      self->nextWordContinues = true;
    }
    self->depth -= 1;
    return;
  }
  // Check if any style state will change after we decrement depth
  // If so, we MUST flush the partWordBuffer with the CURRENT style first
  // Note: depth hasn't been decremented yet, so we check against (depth - 1)
  const bool willPopStyleStack =
      !self->inlineStyleStack.empty() && self->inlineStyleStack.back().depth == self->depth - 1;
  const bool willPopInlineFont =
      !self->inlineFontStack.empty() && self->inlineFontStack.back().depth == self->depth - 1;
  const bool willClearBold = self->boldUntilDepth == self->depth - 1;
  const bool willClearItalic = self->italicUntilDepth == self->depth - 1;

  const bool styleWillChange = willPopStyleStack || willPopInlineFont || willClearBold || willClearItalic;
  const bool headerOrBlockTag = isHeaderOrBlock(name);
  const bool tableStructuralTag = isTableStructuralTag(name);
  const bool insideSkippedSubtree = self->depth - 1 >= self->skipUntilDepth;

  if (!insideSkippedSubtree && self->tableDepth > 1 && strcmp(name, "table") == 0) {
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
    }
    self->nextWordContinues = false;
    self->tableDepth -= 1;
    self->depth -= 1;
    LOG_DBG("EHP", "nested table flattened into enclosing cell");
    return;
  }

  if (!insideSkippedSubtree && self->tableDepth >= 1 && self->insideTableCell && headerOrBlockTag) {
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
    }
    self->nextWordContinues = false;
    self->depth -= 1;
    return;
  }

  // Flush buffer with current style BEFORE any style changes
  if (self->partWordBufferIndex > 0) {
    // Flush if style will change OR if we're closing a block/structural element
    const bool isInlineTag = !headerOrBlockTag && !tableStructuralTag &&
                             !matches(name, IMAGE_TAGS, std::size(IMAGE_TAGS)) && self->depth != 1;
    const bool shouldFlush = styleWillChange || headerOrBlockTag || matches(name, BOLD_TAGS, std::size(BOLD_TAGS)) ||
                             matches(name, ITALIC_TAGS, std::size(ITALIC_TAGS)) ||
                             matches(name, UNDERLINE_TAGS, std::size(UNDERLINE_TAGS)) ||
                             matches(name, LINETHROUGH_TAGS, std::size(LINETHROUGH_TAGS)) || tableStructuralTag ||
                             matches(name, IMAGE_TAGS, std::size(IMAGE_TAGS)) || self->depth == 1;

    if (shouldFlush) {
      self->flushPartWordBuffer();
      if (self->hasFailed()) return;
      // If closing an inline element, the next word fragment continues the same visual word
      if (isInlineTag) {
        self->nextWordContinues = true;
      }
    }
  }

  self->depth -= 1;

  // Closing the sizing span stops accepting nested sizing spans, but the block stays
  // sized until ordinary body text follows (see characterData).
  if (self->inlineSize.valid && self->inlineSize.depth == self->depth) {
    self->inlineSize.open = false;
  }

  // Closing a footnote link — create entry from collected text and href
  if (self->insideFootnoteLink && self->depth == self->footnoteLinkDepth) {
    if (self->currentFootnote.number[0] != '\0' && self->currentFootnote.href[0] != '\0') {
      FootnoteEntry entry;
      strncpy(entry.number, self->currentFootnote.number, sizeof(entry.number) - 1);
      entry.number[sizeof(entry.number) - 1] = '\0';
      strncpy(entry.href, self->currentFootnote.href, sizeof(entry.href) - 1);
      entry.href[sizeof(entry.href) - 1] = '\0';
      int wordIndex =
          self->wordsExtractedInBlock + (self->currentTextBlock ? static_cast<int>(self->currentTextBlock->size()) : 0);
      self->pendingFootnotes.push_back({wordIndex, entry});
    }
    self->insideFootnoteLink = false;
    self->currentFootnoteLinkId = 0;
  }

  // Leaving skip
  if (self->skipUntilDepth == self->depth) {
    self->skipUntilDepth = INT_MAX;
  }

  if (!insideSkippedSubtree && self->tableDepth == 1 && (strcmp(name, "td") == 0 || strcmp(name, "th") == 0)) {
    self->closeTableCell();
    if (self->hasFailed()) return;
    self->nextWordContinues = false;
  }

  if (!insideSkippedSubtree && self->tableDepth == 1 && (strcmp(name, "tr") == 0)) {
    self->finishTableRow();
    if (self->hasFailed()) return;
    self->nextWordContinues = false;
  }

  if (!insideSkippedSubtree && self->tableDepth == 1 && strcmp(name, "table") == 0) {
    self->finishTableRow();
    if (self->hasFailed()) return;
    if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) {
      self->makePages();
      if (self->hasFailed()) return;
    }
    self->currentTextBlock.reset();
    self->tableDepth = 0;
    self->insideTableCell = false;
    self->tableRowStacked = false;
    self->tableRowsSpannedRemaining = 0;
    self->tableCellTextBytes = 0;
    self->tableRowCells.clear();
    self->nextWordContinues = false;

    const BlockStyle flowStyle =
        self->blockStyleStack.empty() ? BlockStyle() : self->blockStyleStack.back().withoutBottom();
    self->currentTextBlock = makeUniqueNoThrow<ParsedText>(
        self->extraParagraphSpacing, self->firstLineIndent, self->blockHyphenationEnabled(), self->focusReadingEnabled,
        flowStyle, self->collectTouchLinks, self->paragraphIndentSpaces, self->firstLineIndentPx);
    if (!self->currentTextBlock) {
      LOG_ERR("EHP", "OOM: text block after table");
      self->failAllocation("text block after table");
      return;
    }
    self->wordsExtractedInBlock = 0;
  }

  // Leaving heading: the block opened after it hyphenates again.
  if (self->headingDepth == self->depth) {
    self->headingDepth = INT_MAX;
  }

  // Leaving bold tag
  if (self->boldUntilDepth == self->depth) {
    self->boldUntilDepth = INT_MAX;
  }

  // Leaving italic tag
  if (self->italicUntilDepth == self->depth) {
    self->italicUntilDepth = INT_MAX;
  }

  // Pop from inline style stack if we pushed an entry at this depth
  // This handles all inline elements: b, i, u, span, etc.
  if (!self->inlineStyleStack.empty() && self->inlineStyleStack.back().depth == self->depth) {
    self->inlineStyleStack.pop_back();
    self->updateEffectiveInlineStyle();
  }

  // The buffer was flushed above, with the run's face; only now does the run close.
  while (!self->inlineFontStack.empty() && self->inlineFontStack.back().depth >= self->depth) {
    self->inlineFontStack.pop_back();
  }
  self->effectiveWordFontId = self->inlineFontStack.empty() ? 0 : self->inlineFontStack.back().fontId;

  // Clear block style when leaving header or block elements
  if (headerOrBlockTag && !insideSkippedSubtree) {
    self->currentCssStyle.reset();
    self->updateEffectiveInlineStyle();

    // br is self-closing and not a container — it doesn't push/pop the stack.
    if (strcmp(name, "br") != 0 && self->blockStyleStack.size() > 1) {
      // Apply closing element's bottom margin to the current text block so
      // container spacing appears after the element's content (on the last child),
      // not on the first child via the empty-block merge in startNewTextBlock.
      if (self->currentTextBlock) {
        const auto style = self->currentTextBlock->getBlockStyle();
        self->currentTextBlock->setBlockStyle(style.addBottom(self->blockStyleStack.back()));
      }
      const bool breakAfter = self->blockStyleStack.back().pageBreakAfter;
      self->blockStyleStack.pop_back();
      // Start a new text block with the parent style to prevent subsequent bare text
      // from inheriting the closed block style (e.g. alignment or margins).
      // Vertical margins and paddings are stripped
      self->startNewTextBlock(self->blockStyleStack.back().withoutTop().withoutBottom());
      if (self->hasFailed()) return;
      self->updateEffectiveInlineStyle();
      // Set after the closing element's own text was laid out above.
      if (breakAfter) self->pendingPageBreak = true;
    }

    // </li> closes: if the bullet never got inline text (empty <li> or <li> with only
    // block children that were flushed), clear the flag so the next sibling doesn't
    // merge into this block.
    if (strcmp(name, "li") == 0) {
      self->listItemBulletOnly = false;
    }
  }

  // </ul> or </ol> closes: pop its list context so a following sibling list at the
  // same nesting level starts its own counter/style instead of inheriting this one's.
  // Guarded by depth (not just tag name + non-empty stack): a display:none <ul>/<ol>
  // returns early in startElement without ever pushing a context (see the
  // hasDisplay()/CssDisplay::None branch above), so its closing tag must not pop
  // the *parent* list's context out from under still-unprocessed siblings.
  if ((strcmp(name, "ul") == 0 || strcmp(name, "ol") == 0) && !self->listStack.empty() &&
      self->listStack.back().depth == self->depth) {
    self->listStack.pop_back();
  }
  if (strcmp(name, "body") == 0) {
    self->insideBody = false;
  }
  if (strcmp(name, "html") == 0) {
    self->htmlEnded_ = true;
  }
}

void ChapterHtmlSlimParser::stopParsing() {
  // Expat must not be freed inside a callback. It can still emit an empty
  // element's end callback after StopParser, so every callback checks failure.
  if (parseActive_ && xmlParser_) XML_StopParser(xmlParser_, XML_FALSE);
}

void ChapterHtmlSlimParser::failAllocation(const char* stage) {
  if (!hasFailed()) {
    LOG_ERR("EHP", "OOM: %s (words=%u, free=%u, min=%u, maxAlloc=%u)", stage,
            static_cast<unsigned>(currentTextBlock ? currentTextBlock->size() : 0),
            static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getMinFreeHeap()),
            static_cast<unsigned>(ESP.getMaxAllocHeap()));
    allocationFailed_ = true;
    stopParsing();
  }
}

bool ChapterHtmlSlimParser::checkMemory() {
#ifndef BOARD_HAS_PSRAM
  if (!hasFailed() && embeddedStyle && (ESP.getFreeHeap() < 48 * 1024 || ESP.getMaxAllocHeap() < 16 * 1024)) {
    failAllocation("styled parsing headroom");
  }
#endif
  return !hasFailed();
}

ChapterHtmlSlimParser::~ChapterHtmlSlimParser() { abortParse(); }

bool ChapterHtmlSlimParser::beginParse() {
  allocationFailed_ = false;
  ioFailed_ = false;
  if (!checkMemory()) return false;
  htmlEnded_ = false;
  // Per-parse CSS context: no ancestors are open yet and no element has changed white-space.
  cssAncestors = {};
  whitespaceStackSize = 0;
  effectivePreserveWhitespace = false;
  firstLetterStyle = CssStyle{};
  // Initialize block style stack with a root entry representing "no ancestor block elements".
  // The user's paragraph alignment is set as the default so child elements without explicit
  // text-align inherit it correctly through getCombinedBlockStyle.
  BlockStyle rootBlockStyle;
  rootBlockStyle.alignment = (this->paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                                 ? CssTextAlign::Justify
                                 : static_cast<CssTextAlign>(this->paragraphAlignment);
  blockStyleStack.clear();
  blockStyleStack.reserve(8);
  blockStyleStack.push_back(rootBlockStyle);

  listStack.clear();
  listStack.reserve(4);
  tableDepth = 0;
  insideTableCell = false;
  tableRowStacked = false;
  tableRowsSpannedRemaining = 0;
  tableCellTextBytes = 0;
  tableRowCells.clear();
  for (auto& lines : tableCellLines) {
    lines.clear();
  }
  tableLineVisibleOffsets.clear();

  auto paragraphAlignmentBlockStyle = BlockStyle();
  paragraphAlignmentBlockStyle.textAlignDefined = true;
  const auto align = rootBlockStyle.alignment;
  paragraphAlignmentBlockStyle.alignment = align;
  startNewTextBlock(paragraphAlignmentBlockStyle);
  if (hasFailed()) return false;

  xmlParser_ = XML_ParserCreate(nullptr);
  if (!xmlParser_) {
    failAllocation("XML parser");
    return false;
  }

  // Handle HTML entities (like &nbsp;) that aren't in XML spec or DTD
  // Using DefaultHandlerExpand preserves normal entity expansion from DOCTYPE
  XML_SetDefaultHandlerExpand(xmlParser_, defaultHandlerExpand);

  if (!Storage.openFileForRead("EHP", filepath, parseFile_)) {
    ioFailed_ = true;
    destroyXmlParser(xmlParser_);
    xmlParser_ = nullptr;
    return false;
  }

  // Get file size to decide whether to show indexing popup.
  if (popupFn && parseFile_.size() >= MIN_SIZE_FOR_POPUP) {
    popupFn();
  }

  XML_SetUserData(xmlParser_, this);
  XML_SetElementHandler(xmlParser_, startElement, endElement);
  XML_SetCharacterDataHandler(xmlParser_, characterData);

  parseStartTime_ = millis();
  return true;
}

ChapterHtmlSlimParser::ParseStatus ChapterHtmlSlimParser::parseStep() {
  if (!checkMemory()) return allocationFailed_ ? ParseStatus::OutOfMemory : ParseStatus::Error;
  // Layout OOM latched during the previous buffer's callbacks: fail the build
  // instead of emitting pages with silently missing text.
  if (layoutOom || (currentTextBlock && currentTextBlock->hadDroppedWords())) {
    LOG_ERR("EHP", "Text layout dropped content (OOM); failing section build");
    return ParseStatus::Error;
  }

  void* const buf = XML_GetBuffer(xmlParser_, PARSE_BUFFER_SIZE);
  if (!buf) {
    failAllocation("XML buffer");
    return ParseStatus::OutOfMemory;
  }

  const size_t len = parseFile_.read(buf, PARSE_BUFFER_SIZE);

  if (len == 0 && parseFile_.available() > 0) {
    LOG_ERR("EHP", "File read error");
    failIo();
    return ParseStatus::Error;
  }

  const int done = parseFile_.available() == 0;

  parseActive_ = true;
  const auto result = XML_ParseBuffer(xmlParser_, static_cast<int>(len), done);
  parseActive_ = false;
  if (hasFailed()) return allocationFailed_ ? ParseStatus::OutOfMemory : ParseStatus::Error;
  if (result == XML_STATUS_ERROR) {
    if (XML_GetErrorCode(xmlParser_) == XML_ERROR_NO_MEMORY) {
      failAllocation("XML parsing");
      return ParseStatus::OutOfMemory;
    }
    if (htmlEnded_) {
      LOG_DBG("EHP", "Ignoring trailing data after </html>: %s", XML_ErrorString(XML_GetErrorCode(xmlParser_)));
      return ParseStatus::Done;
    }
    LOG_ERR("EHP", "Parse error at line %lu:\n%s", XML_GetCurrentLineNumber(xmlParser_),
            XML_ErrorString(XML_GetErrorCode(xmlParser_)));
    return ParseStatus::Error;
  }

  if (!checkMemory()) return allocationFailed_ ? ParseStatus::OutOfMemory : ParseStatus::Error;

  return done ? ParseStatus::Done : ParseStatus::More;
}

void ChapterHtmlSlimParser::abortParse() {
  if (xmlParser_) {
    destroyXmlParser(xmlParser_);
    xmlParser_ = nullptr;
  }
  // Only close the file if it was successfully opened in beginParse()
  if (parseFile_.isOpen()) {
    parseFile_.close();
  }
}

bool ChapterHtmlSlimParser::finishParse() {
  if (!checkMemory()) {
    abortParse();
    return false;
  }
  // Same check as parseStep(): drops in the final buffer would otherwise slip
  // through because Done is returned before the next step's check runs.
  if (layoutOom || (currentTextBlock && currentTextBlock->hadDroppedWords())) {
    LOG_ERR("EHP", "Text layout dropped content (OOM); failing section build");
    return false;
  }

  if (xmlParser_) {
    LOG_DBG("EHP", "Parsed in %lu ms (tail words=%u, free=%u, min=%u, maxAlloc=%u)", millis() - parseStartTime_,
            static_cast<unsigned>(currentTextBlock ? currentTextBlock->size() : 0),
            static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getMinFreeHeap()),
            static_cast<unsigned>(ESP.getMaxAllocHeap()));
    destroyXmlParser(xmlParser_);
    xmlParser_ = nullptr;
  }
  parseFile_.close();

  // Process last page if there is still text
  if (currentTextBlock) {
    makePages();
    if (hasFailed()) return false;
    // Re-check: makePages() latches layoutOom for lines dropped DURING this
    // final layout, which the entry check above cannot have seen.
    if (layoutOom) {
      LOG_ERR("EHP", "Text layout dropped content (OOM); failing section build");
      return false;
    }
    if (!pendingAnchorId.empty()) {
      if (!txtChapterBoundaries)
        anchorData.push_back({std::move(pendingAnchorId), static_cast<uint16_t>(completedPageCount)});
      pendingAnchorId.clear();
    }
    setCurrentPageVisibleOffset(visibleTextOffset);
    completeCurrentPage(false);  // the chapter's final page stays top-aligned
    if (hasFailed()) return false;
    completedPageCount++;
    currentPage.reset();
    currentTextBlock.reset();
  }

  return true;
}

bool ChapterHtmlSlimParser::parseAndBuildPages() {
  if (!beginParse()) {
    return false;
  }
  for (;;) {
    const ParseStatus status = parseStep();
    if (status == ParseStatus::Error || status == ParseStatus::OutOfMemory) {
      abortParse();
      return false;
    }
    if (status == ParseStatus::Done) {
      break;
    }
  }
  return finishParse();
}

void ChapterHtmlSlimParser::requestDropCap(const CssStyle& firstLetterStyle, const float blockScale) {
  pendingDropCapScale = 0;
  if (!firstLetterStyle.hasFontSize()) return;
  const CssLength& size = firstLetterStyle.fontSize;
  float ratio = 0.0f;
  if (size.unit == CssUnit::Em) {
    ratio = size.value;
  } else if (size.unit == CssUnit::Rem) {
    ratio = blockScale > 0.0f ? size.value / blockScale : size.value;
  }
  if (ratio < MIN_DROP_CAP_RATIO) return;
  const float clamped = std::clamp(ratio, MIN_DROP_CAP_RATIO, MAX_DROP_CAP_RATIO);
  pendingDropCapScale = static_cast<uint16_t>(std::lround(clamped * 256.0f));
}

void ChapterHtmlSlimParser::applyPendingDropCap() {
  if (pendingDropCapScale == 0) return;
  dropCap = DropCapState{};
  dropCap.scale256 = pendingDropCapScale;
  pendingDropCapScale = 0;
}

// The element that opens the next block may already have left its request behind, so
// only the state of the block that just laid out is cleared here.
void ChapterHtmlSlimParser::resetDropCap() {
  const uint16_t pending = pendingDropCapScale;
  dropCap = DropCapState{};
  pendingDropCapScale = pending;
}

bool ChapterHtmlSlimParser::measureDropCapGlyph(const int face, const uint32_t codepoint, const char* utf8,
                                                const size_t utf8Len, int& width, int& height) const {
  // An SD face only knows the metrics of the glyphs it was asked to load, so ask for the
  // cap's letter first instead of silently dropping the cap.
  if (renderer.isSdCardFont(face) && utf8 != nullptr && utf8Len > 0) {
    const char* segment = utf8;
    const size_t length = utf8Len;
    renderer.ensureSdCardFontReady(face, &segment, &length, 1, false, false, 0x01);
  }
  return renderer.getScaledCodepointMetrics(face, codepoint, dropCap.scale256, EpdFontFamily::REGULAR, width, height);
}

bool ChapterHtmlSlimParser::consumeDropCapLetter() {
  if (dropCap.scale256 == 0 || !dropCap.letterPending) return false;
  const auto* const base = reinterpret_cast<const unsigned char*>(partWordBuffer);
  const auto* const end = base + static_cast<size_t>(partWordBufferIndex);
  const auto* letter = base;
  size_t skipped = 0;
  while (letter < end) {
    const unsigned char* before = letter;
    if (!isDropCapSkippable(utf8NextCodepoint(&letter))) {
      letter = before;
      break;
    }
    ++skipped;
  }
  // Only indentation so far: keep the cap pending for the word that follows.
  if (letter >= end) return false;

  const unsigned char* afterLetter = letter;
  const uint32_t codepoint = utf8NextCodepoint(&afterLetter);
  const size_t letterBytes = static_cast<size_t>(afterLetter - letter);
  int width = 0;
  int height = 0;
  // A cap that cannot be measured would swallow the character, so it is only taken when
  // the section face can draw it; the block then stays an ordinary paragraph.
  if (!measureDropCapGlyph(fontId, codepoint, reinterpret_cast<const char*>(letter), letterBytes, width, height)) {
    dropCap.scale256 = 0;
    return false;
  }
  dropCap.codepoint = codepoint;
  dropCap.utf8Len = static_cast<uint8_t>(letterBytes);
  memcpy(dropCap.utf8, letter, letterBytes);
  dropCap.utf8[dropCap.utf8Len] = '\0';
  dropCap.letterPending = false;
  partWordVisibleOffset += static_cast<uint32_t>(skipped + 1);
  const size_t consumed = static_cast<size_t>(afterLetter - base);
  partWordBufferIndex -= static_cast<int>(consumed);
  memmove(partWordBuffer, afterLetter, static_cast<size_t>(partWordBufferIndex));
  partWordBuffer[partWordBufferIndex] = '\0';
  return true;
}

bool ChapterHtmlSlimParser::layoutDropCap(ParsedText& text, const int layoutFontId, const int lineHeight) {
  if (dropCap.codepoint == 0 || dropCap.scale256 == 0) return false;
  if (verticalText || lineHeight <= 0) {
    dropCap.scale256 = 0;
    return false;
  }
  int width = 0;
  int height = 0;
  if (!measureDropCapGlyph(layoutFontId, dropCap.codepoint, dropCap.utf8, dropCap.utf8Len, width, height) &&
      !measureDropCapGlyph(fontId, dropCap.codepoint, dropCap.utf8, dropCap.utf8Len, width, height)) {
    dropCap.scale256 = 0;
    LOG_DBG("EHP", "drop cap skipped: no glyph for U+%04X", static_cast<unsigned>(dropCap.codepoint));
    return false;
  }
  const int span = (height + lineHeight - 1) / lineHeight;
  dropCap.width = static_cast<uint16_t>(width);
  dropCap.height = static_cast<uint16_t>(height);
  dropCap.lines = static_cast<uint8_t>(std::clamp(span, static_cast<int>(MIN_DROP_CAP_LINES),
                                                 static_cast<int>(MAX_DROP_CAP_LINES)));
  dropCap.faceId = layoutFontId != fontId ? layoutFontId : 0;
  text.setDropCapReservation(width, dropCap.lines);
  dropCap.emitPending = true;
  if (!dropCapLogged) {
    dropCapLogged = true;
    LOG_DBG("EHP", "drop cap U+%04X at %ux over %u lines", static_cast<unsigned>(dropCap.codepoint),
            dropCap.scale256 / 256, dropCap.lines);
  }
  return true;
}

bool ChapterHtmlSlimParser::openBorderBox(const BlockStyle& blockStyle) {
  // The box covers the block's content lane, i.e. exactly the x span addLineToPage
  // gives its lines, so edges land next to the text rather than in the margins.
  const int16_t left = blockStyle.leftInset();
  const int32_t width = static_cast<int32_t>(viewportWidth) - blockStyle.leftInset() - blockStyle.rightInset();
  if (width <= 0) return true;  // degenerate lane: nothing sensible to outline

  // Height is a placeholder until the block's last line on this page is known.
  auto box = makeUniqueNoThrow<PageBorderBox>(
      left, currentPageNextY, static_cast<uint16_t>(width), 1, blockStyle.shadeLevel,
      borderBoxContinues ? 0 : blockStyle.borderTop, blockStyle.borderRight, blockStyle.borderBottom,
      blockStyle.borderLeft);
  if (!box) {
    LOG_ERR("EHP", "OOM: PageBorderBox (%u bytes)", static_cast<unsigned>(sizeof(PageBorderBox)));
    failAllocation("border box");
    return false;
  }
  borderBox.element = box.get();
  borderBox.top = currentPageNextY;
  borderBox.bottomEdge = blockStyle.borderBottom;
  currentPage->elements.push_back(std::move(box));
  return true;
}

void ChapterHtmlSlimParser::closeBorderBox(const int16_t bottom, const bool cutBottom) {
  if (borderBox.element == nullptr) return;
  const int16_t height = static_cast<int16_t>(bottom - borderBox.top);
  if (height <= 0) {
    dropBorderBox();
    return;
  }
  borderBox.element->setBoxHeight(static_cast<uint16_t>(height), cutBottom ? 0 : borderBox.bottomEdge);
  borderBox = BorderBoxState{};
}

// The box is appended before its block's lines, so it can only be the page's last
// element when every line of the block moved to the next page; popping the last slot
// keeps every recorded element index valid.
void ChapterHtmlSlimParser::dropBorderBox() {
  if (borderBox.element == nullptr) return;
  auto& elements = currentPage->elements;
  if (!elements.empty() && elements.back().get() == borderBox.element) elements.pop_back();
  borderBox = BorderBoxState{};
}

bool ChapterHtmlSlimParser::addLineToPage(std::unique_ptr<TextBlock> line, const uint32_t visibleOffset) {
  if (hasFailed()) return false;
  // A block laid out at a CSS font size reserves that face's line height, not the
  // reader size's; the resolved id travels on the line's block style.
  const int lineFontId = line->getBlockStyle().fontId != 0 ? line->getBlockStyle().fontId : fontId;
  const int lineHeight =
      renderer.getLineHeight(lineFontId, lineCompression) + line->getRubyShift(renderer.getFontAscenderSize(lineFontId));

  if (!currentPage) {
    if (!allocatePage()) return false;
  }

  if (currentPageNextY + lineHeight > viewportHeight) {
    breakPageCarryingLines(linesToCarry(), visibleOffset);
    if (hasFailed()) return false;
  }
  setCurrentPageVisibleOffset(visibleOffset);

  // A decorated block gets its box with its first line on this page: appending here
  // (rather than mid-page) leaves every element index already handed to a link intact,
  // and Page::render paints box backgrounds before the lines either way. Table cell
  // lines reach this helper too but are laid out outside a block, so they are excluded.
  if (borderBox.element == nullptr && !verticalText && layoutParagraph != nullptr && line->getBlockStyle().hasBox) {
    if (!openBorderBox(line->getBlockStyle())) return false;
  }

  // Make room in the trailing-line ring for this line before it appends anything:
  // a carry moves the lines (and footnotes) recorded from its slot onwards.
  if (recentLineCount == recentLineOffsets.size()) {
    std::move(recentLineOffsets.begin() + 1, recentLineOffsets.end(), recentLineOffsets.begin());
    std::move(recentFootnoteStarts.begin() + 1, recentFootnoteStarts.end(), recentFootnoteStarts.begin());
    --recentLineCount;
  }
  recentFootnoteStarts[recentLineCount] = static_cast<uint8_t>(currentPage->footnotes.size());

  // Track cumulative words to assign footnotes to the page containing their anchor
  wordsExtractedInBlock += line->wordCount();
  auto footnoteIt = pendingFootnotes.begin();
  while (footnoteIt != pendingFootnotes.end() && footnoteIt->first <= wordsExtractedInBlock) {
    currentPage->addFootnote(footnoteIt->second.number, footnoteIt->second.href);
    ++footnoteIt;
  }
  pendingFootnotes.erase(pendingFootnotes.begin(), footnoteIt);

  // The capped block's enlarged first letter belongs to the page that receives the
  // block's first line. Appending it before that line keeps the element order, and
  // doing it here (after the page break above) means a break leaves it with the text.
  // The layout can still refuse the reservation (an auto-detected RTL block), and then
  // there is no lane for the glyph.
  if (dropCap.emitPending) {
    dropCap.emitPending = false;
    if (layoutParagraph != nullptr && layoutParagraph->dropCapReservationActive()) {
      const int16_t capX = line->getBlockStyle().leftInset();
      // The cap's ink top sits on the first reserved line's top; the renderer anchors it
      // there explicitly (a baseline anchor would push a 3x glyph two lines up).
      const int16_t capTop = static_cast<int16_t>(currentPageNextY);
      auto cap = makeUniqueNoThrow<PageDropCap>(dropCap.codepoint, dropCap.scale256, dropCap.width, dropCap.height,
                                                dropCap.faceId, capX, capTop);
      if (!cap) {
        LOG_ERR("EHP", "OOM: PageDropCap (%u bytes)", static_cast<unsigned>(sizeof(PageDropCap)));
        failAllocation("drop cap");
        return false;
      }
      dropCap.element = cap.get();
      currentPage->elements.push_back(std::move(cap));
    }
  }

  // Apply horizontal left inset (margin + padding) as x position offset
  const int16_t xOffset = line->getBlockStyle().leftInset();
  const int rubyShift = line->getRubyShift(renderer.getFontAscenderSize(lineFontId));
  const int baseLineHeight = renderer.getLineHeight(lineFontId, lineCompression);
  for (const auto& link : line->takeLinkSpans()) {
    const size_t linkIndex = currentPage->links.size();
    if (!currentPage->addLink(link.href, static_cast<int16_t>(xOffset + link.x),
                              static_cast<int16_t>(currentPageNextY + rubyShift - link.topLift), link.width,
                              static_cast<int16_t>(baseLineHeight + link.topLift))) {
      LOG_DBG("EHP", "Dropped page link: %.48s", link.href);
    } else if (verticalBottomAlign && linkIndex < currentPageLinkLines.size()) {
      // Remember which element (this line) the link belongs to so bottom-align
      // can move it by the same delta. Only tracked when the feature is on.
      currentPageLinkLines[linkIndex] = static_cast<uint16_t>(currentPage->elements.size());
    }
  }
  auto pageLine = makeUniqueNoThrow<PageLine>(std::move(line), xOffset, currentPageNextY);
  if (!pageLine) {
    LOG_ERR("EHP", "OOM: PageLine (%u bytes)", static_cast<unsigned>(sizeof(PageLine)));
    failAllocation("page layout");
    return false;
  }
  if (dropCap.element != nullptr && dropCap.line == nullptr) dropCap.line = pageLine.get();
  currentPage->elements.push_back(std::move(pageLine));
  currentLineHeight = static_cast<int16_t>(lineHeight);
  currentPageNextY += lineHeight;
  currentPageContentBottom = currentPageNextY;
  if (layoutParagraph && paragraphLinesOnPage < UINT8_MAX) ++paragraphLinesOnPage;
  // The heading above this block has placed its companion line; it must not travel
  // with a later break in the same block.
  if (keepWithNextLines > 0 && paragraphLinesOnPage > 0) keepWithNextLines = 0;
  recentLineOffsets[recentLineCount++] = visibleOffset;
  return true;
}

void ChapterHtmlSlimParser::completeCurrentPage(const bool doBottomAlign) {
  // Every caller closes its box before handing the page off; dropping here only keeps a
  // stale pointer from outliving the page if a future path forgets.
  dropBorderBox();
  // Same for the drop cap: its element and anchor line travel with the page.
  dropCap.element = nullptr;
  dropCap.line = nullptr;
  if (doBottomAlign) applyVerticalBottomAlign(currentPage.get());
  completePageFn(std::move(currentPage), xpathParagraphIndex, xpathListItemIndex, currentPageVisibleOffset);
}

// Honours page-break-after from the block that just closed and page-break-before on
// the block about to place content, once.
void ChapterHtmlSlimParser::applyPendingPageBreak() {
  bool requested = pendingPageBreak;
  pendingPageBreak = false;
  if (currentTextBlock) {
    BlockStyle& blockStyle = currentTextBlock->getBlockStyle();
    requested = requested || blockStyle.pageBreakBefore;
    blockStyle.pageBreakBefore = false;
  }
  // A break on an empty page would only emit a blank one.
  if (!requested || !currentPage || currentPage->elements.empty()) return;
  // An intentional break is the chapter-boundary case: this page stays top-aligned.
  completeCurrentPage(false);
  if (hasFailed()) return;
  completedPageCount++;
  allocatePage();
}

page_break_policy::Carry ChapterHtmlSlimParser::linesToCarry() const {
  const page_break_policy::State state{
      paragraphLinesOnPage,
      layoutParagraph ? layoutParagraph->linesAfterCurrentLine() : -1,
      keepWithNextLines,
  };
  return page_break_policy::decide(state, [this](const size_t lines) { return canCarry(lines); });
}

// Only the page's trailing text lines move, and never all of them.
bool ChapterHtmlSlimParser::canCarry(const size_t lines) const {
  if (lines == 0) return true;
  if (!currentPage || currentPageHasGridTable || lines > recentLineCount) return false;
  const auto& elements = currentPage->elements;
  if (elements.size() <= lines) return false;
  for (size_t i = 0; i < lines; ++i) {
    if (elements[elements.size() - 1 - i]->getTag() != TAG_PageLine) return false;
  }
  return true;
}

void ChapterHtmlSlimParser::breakPageCarryingLines(const page_break_policy::Carry carry, const uint32_t visibleOffset) {
  auto nextPage = makeUniqueNoThrow<Page>();
  if (!nextPage) {
    LOG_ERR("EHP", "OOM: Page (%u bytes)", static_cast<unsigned>(sizeof(Page)));
    failAllocation("carried page");
    return;
  }

  std::array<std::unique_ptr<PageElement>, page_break_policy::kMaxCarriedLines> carried;
  std::array<uint32_t, page_break_policy::kMaxCarriedLines> carriedOffsets{};
  std::array<uint16_t, PageLinkList::MAX_SIZE> carriedLinkLines{};
  // A drop cap is placed with its block's first line, so it moves with that line rather
  // than staying behind on a page that no longer shows the character it enlarges.
  std::unique_ptr<PageElement> carriedCap;
  if (dropCap.element != nullptr && carry.lines > 0) {
    size_t capIndex = 0;
    while (capIndex < currentPage->elements.size() && currentPage->elements[capIndex].get() != dropCap.element) {
      ++capIndex;
    }
    const size_t firstCarriedBeforeCap = currentPage->elements.size() - carry.lines;
    if (capIndex + 1 == firstCarriedBeforeCap &&
        currentPage->elements[firstCarriedBeforeCap].get() == dropCap.line) {
      carriedCap = std::move(currentPage->elements[capIndex]);
      currentPage->elements.erase(currentPage->elements.begin() + capIndex);
    }
  }
  const size_t firstCarried = currentPage->elements.size() - carry.lines;
  const int16_t carriedTop = carry.lines > 0 ? currentPage->elements[firstCarried]->yPos : 0;
  const int16_t carriedBottom = currentPageNextY;
  const int16_t carriedLineHeight = currentLineHeight;
  const uint8_t carriedFootnoteStart =
      carry.lines > 0 ? recentFootnoteStarts[recentLineCount - carry.lines] : 0;
  for (size_t i = 0; i < carry.lines; ++i) {
    carried[carry.lines - 1 - i] = std::move(currentPage->elements.back());
    currentPage->elements.pop_back();
    carriedOffsets[carry.lines - 1 - i] = recentLineOffsets[recentLineCount - 1 - i];
  }

  if (carry.lines > 0) {
    // Links are appended in element order, so the carried ones are a suffix: the
    // lines that stay keep their indices and their link mapping.
    const size_t linkCount = currentPage->links.size();
    uint32_t movedLinks = 0;
    for (size_t i = 0; i < linkCount; ++i) {
      const PageLink& link = currentPage->links[i];
      const bool moves = verticalBottomAlign ? currentPageLinkLines[i] >= firstCarried
                                             : static_cast<int>(link.y) + link.height > carriedTop;
      if (!moves) continue;
      movedLinks |= 1u << i;
      if (nextPage->addLink(link.href, link.x, static_cast<int16_t>(link.y - carriedTop), link.width, link.height) &&
          verticalBottomAlign) {
        carriedLinkLines[nextPage->links.size() - 1] = currentPageLinkLines[i] - firstCarried;
      }
    }

    // A footnote whose marker moved belongs on the page that now shows it: every
    // entry appended from the first carried line's cursor onwards moved with it.
    const size_t footnoteCount = currentPage->footnotes.size();
    for (size_t i = carriedFootnoteStart; i < footnoteCount; ++i) {
      nextPage->addFootnote(currentPage->footnotes[i].number, currentPage->footnotes[i].href);
    }
    currentPage->footnotes.resize(carriedFootnoteStart);

    size_t keptLinks = 0;
    for (size_t i = 0; i < linkCount; ++i) {
      if (movedLinks & (1u << i)) continue;
      if (keptLinks != i) {
        currentPage->links[keptLinks] = currentPage->links[i];
        if (verticalBottomAlign) currentPageLinkLines[keptLinks] = currentPageLinkLines[i];
      }
      ++keptLinks;
    }
    currentPage->links.resize(keptLinks);
  }

  // A box whose block lost every line to the carry would both mis-measure and be cast
  // as a page line below; drop it while it is still the last element.
  if (borderBox.element != nullptr && !currentPage->elements.empty() &&
      currentPage->elements.back().get() == borderBox.element) {
    dropBorderBox();
  }

  setCurrentPageVisibleOffset(visibleOffset);  // only takes effect on a still-empty page
  if (carry.lines > 0 && !currentPage->elements.empty()) {
    // The last line left on the page now defines its bottom for bottom alignment.
    const auto& last = static_cast<const PageLine&>(*currentPage->elements.back());
    const TextBlock& block = *last.getBlock();
    const int lastFontId = block.getBlockStyle().fontId != 0 ? block.getBlockStyle().fontId : fontId;
    currentLineHeight = static_cast<int16_t>(renderer.getLineHeight(lastFontId, lineCompression) +
                                             block.getRubyShift(renderer.getFontAscenderSize(lastFontId)));
    currentPageContentBottom = static_cast<int16_t>(currentPage->elements.back()->yPos + currentLineHeight);
  }
  // The box's part on this page ends at the last line that stayed and loses the edge the
  // break cuts through. The remainder opens a new box on the first line this block places
  // on the next page; lines the break carries across stay outside it, because the carry
  // can also move a heading that the box does not cover.
  if (borderBox.element != nullptr) {
    closeBorderBox(currentPageContentBottom, true);
    borderBoxContinues = true;
  }
  completeCurrentPage(true);  // a filled page is never the chapter's final page
  completedPageCount++;
  if (hasFailed()) return;

  currentPage = std::move(nextPage);
  currentPageNextY = 0;
  currentPageContentBottom = 0;
  currentPageHasGridTable = false;
  currentLineHeight = carry.lines > 0 ? carriedLineHeight : 0;
  currentPageVisibleOffsetSet = false;
  keepWithNextLines = 0;
  if (carriedCap) {
    carriedCap->yPos = static_cast<int16_t>(carriedCap->yPos - carriedTop);
    dropCap.element = static_cast<PageDropCap*>(carriedCap.get());
    currentPage->elements.push_back(std::move(carriedCap));
    // The cap's anchor is the first line that travelled with it.
    dropCap.line = carry.lines > 0 ? carried[0].get() : nullptr;
  }
  for (size_t i = 0; i < carry.lines; ++i) {
    carried[i]->yPos = static_cast<int16_t>(carried[i]->yPos - carriedTop);
    setCurrentPageVisibleOffset(carriedOffsets[i]);
    currentPage->elements.push_back(std::move(carried[i]));
  }
  if (carry.lines > 0) {
    currentPageNextY = static_cast<int16_t>(carriedBottom - carriedTop);
    currentPageContentBottom = currentPageNextY;
    if (verticalBottomAlign) {
      for (size_t i = 0; i < currentPage->links.size(); ++i) currentPageLinkLines[i] = carriedLinkLines[i];
    }
  }
  paragraphLinesOnPage = carry.paragraphLines;
  for (size_t i = 0; i < carry.lines; ++i) {
    // Rebase the cursors onto the new page's list: it starts at index 0.
    recentFootnoteStarts[i] =
        static_cast<uint8_t>(recentFootnoteStarts[recentLineCount - carry.lines + i] - carriedFootnoteStart);
    recentLineOffsets[i] = carriedOffsets[i];
  }
  recentLineCount = carry.lines;
}

void ChapterHtmlSlimParser::applyVerticalBottomAlign(Page* page) {
  if (!verticalBottomAlign || !page || currentPageHasGridTable || page->elements.empty()) return;
  // Only pages made entirely of text lines are redistributed; a page carrying
  // an image, a horizontal rule or a border box keeps its fixed layout.
  int lineCount = 0;
  for (const auto& el : page->elements) {
    if (el->getTag() != TAG_PageLine) return;
    ++lineCount;
  }
  // currentPageContentBottom is the exact cursor after the last line push, so a
  // trailing paragraph gap is not mistaken for space already consumed.
  const auto plan = pageBottomAlign::plan(viewportHeight, currentPageContentBottom, lineCount, currentLineHeight);
  if (!plan.distribute) return;

  // Line i shifts down by i*gap (+1 px for the first `remainder` lines), and its
  // links move with it. Link indices follow line insertion order, including
  // raised and ruby links.
  int lineIndex = 0;
  size_t linkIndex = 0;
  for (auto& el : page->elements) {
    const int shift = pageBottomAlign::shiftFor(plan, lineIndex);
    if (shift != 0) el->yPos = static_cast<int16_t>(el->yPos + shift);
    while (linkIndex < page->links.size() && currentPageLinkLines[linkIndex] == lineIndex) {
      if (shift != 0) page->links[linkIndex].y = static_cast<int16_t>(page->links[linkIndex].y + shift);
      ++linkIndex;
    }
    ++lineIndex;
  }
}

void ChapterHtmlSlimParser::applyBlockFontScale(BlockStyle& blockStyle, const CssStyle& cssStyle,
                                                const char* tagName) const {
  // Parent scale is the innermost open block's inherited scale.
  const float parentScale = blockStyleStack.empty() ? 1.0f : blockStyleStack.back().fontScale;
  float scale = parentScale;
  if (cssStyle.hasFontSize()) {
    // rem is relative to the reader's body size; every other unit is relative to
    // the parent's resolved size (upstream 0305aaa6).
    scale = cssStyle.fontSize.unit == CssUnit::Rem ? cssStyle.fontSize.value : parentScale * cssStyle.fontSize.value;
  } else if (tagName[0] == 'h' && tagName[1] >= '1' && tagName[1] <= '6' && tagName[2] == '\0') {
    scale = parentScale * HEADING_FONT_SCALES[tagName[1] - '1'];
  }
  blockStyle.fontScale = std::clamp(scale, MIN_BLOCK_FONT_SCALE, MAX_BLOCK_FONT_SCALE);
  blockStyle.fontScaleDefined = true;
}

int ChapterHtmlSlimParser::fontIdForScale(const float scale) const {
  if (blockFonts == nullptr) return 0;
  return blockFonts->resolveBlockFont(scale);
}

// Opens a per-word face run for an inline `font-size` (layout M5b). Block elements keep
// their M2 behaviour, and a sizing span that holds a whole block stays block-level, so
// neither carves out runs.
void ChapterHtmlSlimParser::beginInlineFontRun(const char* name, const CssStyle& cssStyle) {
  if (!cssStyle.hasFontSize() || isHeaderOrBlock(name) || strcmp(name, "hr") == 0) return;
  const bool wholeBlock =
      tableDepth == 0 && partWordBufferIndex == 0 && currentTextBlock && currentTextBlock->isEmpty() &&
      (!inlineSize.valid || inlineSize.open);
  if (wholeBlock) return;
  const float parentScale = inlineFontStack.empty()
                                ? (blockStyleStack.empty() ? 1.0f : blockStyleStack.back().fontScale)
                                : inlineFontStack.back().scale;
  const float scale = cssStyle.fontSize.unit == CssUnit::Rem ? cssStyle.fontSize.value
                                                             : parentScale * cssStyle.fontSize.value;
  const float clamped = std::clamp(scale, MIN_BLOCK_FONT_SCALE, MAX_BLOCK_FONT_SCALE);
  const int32_t resolved = fontIdForScale(clamped);
  if (resolved == 0 || resolved == fontId) return;  // same face as the block: no run
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
    if (hasFailed()) return;
    nextWordContinues = true;
  }
  inlineFontStack.push_back({depth, resolved, clamped});
  effectiveWordFontId = resolved;
}

int ChapterHtmlSlimParser::prepareBlockFont(ParsedText& text, const float scale) {
  const int resolved = fontIdForScale(scale);
  // 0 is the serialised spelling of "the section's reader font": a block laid out
  // with the reader face after all (no provider, or a scale that snapped back to
  // the reader size) keeps the default and costs nothing on disk.
  text.getBlockStyle().fontId = (resolved != 0 && resolved != fontId) ? resolved : 0;
  return resolved != 0 ? resolved : fontId;
}

void ChapterHtmlSlimParser::makePages() {
  if (hasFailed()) return;
  if (!currentTextBlock) {
    LOG_ERR("EHP", "!! No text block to make pages for !!");
    return;
  }

  // Latch before layout: startNewTextBlock() replaces the block right after
  // this returns, which would otherwise lose its dropped-words flag before
  // parseStep()/finishParse() get to check it.
  if (currentTextBlock->hadDroppedWords()) {
    layoutOom = true;
  }

  if (!currentPage) {
    if (!allocatePage()) return;
  }
  if (!currentTextBlock->isEmpty()) {
    applyPendingPageBreak();
    if (hasFailed()) return;
  }

  // The block's own CSS font-size, or the whole-block inline heuristic that was
  // still valid when this block closed. prepareBlockFont records the chosen face on
  // the block style so every line serialises it and draws with it.
  const float blockScale = inlineSize.valid ? inlineSize.scale : currentTextBlock->getBlockStyle().fontScale;
  const int layoutFontId = prepareBlockFont(*currentTextBlock, blockScale);
  const int lineHeight = renderer.getLineHeight(layoutFontId, lineCompression);

  // A drop cap reserves its column before the lines are broken, so measured width,
  // break points and drawn x positions all describe the same lane.
  if (dropCap.scale256 != 0 && !currentTextBlock->isEmpty()) {
    layoutDropCap(*currentTextBlock, layoutFontId, lineHeight);
  }

  // Apply top spacing before the paragraph (stored in pixels)
  const BlockStyle& blockStyle = currentTextBlock->getBlockStyle();
  if (blockStyle.marginTop > 0) {
    currentPageNextY += blockStyle.marginTop;
  }
  if (blockStyle.paddingTop > 0) {
    currentPageNextY += blockStyle.paddingTop;
  }

  // Calculate effective width accounting for horizontal margins/padding
  const int horizontalInset = blockStyle.totalHorizontalInset();
  const uint16_t effectiveWidth =
      (horizontalInset < viewportWidth) ? static_cast<uint16_t>(viewportWidth - horizontalInset) : viewportWidth;

  // Only a block laid out here counts its lines for orphan/widow control; table
  // rows push lines through the same helper but are never carried.
  layoutParagraph = currentTextBlock.get();
  // A new block always draws its full top edge, even right after a cut one.
  borderBoxContinues = false;
  const bool laidOut = currentTextBlock->layoutAndExtractLines(
      renderer, layoutFontId, effectiveWidth,
      [this](std::unique_ptr<TextBlock> textBlock, const uint32_t offset, const bool paragraphFinal) {
        textBlock->setParagraphIndex(currentBlockParagraphIndex);
        textBlock->setParagraphFinal(paragraphFinal);
        return addLineToPage(std::move(textBlock), offset);
      },
      true, characterSpacing, wordSpacingPercent);
  layoutParagraph = nullptr;
  // The block's lines end here (or at the page break that cut it): the box spans its
  // last pushed line. Pages that carry a box keep their fixed layout -- bottom-aligned
  // redistribution only moves text lines.
  closeBorderBox(currentPageContentBottom, false);
  if (!laidOut) {
    failAllocation("page layout");
    return;
  }
  if (hasFailed()) return;
  // Latch again after layout: extractLine can drop a whole line (TextBlock
  // arena OOM) during the call above, after the pre-layout latch ran, and the
  // block is replaced right after this returns.
  if (currentTextBlock->hadDroppedWords()) {
    layoutOom = true;
  }

  // A heading's lines on this page wait to move with the first line of what follows.
  keepWithNextLines =
      page_break_policy::armKeepWithNext(blockStyle.keepWithNext, keepWithNextLines, paragraphLinesOnPage);
  paragraphLinesOnPage = 0;

  // Fallback: transfer any remaining pending footnotes to current page.
  // Normally addLineToPage handles this via word-index tracking, but this catches
  // edge cases where a footnote's word index equals the exact block size.
  if (!pendingFootnotes.empty() && currentPage) {
    for (const auto& [idx, fn] : pendingFootnotes) {
      currentPage->addFootnote(fn.number, fn.href);
    }
    pendingFootnotes.clear();
  }

  // Apply bottom spacing after the paragraph (stored in pixels)
  if (blockStyle.marginBottom > 0) {
    currentPageNextY += blockStyle.marginBottom;
  }
  if (blockStyle.paddingBottom > 0) {
    currentPageNextY += blockStyle.paddingBottom;
  }

  // Extra paragraph spacing: 0=off, else 0.5x/0.75x/1x/1.25x/1.5x line height.
  if (extraParagraphSpacing > 0) {
    constexpr float EXTRA_PARAGRAPH_SPACING_FACTORS[] = {0.0f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f};
    const float factor = extraParagraphSpacing < std::size(EXTRA_PARAGRAPH_SPACING_FACTORS)
                             ? EXTRA_PARAGRAPH_SPACING_FACTORS[extraParagraphSpacing]
                             : 1.5f;
    currentPageNextY += static_cast<int16_t>(lineHeight * factor);
  }
  // The cap belongs to the block that just placed its lines; the next one starts plain.
  resetDropCap();
}
