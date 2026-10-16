#include "LibraryListActivity.h"

#include <Bitmap.h>
#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryText.h>
#include <Logging.h>
#include <Memory.h>
#include <PinyinDb.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "InxItemLayout.h"
#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "components/icons/headerIcons.h"
#include "components/icons/listIcons.h"
#include "components/icons/search32.h"
#include "fontIds.h"
#include "util/BookCacheUtils.h"
#include "util/BookCoverLoader.h"

namespace fui = freeink::ui;

namespace {
constexpr int SIDE_PADDING = 12;
constexpr unsigned long LONG_PRESS_MS = 1000;
// CPY: the source-chip row under the duck band (design frame 03: 8px top,
// 56px chips, 18px bottom). The legacy header band (metrics.headerHeight) is
// a title band; with the title in the duck band it reads as dead air, so the
// search/refresh action buttons share this row at its right end.
constexpr int16_t kCpyChipsRowHeight = 82;
constexpr int16_t kCpyChipHeight = 56;
// Gap/pad trimmed from 14/28 when the fourth chip (微信读书) joined: at the
// old metrics the row ran past the search/refresh buttons' band.
constexpr int16_t kCpyChipGap = 10;
constexpr int16_t kCpyChipPadX = 18;
constexpr int16_t kCpyChipsSidePad = 32;  // matches the band's kRowPadding
constexpr int16_t kCpyChipRadius = kCpyChipHeight / 2;

// CPY cover grid (design frame 03): 32px side padding, 24px between cells,
// a 254px-tall cover, then a 44px title strip under each row (10px gap,
// 26px breath) -- the mockup's own numbers. The mockup's 26px serif "spine"
// column is retired along with all vertical titles (user feedback,
// 2026-10-16): covers now fill the full cell width.
constexpr int16_t kGridSidePad = 32;
constexpr int16_t kGridCellGap = 24;

// CJK-aware greedy wrap for the coverless placeholder. GfxRenderer's
// wrappedText only breaks on spaces, and a title like "CrossMux用户手册" is a
// single word to it — it truncated to "CrossM…" in the grid (sim review,
// 2026-10-16). Breaks per grapheme, trimming trailing spaces; when the line
// budget runs out the remainder gets the usual ellipsis.
std::vector<std::string> wrapCoverTitle(const GfxRenderer& renderer, const int fontId, const char* text,
                                        const int maxWidth, const int maxLines) {
  std::vector<std::string> lines;
  if (text == nullptr || maxWidth <= 0 || maxLines <= 0) return lines;
  std::string line;
  for (const char* p = text; *p != '\0';) {
    const auto c = static_cast<unsigned char>(*p);
    const int len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    std::string next = line;
    next.append(p, static_cast<size_t>(len));
    if (!line.empty() && renderer.getTextWidth(fontId, next.c_str()) > maxWidth) {
      while (!line.empty() && line.back() == ' ') line.pop_back();
      lines.push_back(line);
      line.assign(p, static_cast<size_t>(len));
    } else {
      line.swap(next);
    }
    p += len;
  }
  if (!line.empty()) lines.push_back(line);
  if (static_cast<int>(lines.size()) > maxLines) {
    std::string rest;
    for (size_t i = static_cast<size_t>(maxLines) - 1; i < lines.size(); ++i) {
      if (!rest.empty()) rest += ' ';
      rest += lines[i];
    }
    lines.resize(static_cast<size_t>(maxLines) - 1);
    lines.push_back(renderer.truncatedText(fontId, rest.c_str(), maxWidth));
  }
  return lines;
}
constexpr int16_t kGridCoverHeight = 254;
constexpr int16_t kGridStripHeight = 44;
constexpr int16_t kGridStripGapTop = 10;
constexpr int16_t kGridRowGapBottom = 26;
constexpr int16_t kGridTopInset = 10;
constexpr int16_t kGridRowPitch =
    kGridCoverHeight + kGridStripGapTop + kGridStripHeight + kGridRowGapBottom;
constexpr int16_t kGridCoverRadius = 4;
constexpr int16_t kGridStripRadius = 12;

constexpr int RECENT_TAB = 0;
constexpr int TITLE_TAB = 1;
constexpr int AUTHOR_TAB = 2;
constexpr int TAB_SLOTS = AUTHOR_TAB + 1;

constexpr bool isDescending(const library::SortOrder order) {
  return order == library::SortOrder::RecentDesc || order == library::SortOrder::TitleDesc ||
         order == library::SortOrder::AuthorDesc;
}

constexpr bool isRecentSort(const library::SortOrder order) {
  return order == library::SortOrder::RecentAsc || order == library::SortOrder::RecentDesc;
}

constexpr bool isAuthorSort(const library::SortOrder order) {
  return order == library::SortOrder::AuthorAsc || order == library::SortOrder::AuthorDesc;
}

constexpr library::SortOrder orderForTab(const int tab, const uint8_t descendingTabs) {
  const bool descending = (descendingTabs & (1u << tab)) != 0;
  if (tab == TITLE_TAB) return descending ? library::SortOrder::TitleDesc : library::SortOrder::TitleAsc;
  if (tab == AUTHOR_TAB) return descending ? library::SortOrder::AuthorDesc : library::SortOrder::AuthorAsc;
  return descending ? library::SortOrder::RecentDesc : library::SortOrder::RecentAsc;
}

const char* tabLabelFor(const int tab) {
  if (tab == TITLE_TAB) return tr(STR_LIBRARY_TAB_TITLE);
  if (tab == AUTHOR_TAB) return tr(STR_LIBRARY_TAB_AUTHOR);
  return tr(STR_LIBRARY_TAB_RECENT);
}

// A query the Pinyin matcher can read: ASCII letters, digits, whitespace, or
// the two precomposed ü forms. Anything else (punctuation, other scripts)
// keeps the fold semantics alone, which is both the old behaviour and the
// matcher's own contract — it refuses queries it cannot spell.
bool looksLikePinyinQuery(const std::string& query) {
  bool sawUnit = false;
  for (size_t i = 0; i < query.size();) {
    const unsigned char c = static_cast<unsigned char>(query[i]);
    if (c < 0x80) {
      const bool unit = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
      if (!unit && c != ' ' && c != '\t') return false;
      sawUnit |= unit;
      i++;
      continue;
    }
    // U+00FC ü / U+00DC Ü, the only non-ASCII letters the matcher accepts.
    if (c == 0xC3 && i + 1 < query.size() &&
        (static_cast<unsigned char>(query[i + 1]) == 0xBC || static_cast<unsigned char>(query[i + 1]) == 0x9C)) {
      sawUnit = true;
      i += 2;
      continue;
    }
    return false;
  }
  return sawUnit;
}

}  // namespace

LibraryListActivity::LibraryListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiTabListActivity("Library", renderer, mappedInput, true) {
  // Three short tab labels: a full-slot pill would stretch across a third of
  // the screen, so cap it at the label plus padding (slots stay put).
  tabPillMaxPad = 16;
}

void LibraryListActivity::onEnter() {
  // One lock across the base lifecycle AND the data phase: the base onEnter
  // schedules a paint, and the render task must not read the index or the
  // filter before they are in place. The rebuild also needs the lock: the
  // render task's SD-loaded fonts read glyph data at draw time, and the walk
  // needs the card to itself.
  RenderLock lock(*this);
  UiTabListActivity::onEnter();
  app.on(ACTION_SEARCH, &LibraryListActivity::searchActionTrampoline, this);
  app.on(ACTION_REBUILD, &LibraryListActivity::rebuildActionTrampoline, this);
  app.on(ACTION_BACK, &LibraryListActivity::backActionTrampoline, this);
  app.on(ACTION_CHIP, &LibraryListActivity::chipActionTrampoline, this);
  app.on(ACTION_SORT, &LibraryListActivity::sortActionTrampoline, this);

  // Recent is backed by the resident store. Prune before opening the index so
  // its persistence write never overlaps the long-lived index reader.
  if (RECENT_BOOKS.pruneMissing()) RECENT_BOOKS.saveToFile();

  // Rebuild when the index is missing, invalid, or was built with the other
  // metadata mode. Otherwise entering the screen stays instant.
  const bool readMetadata = SETTINGS.libraryUseMetadata != 0;
  const bool rebuildNeeded = library::isLibraryIndexDirty() || !index.open(library::libraryIndexPath()) ||
                             index.header().metadataEnabled != readMetadata;
  if (rebuildNeeded) {
    index.close();
    GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
    rebuildIndex();
    if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot open library index");
  }
  degraded = index.isOpen() && index.ranksDegraded();
  if (index.isOpen() && index.dedupDegraded()) {
    LOG_ERR("LIB", "index was built without duplicate detection");
  }
  resolvePinned();

  // Entered while Confirm was still held (typical when launched from the home
  // menu): ignore its release, or we would open whatever sits at row 0.
  lockNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  requestUpdate(true);
}

void LibraryListActivity::onExit() {
  index.close();
  Activity::onExit();
}

bool LibraryListActivity::rebuildIndex() {
  library::BuildStats stats;
  const bool ok = library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0);
  if (!ok) {
    LOG_ERR("LIB", "index build failed");
    return false;
  }
  LOG_INF("LIB", "reconciled: %u unchanged, %u added, %u renamed, %u removed, %u enriched (%u dup, %u unreadable)",
          static_cast<unsigned>(stats.unchanged), static_cast<unsigned>(stats.added),
          static_cast<unsigned>(stats.renamed), static_cast<unsigned>(stats.removed),
          static_cast<unsigned>(stats.enriched), static_cast<unsigned>(stats.duplicatesDropped),
          static_cast<unsigned>(stats.unreadableSkipped));
  if (stats.dedupDegraded) LOG_ERR("LIB", "rebuild completed without duplicate detection");
  return true;
}

void LibraryListActivity::swallowHeldReleases() {
  lockNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  lockNextBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
}

int LibraryListActivity::selectedEntry() const {
  const int entry = ringPos() - 1;
  return entry < 0 ? 0 : entry;
}

// The pinned overlay applies only to the shelf that reads as "what am I up
// to": the unfiltered Recent sort, newest first. A search result is a flat
// list the reader narrowed down on purpose, and the ascending toggle asks for
// oldest-first, which pinned fresh reads would contradict.
int LibraryListActivity::pinnedCount() const {
  if (activeTabIndex != RECENT_TAB || hasFilter() || !isDescending(sortOrder)) return 0;
  return pinnedTotal;
}

void LibraryListActivity::resolvePinned() {
  const auto& books = RECENT_BOOKS.getBooks();
  pinnedTotal = static_cast<uint8_t>(std::min<size_t>(books.size(), RecentBooksStore::MAX_RECENT_BOOKS));
  for (int i = 0; i < pinnedTotal; i++) pinnedAscRows[i] = 0xFFFF;
  if (pinnedTotal > 0 && index.isOpen()) {
    library::BookIdentity identities[RecentBooksStore::MAX_RECENT_BOOKS];
    for (int i = 0; i < pinnedTotal; i++) {
      const std::string& path = books[static_cast<size_t>(i)].path;
      identities[i].pathHash = library::clixPathHash(path.data(), path.size());
      // Size is only a lookup prefilter; 0 (stat failed, e.g. the index handle
      // is the card's one open reader) falls back to hash-only matching.
      identities[i].fileSize = 0;
      HalFile file;
      if (Storage.openFileForRead("LIB", path.c_str(), file)) {
        identities[i].fileSize = static_cast<uint32_t>(file.fileSize());
      }
    }
    if (!index.recentRowsFor(identities, pinnedTotal, pinnedAscRows)) {
      // Without the match the overlay would duplicate every pinned book that is
      // also in the index; better to drop the pins than to show doubles.
      LOG_ERR("LIB", "recent-book lookup failed; overlay disabled");
      pinnedTotal = 0;
    }
  }
  refreshOverlap();
}

void LibraryListActivity::refreshOverlap() {
  overlapCount = 0;
  const int total = static_cast<int>(index.bookCount());
  for (int i = 0; i < pinnedTotal; i++) {
    if (pinnedAscRows[i] == 0xFFFF || pinnedAscRows[i] >= total) continue;
    const uint16_t row =
        isDescending(sortOrder) ? static_cast<uint16_t>(total - 1 - pinnedAscRows[i]) : pinnedAscRows[i];
    overlapRows[overlapCount++] = row;
  }
  std::sort(overlapRows, overlapRows + overlapCount);
}

void LibraryListActivity::openSelectedBook() {
  std::string path;
  if (selectedEntry() < pinnedCount()) {
    const auto& books = RECENT_BOOKS.getBooks();
    if (selectedEntry() >= static_cast<int>(books.size())) return;
    path = books[static_cast<size_t>(selectedEntry())].path;
  } else {
    if (!index.isOpen()) return;
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(selectedEntry())));
    if (ordinal == 0xFFFF) return;

    library::ClixRecord record{};
    if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) {
      LOG_ERR("LIB", "cannot resolve path for row %d", selectedEntry());
      return;
    }
  }
  openBookByPath(path);
}

// Shared by row activation and the options menu: the reader screen this opens
// has its own surfaces; a lingering tap flash would gray an unrelated element
// there. The index handle is released first — on hardware only one reader can
// hold a file open at a time, and the reader is about to open files of its own.
void LibraryListActivity::openBookByPath(const std::string& path) {
  app.clearTapFlash();
  index.close();
  onSelectBook(path);
}

void LibraryListActivity::activateIndex(const int index) {
  if (groupsCollapsed) {
    expandGroup(index);
  } else {
    openSelectedBook();
  }
}

// Row long-press prompts delete wherever grouping does not own the gesture:
// an active search is already a flat list the reader narrowed down on purpose
// ("find it, hold it, delete it"). Unfiltered Title/Author lists keep
// collapse-to-groups. The Recent shelf always opens the row options menu.
bool LibraryListActivity::deleteEligible() const { return !groupsCollapsed && (!query.empty() || !groupable()); }

void LibraryListActivity::onRowLongPress(const int index) {
  if (isRecentSort(sortOrder)) {
    showRecentBookOptions(index);
  } else if (deleteEligible()) {
    promptDeleteBook(index);
  } else if (!groupsCollapsed && groupable()) {
    collapseGroups(index);
  } else {
    activateIndex(index);
  }
}

// Recent-shelf long-press menu (button hold and touch long-press). The first
// rows may come from RecentBooksStore; the rest are index rows sorted by
// modification time. Only store rows can be removed from recents.
void LibraryListActivity::showRecentBookOptions(const int entry) {
  if (entry < 0 || entry >= listCount()) return;

  std::string path;
  std::string title;
  const bool isStoreRow = entry < pinnedCount();
  if (isStoreRow) {
    const auto& books = RECENT_BOOKS.getBooks();
    if (entry >= static_cast<int>(books.size())) return;
    path = books[static_cast<size_t>(entry)].path;
    title = books[static_cast<size_t>(entry)].title;
  } else {
    if (!index.isOpen()) return;
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
    library::ClixRecord record{};
    std::string author;
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record) || !index.readPath(record, path) ||
        !rowTextFor(entry, title, author)) {
      LOG_ERR("LIB", "cannot resolve Recent row %d", entry);
      return;
    }
  }

  const char* STORE_OPTIONS[] = {tr(STR_OPEN), tr(STR_REMOVE_FROM_RECENTS), tr(STR_DELETE), tr(STR_LIBRARY_REBUILD)};
  const char* INDEX_OPTIONS[] = {tr(STR_OPEN), tr(STR_DELETE), tr(STR_LIBRARY_REBUILD)};
  app.clearTapFlash();
  optionPopup.show(tr(STR_LIBRARY), title.c_str(), isStoreRow ? STORE_OPTIONS : INDEX_OPTIONS, isStoreRow ? 4 : 3, 0,
                   [this, path, title, isStoreRow](const int choice) {
                     swallowHeldReleases();
                     switch (choice) {
                       case 0:
                         openBookByPath(path);
                         break;
                       case 1:
                         if (isStoreRow) {
                           promptRemoveRecentBook(path, title);
                         } else {
                           promptDeleteBookByPath(path, title);
                         }
                         break;
                       case 2:
                         if (isStoreRow)
                           promptDeleteBookByPath(path, title);
                         else
                           promptRebuildIndex();
                         break;
                       case 3:
                         if (isStoreRow) promptRebuildIndex();
                         break;
                       default:
                         break;
                     }
                   });
  requestUpdate();
}

// Manual index refresh, same card discipline as the onEnter rebuild: the walk
// wants the card to itself, and the render task must not read the index (or
// the filter) around it.
void LibraryListActivity::promptRebuildIndex() {
  RenderLock lock(*this);
  GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
  index.close();
  rebuildIndex();
  if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot open library index");
  resetAfterRebuild();
  requestUpdate(true);
}

void LibraryListActivity::resetAfterRebuild() {
  // Sort positions, group starts, and pinned rows all point into the old order.
  applyFilter();
  resolvePinned();
  auto& nav = activeNav();
  const int count = listCount();
  if (count == 0) {
    nav.selected = 0;
  } else if (nav.selected > count) {
    nav.selected = count;
  }
  nav.followOnBuild = true;
}

void LibraryListActivity::promptRemoveRecentBook(const std::string& path, const std::string& title) {
  const bool reopenIndex = index.isOpen();
  index.close();
  auto confirmation =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_REMOVE_FROM_RECENTS), title);
  if (!confirmation) {
    LOG_ERR("LIB", "OOM: recent removal confirmation");
    if (reopenIndex && !index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    return;
  }

  startActivityForResult(std::move(confirmation), [this, path, reopenIndex](const ActivityResult& result) {
    swallowHeldReleases();
    if (reopenIndex && !index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    if (!result.isCancelled && RECENT_BOOKS.removeByPath(path)) {
      resolvePinned();
      closeRouting();
      auto& nav = activeNav();
      const int count = listCount();
      if (count == 0) {
        nav.selected = 0;
      } else if (nav.selected > count) {
        nav.selected = count;
      }
      nav.followOnBuild = true;
    }
  });
}

void LibraryListActivity::promptDeleteBook(const int entry) {
  if (!index.isOpen() || entry < 0 || entry >= bookRowCount()) return;
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  if (ordinal == 0xFFFF) return;

  std::string path;
  library::ClixRecord record{};
  if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) {
    LOG_ERR("LIB", "cannot resolve path for row %d", entry);
    return;
  }
  std::string title;
  std::string author;
  rowTextFor(entry, title, author);
  promptDeleteBookByPath(path, title);
}

void LibraryListActivity::promptDeleteBookByPath(const std::string& path, const std::string& title) {
  // The dialog and the delete both want the card; reopen when we resume.
  index.close();
  auto confirmation =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE) + std::string("? "), title);
  if (!confirmation) {
    LOG_ERR("LIB", "OOM: delete confirmation");
    if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    return;
  }

  startActivityForResult(std::move(confirmation), [this, path](const ActivityResult& result) {
    swallowHeldReleases();
    {
      // Same lock rationale as onEnter: the walk wants the card to itself, and
      // the render task must not read the index (or the filter) around the
      // rebuild.
      RenderLock lock(*this);
      if (!result.isCancelled) {
        LOG_DBG("LIB", "deleting %s", path.c_str());
        clearBookCache(path);
        if (!Storage.remove(path.c_str())) LOG_ERR("LIB", "cannot delete %s", path.c_str());
        if (RECENT_BOOKS.removeByPath(path)) RECENT_BOOKS.saveToFile();
        GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
        rebuildIndex();
      }
      if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
      if (!result.isCancelled) {
        resetAfterRebuild();
      }
    }
    if (!result.isCancelled) {
      closeRouting();
      requestUpdate(true);
    }
  });
}

void LibraryListActivity::openSearch() {
  app.clearTapFlash();
  // The Pinyin database (when the card carries one) is read once, here, so the
  // first keystroke never pays for it. A missing resource or no PSRAM is a
  // silent no-op and the search keeps its fold-only behaviour.
  pinyin::PinyinDb::shared().ensureLoaded();
  // No key filtering here on purpose. Greying out the letters that lead nowhere
  // was built, tested on device and removed: a letter you can see but cannot
  // reach reads as a broken keyboard, and the eye keeps returning to it.
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_LIBRARY_SEARCH), query, 48,
                                                           InputType::Text);
  if (!keyboard) {
    LOG_ERR("LIB", "OOM: search keyboard");
    return;
  }
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    swallowHeldReleases();
    if (result.isCancelled) return;
    query = std::get<KeyboardResult>(result.data).text;
    applyFilter();
    auto& nav = activeNav();
    if (!query.empty() && filteredCount == 0 && !degraded) {
      // Up from the tab bar reopens Search even with no results.
      nav.selected = 0;
    } else {
      // A non-empty result belongs to the list: land on
      // its first surviving row, not on the strip.
      nav.selected = 1;
    }
    nav.top = 0;
    requestUpdate();
  });
}

void LibraryListActivity::stepTab(const int direction) {
  const int next = (activeTab() + (direction > 0 ? 1 : TAB_SLOTS - 1)) % TAB_SLOTS;
  selectTab(next, false);
}

void LibraryListActivity::onTabAction(const int index) {
  app.clearTapFlash();
  selectTab(index, true);
}

void LibraryListActivity::selectTab(const int index, const bool toggleIfActive) {
  if (index < 0 || index >= TAB_SLOTS) return;
  if (toggleIfActive && index == activeTab()) descendingTabs ^= static_cast<uint8_t>(1u << index);
  sortOrder = orderForTab(index, descendingTabs);
  // The filter and the overlap rows hold positions in the old order, so they
  // must be rebuilt.
  applyFilter();
  activeTabIndex = index;
  refreshOverlap();
  // Tab changes happen only while the bar owns focus. A tab's remembered row
  // must not pull focus back into the list after the switch.
  auto& nav = activeNav();
  nav.selected = 0;
  nav.top = 0;
  requestUpdate();
}

void LibraryListActivity::toggleSortDirection() { selectTab(activeTab(), true); }

int LibraryListActivity::tabCount() const { return TAB_SLOTS; }

int LibraryListActivity::activeTab() const { return activeTabIndex; }

const char* LibraryListActivity::tabLabel(const int index) const { return tabLabelFor(index); }

fui::TabIndicator LibraryListActivity::tabIndicator(const int index) const {
  if (index != activeTab()) return fui::TabIndicator::None;
  return isDescending(sortOrder) ? fui::TabIndicator::Down : fui::TabIndicator::Up;
}

int LibraryListActivity::bookRowCount() const {
  if (hasFilter()) return static_cast<int>(filteredCount);
  // Pinned books already in the index are skipped below the pins, not doubled;
  // pinned books the index missed still show, so the difference stays split.
  const int pinned = pinnedCount();
  return static_cast<int>(index.bookCount()) + (pinned > 0 ? pinned - overlapCount : 0);
}

int LibraryListActivity::listCount() const { return groupsCollapsed ? static_cast<int>(groupCount) : bookRowCount(); }

// Entry position on screen to row position in the sort order. Identity while
// unfiltered and unpinned, so the shelf costs nothing when nothing is typed.
// With pins active, entries below pinnedCount() belong to the store and must
// not reach this; the rest walk past the pinned books' own sort rows.
int LibraryListActivity::rowFor(const int entry) const {
  if (hasFilter()) {
    if (entry < 0 || entry >= static_cast<int>(filteredCount) || !filtered) return 0;
    return filtered[entry];
  }
  const int pinned = pinnedCount();
  if (pinned == 0) return entry;
  int row = entry - pinned;
  for (int i = 0; i < overlapCount; i++) {
    if (overlapRows[i] <= row) row++;
  }
  return row;
}

bool LibraryListActivity::groupable() const { return !degraded && !isRecentSort(sortOrder) && bookRowCount() > 0; }

uint32_t LibraryListActivity::titleInitialFor(const int entry) {
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  library::ClixRecord record{};
  if (ordinal == 0xFFFF || !index.readRecord(ordinal, record)) return 0;
  return library::foldedGroupInitial(std::string_view(record.fold, record.foldLen));
}

bool LibraryListActivity::buildGroupStarts() {
  const int count = bookRowCount();
  if (count <= 0) return false;
  if (groupCapacity < count) {
    auto starts = makeUniqueNoThrow<uint16_t[]>(static_cast<size_t>(count));
    if (!starts) {
      LOG_ERR("LIB", "cannot allocate %u-byte group map", static_cast<unsigned>(count * sizeof(uint16_t)));
      return false;
    }
    groupStarts = std::move(starts);
    groupCapacity = static_cast<uint16_t>(count);
  }

  groupCount = 0;
  uint32_t previousInitial = 0;
  std::string previousAuthor;
  std::string title;
  std::string author;
  previousAuthor.reserve(128);
  title.reserve(128);
  author.reserve(128);
  for (int entry = 0; entry < count; entry++) {
    bool startsGroup = entry == 0;
    if (isAuthorSort(sortOrder)) {
      rowTextFor(entry, title, author);
      startsGroup = startsGroup || author != previousAuthor;
      previousAuthor = author;
    } else {
      const uint32_t initial = titleInitialFor(entry);
      startsGroup = startsGroup || initial != previousInitial;
      previousInitial = initial;
    }
    if (startsGroup) groupStarts[groupCount++] = static_cast<uint16_t>(entry);
  }
  LOG_DBG("LIB", "group map: %u groups, %u bytes", static_cast<unsigned>(groupCount),
          static_cast<unsigned>(groupCapacity * sizeof(uint16_t)));
  return groupCount > 0;
}

int LibraryListActivity::groupForBook(const int bookEntry) const {
  int group = 0;
  while (group + 1 < groupCount && groupStarts[group + 1] <= bookEntry) group++;
  return group;
}

bool LibraryListActivity::collapseGroups(const int bookEntry) {
  if (!groupable() || !buildGroupStarts()) return false;
  expandedNav = activeNav();
  groupsCollapsed = true;
  auto& nav = activeNav();
  nav.reset(groupForBook(bookEntry) + 1);
  requestUpdate();
  return true;
}

void LibraryListActivity::expandGroup(const int groupEntry) {
  if (!groupsCollapsed || groupEntry < 0 || groupEntry >= groupCount) return;
  const int bookEntry = groupStarts[groupEntry];
  groupsCollapsed = false;
  activeNav() = expandedNav;
  auto& nav = activeNav();
  nav.selected = bookEntry + 1;
  nav.top = bookEntry;
  nav.followOnBuild = true;
  requestUpdate();
}

void LibraryListActivity::restoreExpandedList() {
  if (!groupsCollapsed) return;
  groupsCollapsed = false;
  activeNav() = expandedNav;
  requestUpdate();
}

// One pass over the sort order, keeping what matches. No index, no cache: at the
// 4096-book format cap this is 4096 comparisons of at most 96 bytes. The result
// array is allocated once with the exact upper bound and fails back to an
// explicit message rather than letting vector growth abort the firmware.
void LibraryListActivity::applyFilter() {
  groupsCollapsed = false;
  groupCount = 0;
  filtered.reset();
  filteredCount = 0;
  filterFailed = false;
  gridEpoch++;
  // The header shows the active query in place of the screen title, so the
  // reader can see what narrowed the list without reopening the keyboard.
  headerSearchTitle = query.empty() ? std::string() : "“" + query + "”";
  if (!hasFilter()) return;

  const std::string needle = library::fold(query);
  const bool chipOn = chipFilter != SourceChip::All;
  // A Latin query also runs the Pinyin matcher, so "dushu" reaches 读书 and "ds"
  // its initials. It is deliberately an extra channel, not a replacement: the
  // fold match above still answers English titles, and a matcher miss costs
  // only CPU — the per-book author read below stays exactly as before.
  const pinyin::PinyinTables* pinyinTables =
      (looksLikePinyinQuery(query) && pinyin::PinyinDb::shared().loaded()) ? &pinyin::PinyinDb::shared().tables()
                                                                           : nullptr;
  const int total = static_cast<int>(index.bookCount());
  if (total <= 0) return;

  auto matches = makeUniqueNoThrow<uint16_t[]>(static_cast<size_t>(total));
  if (!matches) {
    LOG_ERR("LIB", "cannot allocate %u-byte search result buffer", static_cast<unsigned>(total * sizeof(uint16_t)));
    filterFailed = true;
    return;
  }

  uint16_t matchCount = 0;
  std::string author;
  std::string path;
  for (int row = 0; row < total; row++) {
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(row));
    library::ClixRecord record{};
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record)) continue;
    if (chipOn) {
      // Source predicate: the three named chips select disjoint folders —
      // /JJWXC/ (the app's export shelf), /WeRead/ (books WeRead fully
      // downloaded to the card) and 本地 (everything else the index picked up).
      path.clear();
      if (!index.readPath(record, path)) continue;
      const bool isJjwxc = path.rfind("/JJWXC/", 0) == 0;
      const bool isWeRead = path.rfind("/WeRead/", 0) == 0;
      switch (chipFilter) {
        case SourceChip::Jjwxc:
          if (!isJjwxc) continue;
          break;
        case SourceChip::WeRead:
          if (!isWeRead) continue;
          break;
        case SourceChip::Local:
          if (isJjwxc || isWeRead) continue;
          break;
        case SourceChip::All:
          break;
      }
      if (query.empty()) {
        matches[matchCount++] = static_cast<uint16_t>(row);
        continue;
      }
    }
    if (library::matchesQuery(std::string_view(record.fold, record.foldLen), needle)) {
      matches[matchCount++] = static_cast<uint16_t>(row);
      continue;
    }
    if (pinyinTables != nullptr &&
        pinyinTables->match(record.fold, record.foldLen, query.c_str(), query.size())) {
      matches[matchCount++] = static_cast<uint16_t>(row);
      continue;
    }
    // The stored fold covers the title only, so the author has to be read and
    // folded here. That is the search most worth having: the reader who knows
    // the author usually also knows where the book is, while "emily" finding
    // Alice Hunter is the case the shelf exists to answer.
    author.clear();
    if (index.readAuthor(record, author) &&
        (library::matchesQuery(library::fold(author), needle) ||
         (pinyinTables != nullptr && pinyinTables->match(author.c_str(), author.size(), query.c_str(), query.size())))) {
      matches[matchCount++] = static_cast<uint16_t>(row);
    }
  }
  filtered = std::move(matches);
  filteredCount = matchCount;
}

// Staged back-out, shared by the Back button and the header's back arrow:
// clear the search, expand collapsed groups, return focus to the tabs, then
// leave for home.
void LibraryListActivity::handleBackAction() {
  auto& nav = activeNav();
  if (!query.empty()) {
    query.clear();
    applyFilter();
    nav.selected = 0;
    nav.top = 0;
    requestUpdate();
  } else if (groupsCollapsed) {
    restoreExpandedList();
  } else if (!tabsFocused() && !degraded) {
    // Keep the current list and viewport while returning focus to the tabs.
    nav.selected = 0;
    requestUpdate();
  } else {
    onGoHome();
  }
}

void LibraryListActivity::searchActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->openSearch();
}

void LibraryListActivity::backActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->handleBackAction();
}

void LibraryListActivity::rebuildActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->promptRebuildIndex();
}

void LibraryListActivity::chipActionTrampoline(const fui::ActionEvent& event, void* user) {
  static_cast<LibraryListActivity*>(user)->setSourceChip(event.value);
}

void LibraryListActivity::setSourceChip(const int value) {
  const auto chip = static_cast<SourceChip>(value);
  if (chip == chipFilter) return;
  chipFilter = chip;
  applyFilter();
  auto& nav = activeNav();
  nav.selected = 0;
  nav.top = 0;
  requestUpdate();
}

void LibraryListActivity::sortActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->promptSortMenu();
}

void LibraryListActivity::promptSortMenu() {
  const char* options[] = {tr(STR_LIBRARY_TAB_RECENT), tr(STR_LIBRARY_TAB_TITLE), tr(STR_LIBRARY_TAB_AUTHOR),
                           tr(STR_SORT_REVERSE)};
  app.clearTapFlash();
  optionPopup.show(tr(STR_LIBRARY), tr(STR_LIBRARY), options, 4, activeTabIndex, [this](const int choice) {
    swallowHeldReleases();
    if (choice >= 0 && choice < TAB_SLOTS) {
      selectTab(choice, false);
    } else if (choice == 3) {
      selectTab(activeTabIndex, true);
    }
    requestUpdate();
  });
  // show() itself does not repaint; without this the menu stayed invisible
  // until the next unrelated update (caught in the sim).
  requestUpdate();
}

// Title and author for one entry, read straight from the index. Only ever
// called for rows about to be drawn, so at most a screenful of strings exists
// at once.
void LibraryListActivity::appendSourceSuffix(const int entry, std::string& author) {
  std::string path;
  if (entry < pinnedCount()) {
    const auto& books = RECENT_BOOKS.getBooks();
    if (entry < 0 || entry >= static_cast<int>(books.size())) return;
    path = books[static_cast<size_t>(entry)].path;
  } else {
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
    library::ClixRecord record{};
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record) || !index.readPath(record, path)) return;
  }
  // Subtitle suffix naming the source folder, for both app shelves.
  const char* sourceTag = nullptr;
  if (path.rfind("/JJWXC/", 0) == 0) {
    sourceTag = I18N.get(StrId::STR_JJWXC_TITLE);
  } else if (path.rfind("/WeRead/", 0) == 0) {
    sourceTag = I18N.get(StrId::STR_WEREAD_TITLE);
  }
  if (sourceTag == nullptr) return;
  if (!author.empty()) author += " \xc2\xb7 ";
  author += sourceTag;
}

bool LibraryListActivity::rowTextFor(const int entry, std::string& title, std::string& author, std::string* fileName) {
  title.clear();
  author.clear();
  if (fileName) fileName->clear();
  if (entry < pinnedCount()) {
    const auto& books = RECENT_BOOKS.getBooks();
    if (entry < 0 || entry >= static_cast<int>(books.size())) return false;
    const auto& book = books[static_cast<size_t>(entry)];
    title = book.title;
    author = book.author;
    if (fileName) *fileName = book.path;
    return true;
  }
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  library::ClixRecord record{};
  if (ordinal != 0xFFFF && index.readRecord(ordinal, record)) {
    // The build already decided both fields — from the book's own metadata when
    // it has any, and with one spelling chosen per author across the library.
    // Re-parsing the name here would throw that away, and only works while the
    // name still looks like "Title - Author".
    if (!index.readAuthor(record, author)) author.clear();
    // The stored title when the book gave one, the filename otherwise.
    if (!index.readTitle(record, title) || title.empty()) index.readName(record, title);
    if (fileName) index.readName(record, *fileName);
  }
  if (title.empty()) title = tr(STR_LIBRARY_UNKNOWN_TITLE);
  return true;
}

bool LibraryListActivity::handleCustomInput() {
  if (optionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return true;

  if (lockNextConfirmRelease && mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    lockNextConfirmRelease = false;
    return true;
  }
  if (lockNextBackRelease && mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    lockNextBackRelease = false;
    return true;
  }

  // Shelf scrolling: a vertical swipe steps one screenful, the same travel the
  // held page keys give. The ring model derives the visible window from the
  // focused row, so a screen step IS the scroll gesture here; the strip keeps
  // its swipe inert like every other tab band.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    const int count = listCount();
    if (count > 0 && !tabsFocused()) {
      if (usesCoverGrid()) {
        // Grid: a swipe steps one ROW of covers (design §2.9).
        const int step = swipe == MappedInputManager::SwipeDir::Up ? kGridCols : -kGridCols;
        moveRingTo(std::clamp(selectedEntry() + step, 0, count - 1) + 1);
      } else {
        const auto& nav = activeNav();
        if (swipe == MappedInputManager::SwipeDir::Up) {
          moveRingTo(ButtonNavigator::nextPageIndex(selectedEntry(), count, nav.pageRows()) + 1);
        } else {
          moveRingTo(ButtonNavigator::previousPageIndex(selectedEntry(), count, nav.pageRows()) + 1);
        }
      }
    }
    return true;
  }

  return false;
}

bool LibraryListActivity::handleButtons() {
  const int count = listCount();

  // Every hold action fires at the threshold, mid-hold, including the ones
  // that open a dialog (remove-recent, delete). The release that follows is
  // armed as suppressed by wasLongPressed() and consumed globally by
  // ActivityManager::loop() before any activity runs, so it cannot land in
  // the freshly opened confirmation and select its default.
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, LONG_PRESS_MS)) {
    if (tabsFocused()) {
      if (!degraded) toggleSortDirection();
    } else if (isRecentSort(sortOrder)) {
      showRecentBookOptions(selectedEntry());
    } else if (deleteEligible()) {
      if (count > 0) promptDeleteBook(selectedEntry());
    } else if (!usesCoverGrid() && !groupsCollapsed && groupable()) {
      // Grouping is a list-mode concept; the grid stays flat.
      collapseGroups(selectedEntry());
    } else {
      activateIndex(selectedEntry());
    }
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    handleBackAction();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (tabsFocused()) {
      stepTab(1);
      return true;
    }
    if (count > 0) activateIndex(selectedEntry());
    return true;
  }

  return false;
}

void LibraryListActivity::navigateButtons() {
  const int count = listCount();
  auto& nav = activeNav();
  if (mappedInput.wasPressed(MappedInputManager::Button::NavNext) ||
      mappedInput.wasPressed(MappedInputManager::Button::NavPrevious)) {
    navigationStartedOnTabs = tabsFocused();
  }
  buttonNavigator.onNextPress([this, count] {
    if (count > 0) moveRingTo(ringPos() == count ? 1 : ringPos() + 1);
  });
  buttonNavigator.onPreviousPress([this, count] {
    if ((!navigationStartedOnTabs || degraded) && count > 0) {
      moveRingTo(ringPos() <= 1 ? count : ringPos() - 1);
    }
  });
  // Search is an activation: defer it so holding Previous can still step tabs.
  buttonNavigator.onPreviousRelease([this] {
    if (navigationStartedOnTabs && tabsFocused() && !degraded) openSearch();
  });
  // A held button steps tabs while the strip has focus (the base behaviour
  // Settings keeps) and page-jumps once the selection is down in the rows,
  // where fast travel through a long shelf is what a hold means.
  buttonNavigator.onNextContinuous([this, count, &nav] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
      stepTab(1);
    } else if (count > 0) {
      moveRingTo(ButtonNavigator::nextPageIndex(selectedEntry(), count, nav.pageRows()) + 1);
    }
  });
  buttonNavigator.onPreviousContinuous([this, count, &nav] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
      stepTab(-1);
    } else if (count > 0) {
      moveRingTo(ButtonNavigator::previousPageIndex(selectedEntry(), count, nav.pageRows()) + 1);
    }
  });
}

void LibraryListActivity::buildRows(UiScreen& screen) {
  auto& nav = activeNav();
  const int count = listCount();
  const bool authorGrouped = isAuthorSort(sortOrder);
  const bool grouped = !isRecentSort(sortOrder);

  fui::ListProps props;
  props.count = static_cast<uint16_t>(count);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.labelText = screen.theme().bodyText;
  props.labelText.maxLines = 1;
  // Breathing room between rows; the dense theme default packs the two-line
  // rows edge-to-edge.
  props.rowGap = std::max<int16_t>(screen.theme().listRowGap, 6);
  props.headerUnderline = false;
  syncTabListViewport(screen, props);

  // Keep one extra entry in the reusable window for a clipped trailing row.
  const size_t cap = static_cast<size_t>(nav.visibleRows > 0 ? nav.visibleRows : 1) + 1;
  if (winTitles.size() < cap) winTitles.resize(cap);
  if (winAuthors.size() < cap) winAuthors.resize(cap);
  if (!groupsCollapsed && winHeaders.size() < cap) winHeaders.resize(cap);
  winItems.clear();
  if (winItems.capacity() < cap) winItems.reserve(cap);

  int rows = 0;
  int headers = 0;
  uint32_t previousInitial = 0;
  std::string rowFile;
  rowFile.reserve(128);
  // Capture this after syncTabListViewport(), which may clamp nav.top.
  const int windowStart = static_cast<int>(props.topIndex);
  for (int entry = windowStart; entry < count && rows < static_cast<int>(cap); entry++) {
    std::string& title = winTitles[static_cast<size_t>(rows)];
    std::string& author = winAuthors[static_cast<size_t>(rows)];
    fui::ListItem item;
    if (groupsCollapsed) {
      const int bookEntry = groupStarts[entry];
      if (authorGrouped) {
        rowTextFor(bookEntry, title, author);
        formatAuthorHeading(author, title);
      } else {
        formatInitialHeading(titleInitialFor(bookEntry), title);
      }
    } else {
      if (!rowTextFor(entry, title, author, &rowFile)) continue;
      uint32_t initial = 0;
      bool startsGroup = false;
      if (authorGrouped) {
        startsGroup = rows == 0 || author != winAuthors[static_cast<size_t>(rows - 1)];
      } else if (grouped) {
        initial = titleInitialFor(entry);
        startsGroup = rows == 0 || initial != previousInitial;
        previousInitial = initial;
      }
      if (startsGroup) {
        std::string& heading = winHeaders[static_cast<size_t>(headers++)];
        if (authorGrouped)
          formatAuthorHeading(author, heading);
        else
          formatInitialHeading(initial, heading);
        item.sectionHeading = heading.c_str();
      }
      if (!authorGrouped) {
        appendSourceSuffix(entry, author);
        if (!author.empty()) item.subtitle = author.c_str();
      }
    }

    item.label = title.c_str();
    // Group headings stay bare; every book row gets its file-type icon.
    if (!groupsCollapsed && !rowFile.empty()) item.icon = listIconFor(UITheme::getFileIcon(rowFile), 32);
    item.actionValue = static_cast<int16_t>(entry);
    winItems.push_back(item);
    rows++;
  }

  props.items = winItems.data();
  props.itemsWindowFirst = static_cast<uint16_t>(windowStart);
  props.itemsWindowCount = static_cast<uint16_t>(winItems.size());
  screen.list(props);
  const int next = nav.drawnRows;
  const auto body = screen.body();
  LOG_DBG("LIB", "page tab=%d top=%d full=%d loaded=%d body=%d..%d next=%d title=%s", activeTabIndex, windowStart,
          nav.drawnRows, rows, body.y, body.bottom(),
          next < rows ? winItems[static_cast<size_t>(next)].actionValue : -1,
          next < rows ? winItems[static_cast<size_t>(next)].label : "<none>");
  LOG_DBG("LIB", "page first=%d title=%s", rows > 0 ? winItems[0].actionValue : -1,
          rows > 0 ? winItems[0].label : "<none>");
}

void LibraryListActivity::formatInitialHeading(uint32_t initial, std::string& out) {
  out.clear();
  if (initial == 0) {
    out.push_back('#');
    return;
  }
  if (initial >= 'a' && initial <= 'z') initial -= 'a' - 'A';
  utf8AppendCodepoint(initial, out);
}

void LibraryListActivity::formatAuthorHeading(const std::string& author, std::string& out) const {
  out = author.empty() ? std::string(tr(STR_LIBRARY_UNKNOWN_AUTHOR)) : author;
  if (author.empty()) return;
  const size_t lastSpace = out.find_last_of(' ');
  if (lastSpace != std::string::npos && lastSpace + 1 < out.size()) {
    out = out.substr(lastSpace + 1) + ", " + out.substr(0, lastSpace);
  }
}

void LibraryListActivity::buildHeader(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto& theme = screen.theme();
  // CPY: the band (drawn by drawChrome) owns duck+title; the fui header here
  // shrinks to the search/refresh action row and rides below the band.
  const bool cpyChrome = UITheme::getInstance().usesCpyLayout();
  const int16_t headerTop =
      cpyChrome ? static_cast<int16_t>(pageContentRect().y) : static_cast<int16_t>(metrics.topPadding);
  fui::HeaderProps header;
  header.title = cpyChrome ? nullptr : headerTitle();
  header.titleText = theme.titleText;
  header.titleText.align = theme.headerTitleAlign;
  header.sidePadding = theme.headerSidePadding;
  header.minTouchSize = theme.minTouchSize;
  header.styles = theme.popup;
  if (header.styles.normal.border.kind == fui::PaintKind::None && theme.headerUnderline > 0) {
    header.styles.normal.border = fui::Paint::solid(fui::Color::Black);
    header.styles.normal.borderWidth = theme.headerUnderline;
  }
  header.trailingStyles = fui::plainStyles(fui::Paint::solid(fui::Color::Black));
  header.borderEdges = fui::EdgeBottom;
  // Same battery/clock band as every GUI.drawHeader screen; the header
  // heights are unified across themes, so the buttons derive from the band.
  GUI.applyHeaderStatus(renderer, header);
  if (cpyChrome) {
    // The main-tab status strip already carries the clock and battery; the
    // action row below the band must not repeat them. 64px bordered buttons:
    // the un-sized buttons filled the band height (74px, 4px apart) yet read
    // as tiny because the glyphs sat in unbounded white; their 96px min-touch
    // expansions also overlapped, so a tap near the seam could fire the
    // neighbor (device feedback, 2026-10-16). Sizing the button AND its
    // min-touch to 64 keeps the pair metrically disjoint.
    header.status.showBattery = false;
    header.status.clockText = nullptr;
    // Plain style, no edges: the popup style's background fill covered the
    // title band's bottom hairline under the buttons (device feedback: a gap
    // in the rule).
    header.styles = fui::plainStyles(fui::Paint::solid(fui::Color::Black));
    header.borderEdges = fui::EdgesNone;
    header.trailingSize = 64;
    header.minTouchSize = 64;
    header.trailingStyles.normal.border = fui::Paint::solid(fui::Color::Black);
    header.trailingStyles.normal.borderWidth = 2;
    header.trailingStyles.normal.radius = 16;
    // The buttons ride in the title band next to 「书架」 (design frame 03),
    // so they center on the 88px band, not the chip row.
    header.actionOffsetY = static_cast<int16_t>((mainTabLayout().title.height - 8 - header.trailingSize) / 2);
  }
  if (mappedInput.hasTouch() && !cpyChrome) {
    header.leadingIcon = fui::bitmapFromIcon(icon_header_back_32);
    header.leadingAction = ACTION_BACK;
  }
  if (!degraded) {
    // Keep both touch actions together on the right; button boards reach
    // rebuild through the row options menu.
    header.trailingIcon = fui::bitmapFromIcon(icon_search_32);
    header.trailingAction = ACTION_SEARCH;
    if (mappedInput.hasTouch()) {
      header.trailingAdjacentIcon = fui::bitmapFromIcon(icon_refresh_cw_32);
      header.trailingAdjacentAction = ACTION_REBUILD;
    }
    // Vertical placement comes from applyHeaderStatus: buttons center on the
    // unified band.
  }
  const auto frameRect = screen.frame().screen();
  // Header and tabs share a screen-relative boundary, independent of bezel insets.
  if (cpyChrome) {
    // The search/refresh buttons ride at the right end of the 「书架」 title
    // band (design frame 03: the actions share the title row); the chips row
    // below is chips only. 152 wide: two 64px buttons + the SDK's 4px gap +
    // margins.
    constexpr int16_t kIconsBandWidth = 152;
    const Rect band = mainTabLayout().title;
    const int16_t iconsBandX = static_cast<int16_t>(band.x + band.width - 20 - kIconsBandWidth);
    fui::header(screen.frame(),
                fui::Rect{iconsBandX, static_cast<int16_t>(band.y), kIconsBandWidth,
                          static_cast<int16_t>(band.height)}, header);
    drawSourceChips(screen, headerTop);
    return;
  }
  const int16_t headerHeight = static_cast<int16_t>(metrics.headerHeight);
  fui::header(screen.frame(), fui::Rect{frameRect.x, headerTop, frameRect.width, headerHeight}, header);
}

void LibraryListActivity::drawSourceChips(UiScreen& screen, const int rowY) {
  struct ChipDef {
    StrId id;
    SourceChip value;
  };
  const ChipDef chips[] = {
      {StrId::STR_SHELF_FILTER_ALL, SourceChip::All},
      {StrId::STR_SHELF_FILTER_LOCAL, SourceChip::Local},
      // Reuses the app's own title string — no new i18n key for a label that
      // already exists in all 35 languages.
      {StrId::STR_WEREAD_TITLE, SourceChip::WeRead},
      {StrId::STR_SHELF_FILTER_JJWXC, SourceChip::Jjwxc},
  };
  int x = kCpyChipsSidePad;
  // Design: .chips{ padding: 8px 32px 18px }, chip height 56, radius pill,
  // 1px border when idle, solid inverted fill when selected.
  const int y = rowY + 8;
  for (const auto& chip : chips) {
    const char* label = I18N.get(chip.id);
    const int chipWidth = renderer.getTextWidth(UI_10_FONT_ID, label) + kCpyChipPadX * 2;
    const bool selected = chipFilter == chip.value;
    if (selected) {
      renderer.fillRoundedRect(x, y, chipWidth, kCpyChipHeight, kCpyChipRadius, Color::Black);
    } else {
      renderer.fillRoundedRect(x, y, chipWidth, kCpyChipHeight, kCpyChipRadius, Color::White);
      renderer.drawRoundedRect(x, y, chipWidth, kCpyChipHeight, 1, kCpyChipRadius, true);
    }
    const int textY = y + (kCpyChipHeight - renderer.getLineHeight(UI_10_FONT_ID)) / 2;
    renderer.drawText(UI_10_FONT_ID, x + kCpyChipPadX, textY, label, !selected,
                      selected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    screen.frame().hit(
        fui::Rect{static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<int16_t>(chipWidth), kCpyChipHeight},
        ACTION_CHIP, static_cast<int16_t>(chip.value), fui::InputTouch);
    x += chipWidth + kCpyChipGap;
  }

  // Sort dropdown capsule at the row's right end: current order + a drawn
  // triangle (no glyph risk). Tapping opens the order menu (device feedback:
  // one control row, not the old chips + full-slot sort strip).
  {
    const char* sortLabel = tabLabelFor(activeTabIndex);
    const int labelW = renderer.getTextWidth(UI_10_FONT_ID, sortLabel);
    constexpr int kArrow = 20;
    const int capsuleW = labelW + kCpyChipPadX * 2 + kArrow;
    const int capsuleX = renderer.getScreenWidth() - kCpyChipsSidePad - capsuleW;
    renderer.fillRoundedRect(capsuleX, y, capsuleW, kCpyChipHeight, kCpyChipRadius, Color::White);
    renderer.drawRoundedRect(capsuleX, y, capsuleW, kCpyChipHeight, 1, kCpyChipRadius, true);
    const int sortTextY = y + (kCpyChipHeight - renderer.getLineHeight(UI_10_FONT_ID)) / 2;
    renderer.drawText(UI_10_FONT_ID, capsuleX + kCpyChipPadX, sortTextY, sortLabel);
    const int triX = capsuleX + kCpyChipPadX + labelW + 6;
    const int triY = y + kCpyChipHeight / 2;
    const int xs[3] = {triX, triX + 12, triX + 6};
    const int ys[3] = {triY - 4, triY - 4, triY + 5};
    renderer.fillPolygon(xs, ys, 3);
    screen.frame().hit(fui::Rect{static_cast<int16_t>(capsuleX), static_cast<int16_t>(y),
                                 static_cast<int16_t>(capsuleW), kCpyChipHeight},
                       ACTION_SORT, 0, fui::InputTouch);
  }
}

void LibraryListActivity::drawChrome() {
  // CPY: the standard main-tab chrome (status strip, duck title band, tab
  // bar); the legacy fui header stays the title owner for INX and for the
  // pre-integration paths.
  if (!UITheme::getInstance().usesCpyLayout()) return;
  const auto& metrics = UITheme::getInstance().getMetrics();
  // A long search query must not run under the in-band action buttons: the
  // title starts after duck+gap and the buttons own the right ~172px.
  const std::string shownTitle =
      headerSearchTitle.empty()
          ? std::string(tr(STR_LIBRARY))
          : renderer.truncatedText(NOTOSERIF_18_FONT_ID, headerSearchTitle.c_str(),
                                   renderer.getScreenWidth() - 84 - 172 - 16);
  drawPageHeader(Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 shownTitle.c_str());
}

bool LibraryListActivity::usesCoverGrid() const {
  return UITheme::getInstance().usesCpyLayout() &&
         SETTINGS.inxLibraryLayout == static_cast<uint8_t>(InxItemLayout::Icons);
}

void LibraryListActivity::buildCoverGrid(UiScreen& screen) {
  const int count = bookRowCount();
  if (count <= 0) return;

  const int screenWidth = renderer.getScreenWidth();
  const int cellWidth = (screenWidth - 2 * kGridSidePad - (kGridCols - 1) * kGridCellGap) / kGridCols;
  const int coverWidth = cellWidth;
  const fui::Rect body = screen.body();
  const int gridTop = body.y + kGridTopInset;
  const int visibleRows = std::max(1, (static_cast<int>(body.height) - kGridTopInset) / kGridRowPitch);
  const int rows = (count + kGridCols - 1) / kGridCols;

  // Viewport follows the selection a row at a time; it only moves when the
  // focused cell leaves the visible rows (the list's follow model, rowwise).
  const int selRow = selectedEntry() / kGridCols;
  const int maxTopRow = std::max(0, rows - visibleRows);
  gridTopRow = std::clamp(gridTopRow, 0, maxTopRow);
  if (selRow < gridTopRow) {
    gridTopRow = selRow;
  } else if (selRow >= gridTopRow + visibleRows) {
    gridTopRow = selRow - visibleRows + 1;
  }

  const bool showSelection = showMainTabContentSelection();
  const int selected = selectedEntry();
  // Remember what each slot showed last frame: a slot whose entry is
  // unchanged keeps its cover state; anything else restarts at Unchecked, so
  // scrolling re-prewarms the covers that scroll into view.
  int16_t prevSlotEntry[kGridCoverSlots];
  for (int i = 0; i < kGridCoverSlots; i++) {
    prevSlotEntry[i] = gridSlotEntry[i];
    gridSlotEntry[i] = -1;
  }

  for (int row = 0; row < visibleRows; row++) {
    const int rowIndex = gridTopRow + row;
    if (rowIndex >= rows) break;
    const int rowY = gridTop + row * kGridRowPitch;
    std::string rowTitles[kGridCols];
    // A row that does not fill the grid keeps its cells left-aligned; the
    // vacant positions carry NO decoration at all (user direction, 2026-10-
    // 17: no centred rows, no leftover skeleton — the title strip simply
    // ends after the real cells).
    const int rowCols = std::min(kGridCols, count - rowIndex * kGridCols);

    for (int col = 0; col < rowCols; col++) {
      const int entry = rowIndex * kGridCols + col;
      const int cellX = kGridSidePad + col * (cellWidth + kGridCellGap);
      const int coverX = cellX;
      const Rect cover{coverX, rowY, coverWidth, kGridCoverHeight};

      std::string author;
      rowTextFor(entry, rowTitles[col], author);

      const int slot = row * kGridCols + col;
      if (slot < kGridCoverSlots) {
        if (prevSlotEntry[slot] != entry || gridSlotEpoch[slot] != gridEpoch) {
          gridCovers[slot] = GridCover::Unchecked;
          gridCoverPaths[slot].clear();
        }
        gridSlotEntry[slot] = static_cast<int16_t>(entry);
        gridSlotEpoch[slot] = gridEpoch;
        // Cached thumbnails resolve inline so a sort/filter switch redraws
        // covers in the SAME frame when the cache already exists (device
        // feedback: the switch looked delayed); generation stays with the
        // per-frame prewarm below.
        if (gridCovers[slot] == GridCover::Unchecked) {
          std::string bookPath;
          if (slotBookPath(entry, bookPath)) {
            const std::string cached = BookCoverLoader::cachedThumbnail(bookPath, kGridCoverHeight);
            if (!cached.empty()) {
              gridCoverPaths[slot] = cached;
              gridCovers[slot] = GridCover::Ready;
            }
          }
        }
      }

      bool drewCover = false;
      if (slot < kGridCoverSlots && gridCovers[slot] == GridCover::Ready && !gridCoverPaths[slot].empty()) {
        HalFile file;
        if (Storage.openFileForRead("LIB", gridCoverPaths[slot], file)) {
          Bitmap bitmap(file);
          if (bitmap.parseHeaders() == BmpReaderError::Ok && bitmap.getWidth() > 0 && bitmap.getHeight() > 0) {
            drewCover = renderer.drawBitmapCropToFill(bitmap, cover.x, cover.y, cover.width, cover.height);
          }
        }
        if (!drewCover) {
          gridCovers[slot] = GridCover::Missing;
          gridCoverPaths[slot].clear();
        }
      }
      if (!drewCover) {
        // No cover yet: the framed placeholder naming the book horizontally.
        // The vertical spine + inner title reading is retired (user feedback,
        // 2026-10-16): it duplicated the strip below, and on the one real
        // coverless book (the bundled guide's EPUB ships no cover image) it
        // read as a stuck artifact rather than a placeholder.
        renderer.drawRoundedRect(cover.x, cover.y, cover.width, cover.height, 1, kGridCoverRadius, true);
        const auto lines = wrapCoverTitle(renderer, UI_12_FONT_ID, rowTitles[col].c_str(),
                                          std::max(1, cover.width - 32), 4);
        const int lineH = renderer.getLineHeight(UI_12_FONT_ID);
        int ty = cover.y + (cover.height - static_cast<int>(lines.size()) * lineH) / 2;
        for (const auto& line : lines) {
          const int w = renderer.getTextWidth(UI_12_FONT_ID, line.c_str(), EpdFontFamily::BOLD);
          renderer.drawText(UI_12_FONT_ID, cover.x + (cover.width - w) / 2, ty, line.c_str(), true,
                            EpdFontFamily::BOLD);
          ty += lineH;
        }
      }
      if (showSelection && entry == selected) {
        renderer.drawRoundedRect(cover.x - 3, cover.y - 3, cover.width + 6, cover.height + 6, 3,
                                 kGridCoverRadius + 3, true);
      }
      screen.frame().hit(
          fui::Rect{static_cast<int16_t>(cellX), static_cast<int16_t>(rowY), static_cast<int16_t>(cellWidth),
                    kGridCoverHeight},
          ACTION_ROW, static_cast<int16_t>(entry), fui::InputTouch | fui::InputLongPress);
    }

    // Titles strip under the row (design `.strip`): one rounded box with
    // dividers, the book title per cell. The old "01"-style ordinal prefix is
    // retired (user feedback, 2026-10-16): the number says nothing (order
    // changes with the sort) while the title is what identifies the cell.
    const int stripY = rowY + kGridCoverHeight + kGridStripGapTop;
    // The strip spans exactly the cells this row uses — full rows keep the
    // design's full-width band, a partial row ends after its last cell so no
    // empty division marks the vacant slot. Dividers sit mid-gap between
    // neighbouring cells.
    const int stripX0 = kGridSidePad;
    const int stripWidth = rowCols * cellWidth + std::max(0, rowCols - 1) * kGridCellGap;
    renderer.fillRoundedRect(stripX0, stripY, stripWidth, kGridStripHeight, kGridStripRadius, Color::White);
    renderer.drawRoundedRect(stripX0, stripY, stripWidth, kGridStripHeight, 1, kGridStripRadius, true);
    for (int col = 0; col < rowCols; col++) {
      const int slotX = stripX0 + col * (cellWidth + kGridCellGap);
      const int slotW = cellWidth;
      if (col > 0) {
        const int dividerX = slotX - kGridCellGap / 2;
        renderer.drawLine(dividerX, stripY + 1, dividerX, stripY + kGridStripHeight - 2, true);
      }
      const int entry = rowIndex * kGridCols + col;
      const std::string shown = renderer.truncatedText(SMALL_FONT_ID, rowTitles[col].c_str(), slotW - 20);
      const int textY = stripY + (kGridStripHeight - renderer.getLineHeight(SMALL_FONT_ID)) / 2;
      renderer.drawText(SMALL_FONT_ID, slotX + (slotW - renderer.getTextWidth(SMALL_FONT_ID, shown.c_str())) / 2,
                        textY, shown.c_str());
      screen.frame().hit(fui::Rect{static_cast<int16_t>(slotX), static_cast<int16_t>(stripY),
                                   static_cast<int16_t>(slotW), kGridStripHeight},
                         ACTION_ROW, static_cast<int16_t>(entry), fui::InputTouch);
    }
  }

  GUI.drawSideScrollBar(renderer, Rect{0, gridTop, screenWidth, static_cast<int>(body.height) - kGridTopInset}, count,
                        gridTopRow * kGridCols, visibleRows * kGridCols);
}

bool LibraryListActivity::slotBookPath(const int entry, std::string& path) {
  if (entry < pinnedCount()) {
    const auto& books = RECENT_BOOKS.getBooks();
    if (entry < 0 || entry >= static_cast<int>(books.size())) return false;
    path = books[static_cast<size_t>(entry)].path;
    return true;
  }
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  library::ClixRecord record{};
  if (ordinal == 0xFFFF || !index.readRecord(ordinal, record) || !index.readPath(record, path)) return false;
  return true;
}

bool LibraryListActivity::prepareNextGridCover() {
  // Runs after the frame is on the panel: cache probes and coverless books
  // are cheap and all go in one sweep; a book that actually PARSES stops the
  // pass (one generation per frame -- the InxRecent prewarm pattern).
  bool anyReady = false;
  for (int slot = 0; slot < kGridCoverSlots; slot++) {
    if (gridCovers[slot] != GridCover::Unchecked || gridSlotEntry[slot] < 0) continue;
    const int entry = gridSlotEntry[slot];
    std::string path;
    if (!slotBookPath(entry, path)) {
      gridCovers[slot] = GridCover::Unavailable;
      continue;
    }
    bool generated = false;
    std::string thumb;
    {
      GfxRenderer::FrameBufferLoan loan(renderer);
      thumb = BookCoverLoader::ensureThumbnail(path, kGridCoverHeight, &generated);
    }
    if (thumb.empty()) {
      gridCovers[slot] = GridCover::Unavailable;
      continue;
    }
    gridCoverPaths[slot] = thumb;
    gridCovers[slot] = GridCover::Ready;
    anyReady = true;
    if (generated) break;
  }

  // Phase 2, off-screen prefetch: keep walking the WHOLE index one cover per
  // frame, so a later sort or scroll finds its thumbnails already cached
  // (device feedback: switching sort re-generated covers with a visible
  // delay). Probes of cached entries are header reads and walk in one pass;
  // the first uncached book generates and stops the pass, and the frame pump
  // (requestUpdate) drives the next one. Ends for the session once every
  // entry has been seen; an index/filter change (epoch) restarts it.
  if (gridPrefetchEpoch != gridEpoch) {
    gridPrefetchEpoch = gridEpoch;
    gridPrefetchCursor = 0;
    gridPrefetchDone = false;
  }
  const int total = bookRowCount();
  while (!gridPrefetchDone && gridPrefetchCursor < total) {
    std::string path;
    if (!slotBookPath(gridPrefetchCursor, path)) {
      gridPrefetchCursor++;
      continue;
    }
    const int entry = gridPrefetchCursor;
    gridPrefetchCursor++;
    bool visibleSlot = false;
    for (int i = 0; i < kGridCoverSlots; i++) {
      if (gridSlotEntry[i] == entry) {
        visibleSlot = true;  // its own pass owns it
        break;
      }
    }
    if (visibleSlot) continue;
    bool generated = false;
    std::string thumb;
    {
      GfxRenderer::FrameBufferLoan loan(renderer);
      thumb = BookCoverLoader::ensureThumbnail(path, kGridCoverHeight, &generated);
    }
    if (generated) {
      anyReady = true;  // pump the next frame
      break;
    }
  }
  if (gridPrefetchCursor >= total) gridPrefetchDone = true;

  if (anyReady) requestUpdate();
  return true;
}

void LibraryListActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // The position readout owns the line above the hints; rows must not overlap
  // it.
  const int16_t readoutReserved = static_cast<int16_t>(renderer.getLineHeight(SMALL_FONT_ID) + metrics.verticalSpacing);
  buildHeader(screen);
  if (UITheme::getInstance().usesCpyLayout()) {
    // CPY: the page band and the tab bar take the top and bottom bands (drawn
    // by drawChrome); the icon row rides below the band. The list stops above
    // the position readout, which sits in the last line above the tab bar.
    // Button hints only exist on boards without touch, where they still
    // occupy the bottom slot.
    const bool hintsVisible = !mappedInput.hasTouch() && SETTINGS.showButtonHints;
    const Rect page = pageContentRect();
    screen.setContentMarginFromScreen(
        fui::Insets{static_cast<int16_t>(page.y + kCpyChipsRowHeight),
                    static_cast<int16_t>(renderer.getScreenWidth() - page.x - page.width),
                    static_cast<int16_t>(renderer.getScreenHeight() - page.y - page.height + readoutReserved +
                                         (hintsVisible ? metrics.buttonHintsHeight : 0)),
                    static_cast<int16_t>(page.x)});
  } else {
    screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                  static_cast<int16_t>(metrics.buttonHintsHeight + readoutReserved), 0});
  }

  if (!degraded) buildTabBar(screen);
  if (bookRowCount() == 0) {
    // The placeholder is painted by render() after the frame: the theme's
    // drawEmptyState adds the CPY duck backdrop under the message, which a
    // plain centred-text component cannot do.
    return;
  }
  if (usesCoverGrid()) {
    buildCoverGrid(screen);
    return;
  }
  buildRows(screen);
}

// "12/69 books" at the bottom right: which book is selected, out of how many.
//
// NOT a page count. How many rows fit varies with the view (author headings
// consume band height), so a page total grows and shrinks as you scroll. The
// book position is stable by construction, and it answers the question the
// reader actually has: how far in am I, and how much is left.
void LibraryListActivity::drawPositionReadout() const {
  const int count = listCount();
  if (count <= 0) return;

  char buf[32];
  const char* positionFormat = groupsCollapsed ? tr(STR_LIBRARY_GROUP_POSITION) : tr(STR_LIBRARY_POSITION);
  snprintf(buf, sizeof(buf), positionFormat, selectedEntry() + 1, count);
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getTextWidth(SMALL_FONT_ID, buf);
  const int x = renderer.getScreenWidth() - width - SIDE_PADDING;
  // CPY: the tab bar owns the screen bottom, so the readout moves up into
  // the line the content margins reserve above it.
  const Rect page = pageContentRect();
  const int y = UITheme::getInstance().usesCpyLayout()
                    ? page.y + page.height - renderer.getLineHeight(SMALL_FONT_ID) - metrics.verticalSpacing / 2
                    : renderer.getScreenHeight() - metrics.buttonHintsHeight - renderer.getLineHeight(SMALL_FONT_ID);
  renderer.drawText(SMALL_FONT_ID, x, y, buf, true);
}

const char* LibraryListActivity::headerTitle() const {
  if (!headerSearchTitle.empty()) return headerSearchTitle.c_str();
  return degraded ? tr(STR_LIBRARY_TITLE_UNSORTED) : tr(STR_LIBRARY);
}

void LibraryListActivity::drawHoldHelp() const {
  if (mappedInput.hasTouch() || groupsCollapsed) return;
  const char* help = nullptr;
  if (tabsFocused() && !degraded)
    help = tr(STR_LIBRARY_HOLD_SORT);
  else if (!tabsFocused() && isRecentSort(sortOrder) && listCount() > 0)
    help = tr(STR_LIBRARY_HOLD_OPTIONS);  // recent rows: hold opens the row menu
  else if (!tabsFocused() && deleteEligible() && listCount() > 0)
    help = tr(STR_HOLD_OPEN_TO_DELETE);
  else if (!tabsFocused() && groupable())
    help = tr(STR_LIBRARY_HOLD_GROUPS);
  if (!help) return;

  const auto& metrics = UITheme::getInstance().getMetrics();
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const Rect page = pageContentRect();
  const int y = UITheme::getInstance().usesCpyLayout()
                    ? page.y + page.height - lineHeight - metrics.verticalSpacing / 2
                    : renderer.getScreenHeight() - metrics.buttonHintsHeight - lineHeight;
  GUI.drawHelpText(renderer, Rect{SIDE_PADDING, y, renderer.getScreenWidth() / 2 - SIDE_PADDING, lineHeight}, help);
}

// OptionPopup is a self-contained modal: it owns the whole frame (hints
// included) whenever it is up, mirroring the FileBrowser pattern.
const char* LibraryListActivity::emptyStateMessage() const {
  if (filterFailed) return tr(STR_LIBRARY_SEARCH_UNAVAILABLE);
  if (!hasFilter()) return tr(STR_LIBRARY_EMPTY);
  return tr(STR_LIBRARY_NO_RESULTS);
}

void LibraryListActivity::render(RenderLock&& lock) {
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiTabListActivity::render(std::move(lock));
  // Grid covers prewarm one per frame, after the frame is already on screen.
  if (bookRowCount() > 0 && usesCoverGrid() && prepareNextGridCover()) return;
  // Empty state: the fui frame drew the chrome and left the content band
  // blank, so the backdrop + message can land on top and refresh once more.
  // The band matches the fui content margins (header above, readout + hints
  // below) so both themes put the message where the old component had it.
  if (bookRowCount() == 0 && !optionPopup.isActive()) {
    const auto& metrics = UITheme::getInstance().getMetrics();
    Rect band = pageContentRect();
    if (UITheme::getInstance().usesCpyLayout()) {
      // Same band the fui content margins carve out: below the action row and
      // the sort strip, above the position readout line over the tab bar. The
      // strip is reserved explicitly — without it the duck lattice ran under
      // the sort labels (sim review, 2026-10-16).
      // The shelf folds its sort into the chip row (cpyHideTabStrip), so the
      // band starts right below the action row — no strip reservation.
      const int16_t stripH = 0;
      band.y += kCpyChipsRowHeight + stripH;
      band.height = std::max(0, band.height - kCpyChipsRowHeight - stripH -
                                    renderer.getLineHeight(SMALL_FONT_ID) - metrics.verticalSpacing);
    } else {
      band.y += metrics.topPadding + metrics.headerHeight;
      band.height = std::max(0, band.height - metrics.topPadding - metrics.headerHeight -
                                    metrics.buttonHintsHeight - renderer.getLineHeight(SMALL_FONT_ID) -
                                    metrics.verticalSpacing);
    }
    GUI.drawEmptyState(renderer, band, emptyStateMessage());
    renderer.displayBuffer(HalDisplay::HALF_REFRESH);
  }
}

void LibraryListActivity::drawFooter() {
  drawPositionReadout();
  drawHoldHelp();

  const bool backGoesHome = tabsFocused() && !groupsCollapsed && query.empty();
  const char* backLabel = backGoesHome ? tr(STR_HOME) : tr(STR_BACK);
  const char* confirmLabel = groupsCollapsed ? tr(STR_SELECT) : tr(STR_OPEN);
  const bool canSearch = tabsFocused() && !degraded;
  const auto labels = mappedInput.mapLabels(backLabel, tabsFocused() ? tr(STR_TOGGLE) : confirmLabel,
                                            canSearch ? tr(STR_SEARCH) : tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
