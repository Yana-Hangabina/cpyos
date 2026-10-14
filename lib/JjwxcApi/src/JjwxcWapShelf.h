// JJWXC WAP (m.jjwxc.net) bookshelf parsing: `GET /my/fav`.
//
// The WAP shelf is a server-rendered HTML list, not JSON, so this is the HTML
// counterpart of ShelfParser in JjwxcProtocol.h. One `<li>` inside
// `<ul id="favul">` is one book:
//
//   <ul id="favul">
//     <li readingorbookmarktime='1614168098' chapterlastposttime='1569418760'>
//       <a href="/book2/NNNNNNN" class="" >TITLE</a>
//       <span class="haveupdate">(UPDATED)</span>          <!-- optional -->
//       - <a href="/wapauthor/NNNNNNN">AUTHOR</a>
//       &nbsp; -&nbsp;
//       <a href="/my/delbook?novelid=NNNNNNN"><span style="color: #ACABAB">[DEL]</span></a>
//     </li>
//     ...
//     <li style="font-size:14px;"> ...pagination... </li>   <!-- NOT a book -->
//   </ul>
//
// Three rules this file exists to enforce, all measured against a live capture:
//
//   - One record per `<li>`, never per link. Some rows carry TWO `/book2/` anchors
//     (a series/related-work label beside the title, both pointing at the same
//     novel id). The capture has 33 `/book2/` hrefs across 30 rows, so counting
//     links yields 33 books for a 30-book shelf and duplicates three of them.
//     The first anchor in the row is the one kept.
//   - The trailing `<li>` is the pager, and it lives INSIDE `favul`. It has no
//     `/book2/` anchor, which is what distinguishes it -- not its position, and
//     not its `style` attribute.
//   - `coverUrl`, `chapterCount`, `lastChapterId` and `lastChapterName` are NOT in
//     this page and are left empty/zero rather than guessed at. The caller fills
//     them from `https://app-cdn.jjwxc.net/androidapi/novelbasicinfo?novelId=N`,
//     which needs no credential at all (verified: HTTP 200, 190 chapters x 32
//     fields per chapter, anonymous). Inventing a cover URL from the novel id
//     would be a guess that renders as a broken thumbnail.
//
// No heap, no STL containers, no Arduino/ESP/wolfSSL headers: the whole parse runs
// out of fixed stack arrays so it can be built and tested on the host, and so it
// costs the firmware nothing in internal RAM (~50 KB free, of which the display
// needs 45 KB contiguous).
//
// The input must already be UTF-8. The live response is GB18030; transcoding is
// the app layer's job (TxtEncoding::transcodeGbkInPlace), because that is where the
// firmware's transcoder and its scratch buffer live.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace jjwxc {

// Field-for-field identical to jjwxc::ShelfEntry (JjwxcProtocol.h), and therefore
// trivially copyable to it.
//
// It is redeclared rather than included because JjwxcProtocol.h pulls in
// <StreamingJsonParser.h> and <memory>, and this parser needs neither: dragging the
// JSON SAX library into a pure HTML scanner would put it on the include path of
// every host test for no reason. The integration point (where both headers are
// visible) should carry
//   static_assert(sizeof(jjwxc::WapShelfEntry) == sizeof(jjwxc::ShelfEntry));
// before memcpy-ing between them, so a future field added to only one of the two
// fails the build instead of silently shifting offsets.
struct WapShelfEntry {
  char novelId[16] = {};
  char novelName[96] = {};
  char authorName[48] = {};
  // Not present on the WAP shelf page. Left empty; filled by the caller from
  // app-cdn's anonymous novelbasicinfo.
  char coverUrl[192] = {};
  char lastChapterName[64] = {};
  // Not present on the WAP shelf page. Left zero; filled by the caller from
  // app-cdn's anonymous novelbasicinfo / chapterList.
  uint32_t chapterCount = 0;
  uint32_t lastChapterId = 0;
  // Unix seconds, taken from the row's `chapterlastposttime` attribute. 0 when the
  // attribute is absent or is not a form this parser recognises -- see
  // parseShelfTimestamp() below for exactly which forms those are.
  uint32_t lastChapterTime = 0;
  // Non-zero when the row carries the site's own "has updates" marker.
  uint8_t renewStatus = 0;
};

// Same shape as ShelfSink in JjwxcProtocol.h: a plain function pointer plus a void*
// context, never std::function. `index` is 0-based over the rows this call emitted.
// Returning false stops the walk immediately and parseWapShelf() returns the count
// emitted so far, which is how a caller with a full buffer says "enough".
using WapShelfSink = bool (*)(void* ctx, const WapShelfEntry& entry, size_t index);

// What the page's pager said. All three are 0 when the page carries no pager at
// all, which is the normal case for a single-page shelf.
struct WapShelfPage {
  // The page this document claims to be. Taken from the highlighted pager entry
  // (`background-color:blue`), or from `requestedPage` when the caller supplied one.
  // 0 means it could not be determined, in which case `next` is forced to 0 rather
  // than guessed at: guessing would send the caller back to a page it has already
  // read, and a shelf that re-reads page 1 forever looks exactly like a hang.
  uint32_t current = 0;
  // The page to fetch next, or 0 when there is none.
  uint32_t next = 0;
  // The highest page number the pager links to, i.e. the last page. 0 when unknown.
  // Note this is the highest number LINKED, which the observed pager reaches via an
  // explicit "last page" entry; a pager that only ever showed `prev 1 2 3 next`
  // would report 3 here, not the true total.
  uint32_t max = 0;
};

// Parses one `/my/fav` document. Returns the number of entries handed to `sink`.
//
// `pageOut` may be null. `requestedPage` is the page number the caller asked the
// server for (1-based); pass 0 to let the parser read it off the highlighted pager
// entry. Supplying it is the more robust route -- the caller knows what it
// requested, while the highlight is only ever observed on one capture.
//
// Returns 0 for a document with no `favul`, which is also what an expired session
// looks like: `/my/fav` answers a dead `sid` with a 302 to `/my/login`, so the
// caller must treat "0 entries" as ambiguous between "empty shelf" and "not logged
// in" and resolve it from the HTTP status, not from this return value.
size_t parseWapShelf(const char* html, size_t len, WapShelfSink sink, void* ctx, WapShelfPage* pageOut = nullptr,
                     uint32_t requestedPage = 0);

// --- exposed for tests -------------------------------------------------------

// `chapterlastposttime` / `readingorbookmarktime` attribute value -> unix seconds.
//
// The live capture settles the format question: all 30 rows carry a bare 10-digit
// decimal string, already unix seconds, so the normal path is a digit scan with no
// calendar arithmetic and therefore no timezone to get wrong. The page's own
// JavaScript compares these two attributes numerically, which corroborates it.
//
// A `YYYY-MM-DD[ HH:MM[:SS]]` string is also accepted, interpreted as UTC via
// Howard Hinnant's civil-days formula. That is the convention this repo already
// uses in three places (src/util/TimeUtils.cpp, lib/hal/HalClock.cpp and
// freeink-sdk/libs/hardware/Rtc/src/Rtc.cpp), and the reason is written down there:
// `mktime()` is local-time and `timegm()` is not declared by the newlib `<time.h>`
// this project builds against, so a civil-days formula is the only
// timezone-independent route. The device has no meaningful local timezone anyway.
//
// Limitation of that fallback, stated plainly because it is a real bias: JJWXC is a
// UTC+8 site, so a date-only value is CST wall-clock midnight read as UTC midnight,
// which is 8 hours earlier than the instant it names. It is only reached for a form
// the live page does not emit, and it is deliberately NOT "fixed" by adding 8h --
// that would be a guess about a format nobody has observed. Anything unrecognised
// returns 0, matching the "leave it zero rather than invent it" rule above.
uint32_t parseShelfTimestamp(const char* s, size_t len);

// Number of `/book2/` anchors in one row. Exposed so a test can pin the "two
// anchors, one record" rule to a synthetic row instead of only to the live capture.
size_t countShelfRowLinks(const char* li, size_t len);

}  // namespace jjwxc
