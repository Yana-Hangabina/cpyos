#include "FileBrowserActivity.h"

#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <string_view>

#include "../ActivityManager.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "InxItemLayout.h"
#include "MappedInputManager.h"
#include "ReadingStatsStore.h"
#include "RecentBooksStore.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/SubpageLayout.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "components/icons/inx_library.h"
#include "fontIds.h"
#include "util/BookCacheUtils.h"
#include "util/BookFormat.h"
#include "util/FileEditUtils.h"
#if defined(CROSSPOINT_PLUGIN_RUNTIME)
#include "activities/apps/plugins/PluginActivity.h"
#include "activities/apps/plugins/PluginsActivity.h"
#include "plugins/ConvertedBooks.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginManager.h"
#endif

namespace fui = freeink::ui;

namespace {
constexpr unsigned long GO_HOME_MS = 1000;

/* File-browser row icon: audio files get the Lucide music note on the Plus,
 * everything else keeps the existing format icon. The 48 px bitmap is contained
 * in the row's icon box by the list renderer. */
freeink::ui::BitmapRef fileRowIcon(const std::string& entry) {
#if defined(CROSSPOINT_PLUS_PORT) && defined(CROSSMUX_UI_PROFILE_HIGH_DPI)
  if (book_format::isAudioFile(entry)) return freeink::ui::bitmapFromIcon(icon_music_48);
#endif
  return listIconFor(UITheme::getFileIcon(entry));
}
constexpr size_t NAME_BUFFER_SIZE = 500;
constexpr size_t MAX_COMPONENT_BYTES = 255;
constexpr char MOVE_HERE_ENTRY[] = "\x01";

std::string cleanEntryName(std::string entry) {
  if (!entry.empty() && entry.back() == '/') entry.pop_back();
  return entry;
}

std::string joinPath(const std::string& parent, const std::string& name) {
  return parent == "/" ? "/" + name : parent + "/" + name;
}

std::string lowerExtension(std::string_view name) {
  const size_t dot = name.find_last_of('.');
  if (dot == std::string_view::npos || dot + 1 >= name.size()) return {};
  std::string out;
  out.reserve(name.size() - dot);
  for (size_t i = dot; i < name.size(); ++i) {
    const char c = name[i];
    out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
  }
  return out;
}
}  // namespace

void formatFileName(const std::string& filename, char* buffer, size_t bufferSize);
void formatRowBadge(const std::string& filename, char* buffer, size_t bufferSize);
std::string getFileName(std::string filename);
std::string getFileExtension(const std::string& filename);

FileBrowserActivity::FileBrowserActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                         std::string initialPath, const Mode mode)
    : UiListActivity("FileBrowser", renderer, mappedInput, /*wantsTouchLongPress=*/true),
      mode(mode),
      basepath(initialPath.empty() ? "/" : std::move(initialPath)) {}

void FileBrowserActivity::loadFiles() {
  prewarmedStart = -1;
  files.clear();
#if defined(CROSSPOINT_PLUGIN_RUNTIME)
  // One small registry read per folder load: it hides generated EPUB artifacts
  // and lets a tap reuse an existing conversion without touching the card twice.
  if (mode == Mode::Books) converted_books::refresh();
#endif

  auto root = Storage.open(basepath.c_str());
  if (!root || !root.isDirectory()) {
    rebuildRowItems();  // files is empty; also drops any now-stale cached rows
    return;
  }

  root.rewindDirectory();

  if (!fileNameBuffer) {
    LOG_ERR("FileBrowser", "fileNameBuffer not allocated");
    root.close();
    rebuildRowItems();
    return;
  }

  for (auto file = root.openNextFile(); file; file = root.openNextFile()) {
    file.getName(fileNameBuffer.get(), NAME_BUFFER_SIZE);
    const bool isDirectory = file.isDirectory();
    if ((!SETTINGS.showHiddenFiles && fileNameBuffer[0] == '.') ||
        strcmp(fileNameBuffer.get(), "System Volume Information") == 0) {
      continue;
    }

    if (isDirectory) {
      const std::string entryName(fileNameBuffer.get());
      const std::string entryPath = joinPath(basepath, entryName);
      if (browserState == BrowserState::ChoosingMoveDestination &&
          (FsHelpers::isProtectedPathComponent(entryName) ||
           FsHelpers::isSameOrDescendantPath(entryPath, moveSourcePath))) {
        continue;
      }
      files.emplace_back(entryName + "/");
    } else {
      if (browserState == BrowserState::ChoosingMoveDestination) continue;
      std::string_view filename{fileNameBuffer.get()};
      switch (mode) {
        case Mode::Books:
          if (FsHelpers::hasEpubExtension(filename) || FsHelpers::hasXtcExtension(filename) ||
              FsHelpers::hasTxtExtension(filename) || FsHelpers::hasMarkdownExtension(filename) ||
              FsHelpers::hasCbzExtension(filename) ||
#if defined(CROSSPOINT_MUPDF)
              FsHelpers::hasPdfExtension(filename) ||
#endif
              FsHelpers::hasImageExtension(filename)
#if defined(CROSSPOINT_PLUS_PORT)
                  || book_format::isAudioFile(filename)
#endif
#if defined(CROSSPOINT_PLUGIN_RUNTIME)
                  || native_plugins::converterForExtension(lowerExtension(filename)) != nullptr ||
                  native_plugins::isCatalogConverterExtension(lowerExtension(filename))
#endif
          ) {
#if defined(CROSSPOINT_PLUGIN_RUNTIME)
            if (converted_books::isGeneratedEpub(joinPath(basepath, std::string(filename)))) continue;
#endif
            files.emplace_back(filename);
          }
          break;
        case Mode::PickFirmware:
          if (FsHelpers::checkFileExtension(filename, ".bin")) files.emplace_back(filename);
          break;
        case Mode::PickPng:
          if (FsHelpers::hasPngExtension(filename)) files.emplace_back(filename);
          break;
      }
    }
  }
  root.close();
  FsHelpers::sortFileList(files);
  if (browserState == BrowserState::ChoosingMoveDestination) files.insert(files.begin(), MOVE_HERE_ENTRY);
  rebuildRowItems();
}

// Derives rowNames/rowExtensions/rowItems from `files`. Called whenever
// `files` changes (end of loadFiles()) so buildScreen() can reuse the cached
// rows on every repaint instead of re-deriving a name/extension string (and a
// ListItem) per file each time it's called.
void FileBrowserActivity::rebuildRowItems() {
  rowsUseFileIcons = UITheme::getInstance().getTheme().showsFileIcons();
  if (!UITheme::getInstance().hasMainTabs()) {
    rowNames.clear();
    rowExtensions.clear();
    rowItems.clear();
    gridLabels.clear();
    return;
  }
  rowNames.resize(files.size());
  rowExtensions.resize(files.size());
  rowItems.clear();
  rowItems.reserve(files.size());
  gridLabels.clear();
  if (usesIconLayout()) {
    gridLabels.resize(files.size());
    const int labelWidth = std::max(1, renderer.getScreenWidth() / InxGridGeometry::columns - 16);
    for (size_t i = 0; i < files.size(); ++i) {
      gridLabels[i] = renderer.truncatedText(UI_10_FONT_ID, getFileName(files[i]).c_str(), labelWidth);
    }
  }
  for (size_t i = 0; i < files.size(); i++) {
    rowNames[i] = files[i] == MOVE_HERE_ENTRY ? tr(STR_MOVE_HERE) : getFileName(files[i]);
    // Format tag: "EPUB"/"PDF"/... for books, the plain uppercase extension
    // for everything else. Built once per folder load, not per repaint.
    rowExtensions[i].clear();
    if (files[i] != MOVE_HERE_ENTRY) {
      char badge[16];
      formatRowBadge(files[i], badge, sizeof(badge));
      rowExtensions[i] = badge;
    }
    fui::ListItem item;
    item.label = rowNames[i].c_str();
    if (!rowExtensions[i].empty()) item.value = rowExtensions[i].c_str();
    if (files[i] != MOVE_HERE_ENTRY) item.icon = fileRowIcon(files[i]);
    item.actionValue = static_cast<int16_t>(i);
    rowItems.push_back(item);
  }

  // One SD pass for every CJK filename in the folder; repaints then hit the
  // resident tables instead of re-reading per-string. Getter form: no
  // concatenated copy (a bare-new string append aborts under heap pressure).
  // The last index covers the bottom path band: basepath (possibly a CJK
  // folder name) draws in the same small font, so it must live in the same
  // batch or it would evict the rows' glyphs when the heap gate disables
  // union merging. (prewarmFallbackText appends the truncation ellipsis.)
  struct PrewarmCtx {
    const std::vector<std::string>* names;
    const std::string* path;
  } prewarmCtx{&rowNames, &basepath};
  renderer.prewarmFallbackText(
      uiScaleSpec().smallFontId,
      [](const void* ctx, uint32_t i) -> const char* {
        const auto* c = static_cast<const PrewarmCtx*>(ctx);
        return i < c->names->size() ? (*c->names)[i].c_str() : c->path->c_str();
      },
      &prewarmCtx, static_cast<uint32_t>(rowNames.size()) + 1);
}

bool FileBrowserActivity::usesIconLayout() const {
  return mode == Mode::Books && browserState == BrowserState::Browsing && UITheme::getInstance().hasMainTabs() &&
         InxGridGeometry::layoutFrom(SETTINGS.inxLibraryLayout) == InxItemLayout::Icons;
}

void FileBrowserActivity::drawIconGrid(UiScreen& screen, const fui::Rect rect) const {
  const int start = InxGridGeometry::pageStart(nav.selected, files.size());
  constexpr int iconSize = 72;
  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const bool showSelection = showMainTabContentSelection();
  for (int slot = 0; slot < InxGridGeometry::itemsPerPage && start + slot < listCount(); ++slot) {
    const int index = start + slot;
    Rect cell = InxGridGeometry::cellBounds(slot, rect.width, rect.height);
    cell.x += rect.x;
    cell.y += rect.y;
    const bool selected = showSelection && index == nav.selected;
    // Design 05 grid tile: selected is the eink-selected wash with a 2 px ink
    // ring and leading ink bar; idle tiles are quiet outlined paper cards.
    constexpr int tileRadius = 20;
    if (selected) {
      {
        const GfxRenderer::RoundedClipScope tileClip(renderer, cell.x, cell.y, cell.width, cell.height, tileRadius);
        renderer.fillRectDither(cell.x, cell.y, cell.width, cell.height, Color::LightGray);
        renderer.fillRect(cell.x, cell.y + 2, 7, std::max(0, cell.height - 4), true);
      }
      renderer.drawRoundedRect(cell.x, cell.y, cell.width, cell.height, 2, tileRadius, true);
    } else {
      renderer.fillRoundedRect(cell.x, cell.y, cell.width, cell.height, tileRadius, Color::White);
      renderer.drawRoundedRect(cell.x, cell.y, cell.width, cell.height, 1, tileRadius, true);
    }
    const UIIcon type = UITheme::getFileIcon(files[index]);
    const uint8_t* icon = type == UIIcon::Folder ? FolderLarge : (type == UIIcon::Image ? ImageLarge : BookLarge);
    const int iconX = cell.x + (cell.width - iconSize) / 2;
    const int iconY = cell.y + std::max(4, (cell.height - iconSize - lineHeight - 6) / 2);
    renderer.drawIcon(icon, iconX, iconY, iconSize);
    const char* label =
        index < static_cast<int>(gridLabels.size()) ? gridLabels[index].c_str() : rowNames[index].c_str();
    const auto labelStyle = selected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    const std::string shownLabel =
        renderer.truncatedText(UI_10_FONT_ID, label, std::max(1, cell.width - 16), labelStyle);
    const int labelX = cell.x + (cell.width - renderer.getTextWidth(UI_10_FONT_ID, shownLabel.c_str(), labelStyle)) / 2;
    renderer.drawText(UI_10_FONT_ID, labelX, iconY + iconSize + 6, shownLabel.c_str(), true, labelStyle);
    // Format tag in the cell corner, same vocabulary as the list rows.
    char badgeBuf[16];
    formatRowBadge(files[index], badgeBuf, sizeof(badgeBuf));
    if (badgeBuf[0] != '\0') {
      const int badgeW = renderer.getTextWidth(SMALL_FONT_ID, badgeBuf, EpdFontFamily::BOLD);
      renderer.drawText(SMALL_FONT_ID, cell.x + cell.width - badgeW - 10, cell.y + 8, badgeBuf, true,
                        EpdFontFamily::BOLD);
    }
    screen.frame().hit(fui::Rect{static_cast<int16_t>(cell.x), static_cast<int16_t>(cell.y),
                                 static_cast<int16_t>(cell.width), static_cast<int16_t>(cell.height)},
                       ACTION_ROW, static_cast<int16_t>(index), fui::InputTouch | fui::InputLongPress);
  }
  GUI.drawSideScrollBar(renderer, Rect{rect.x, rect.y, rect.width, rect.height}, files.size(), start,
                        InxGridGeometry::itemsPerPage);
}

void FileBrowserActivity::onEnter() {
  UiListActivity::onEnter();

  fileNameBuffer = makeUniqueNoThrow<char[]>(NAME_BUFFER_SIZE);
  if (!fileNameBuffer) {
    LOG_ERR("FileBrowser", "malloc failed for name buffer");
    return;
  }

  auto root = Storage.open(basepath.c_str());
  if (!root) {
    basepath = "/";
    loadFiles();
  } else if (!root.isDirectory()) {
    const std::string oldPath = basepath;
    basepath = FsHelpers::extractFolderPath(basepath);
    loadFiles();

    const auto pos = oldPath.find_last_of('/');
    const std::string fileName = oldPath.substr(pos + 1);
    // The first screen build pulls the viewport to it (ListNav follow-on-build).
    nav.selected = static_cast<int>(findEntry(fileName));
  } else {
    loadFiles();
  }
}

void FileBrowserActivity::onExit() {
  Activity::onExit();
  files.clear();
  rowNames.clear();
  rowExtensions.clear();
  gridLabels.clear();
  rowItems.clear();
  fileNameBuffer.reset();
  moveSourcePath.clear();
  moveSourceEntry.clear();
  moveReturnPath.clear();
}

void FileBrowserActivity::selectMainTabContentEdge(const MainTabContentEdge edge) {
  moveSelectionTo(MainTabs::contentEdgeIndex(edge, listCount()));
}

// To avoid traversing directories twice (once for cache clearing, once for deletion),
// we do both in one pass here, instead of using Storage.removeDir
bool FileBrowserActivity::removeDirFile(const std::string& fullPath) {
  auto file = Storage.open(fullPath.c_str());
  if (!file) {
    LOG_ERR("FileBrowser", "Failed to open for metadata clearing: %s", fullPath.c_str());
    return false;
  }

  if (!file.isDirectory()) {
    file.close();
    clearBookCache(fullPath);
    return Storage.remove(fullPath.c_str());
  }
  file.close();

  if (!fileNameBuffer) {
    LOG_ERR("FileBrowser", "fileNameBuffer not allocated");
    return false;
  }

  // Stack of (dirPath, postOrder): postOrder=true means rmdir this path after children are processed.
  std::vector<std::pair<std::string, bool>> stack;
  stack.reserve(16);
  stack.push_back({fullPath, false});

  while (!stack.empty()) {
    auto [currentPath, postOrder] = std::move(stack.back());
    stack.pop_back();

    if (postOrder) {
      if (!Storage.rmdir(currentPath.c_str())) {
        LOG_ERR("FileBrowser", "Failed to rmdir: %s", currentPath.c_str());
        return false;
      }
      continue;
    }

    auto dir = Storage.open(currentPath.c_str());
    if (!dir) {
      LOG_ERR("FileBrowser", "Failed to open dir: %s", currentPath.c_str());
      return false;
    }
    if (!dir.isDirectory()) {
      LOG_ERR("FileBrowser", "Not a directory: %s", currentPath.c_str());
      return false;
    }

    // Push this dir for post-order rmdir (after all children are processed).
    stack.push_back({currentPath, true});

    dir.rewindDirectory();
    for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
      entry.getName(fileNameBuffer.get(), NAME_BUFFER_SIZE);
      if (strcmp(fileNameBuffer.get(), ".") == 0 || strcmp(fileNameBuffer.get(), "..") == 0) {
        continue;
      }
      std::string entryPath = currentPath;
      if (entryPath.back() != '/') {
        entryPath += "/";
      }
      entryPath += fileNameBuffer.get();

      const bool isDir = entry.isDirectory();
      entry.close();

      if (isDir) {
        stack.push_back({std::move(entryPath), false});
      } else {
        clearBookCache(entryPath);
        if (!Storage.remove(entryPath.c_str())) {
          LOG_ERR("FileBrowser", "Failed to remove file: %s", entryPath.c_str());
          return false;
        }
      }
    }
  }

  return true;
}

std::string FileBrowserActivity::selectedPath() const {
  if (files.empty() || nav.selected < 0 || nav.selected >= listCount()) return {};
  if (files[nav.selected] == MOVE_HERE_ENTRY) return basepath;
  return joinPath(basepath, cleanEntryName(files[nav.selected]));
}

void FileBrowserActivity::showNotice(const StrId message) {
  constexpr StrId options[] = {StrId::STR_OK_BUTTON};
  editPopup.show(message, options, 1, 0, [](int) {});
  requestUpdate();
}

void FileBrowserActivity::showNoticeText(const std::string& body) {
  noticeBody_ = body;
  const char* options[] = {tr(STR_OK_BUTTON)};
  editPopup.showMessage(tr(STR_ERROR_MSG), noticeBody_.c_str(), options, 1, 0, [](int) {});
  requestUpdate();
}

#if defined(CROSSPOINT_PLUGIN_RUNTIME)
void FileBrowserActivity::promptInstallConverter(const std::string& extension, const std::string& sourcePath,
                                                 const char* problem) {
  pendingPluginExtension_ = extension;
  pendingPluginPath_ = sourcePath;
  const char* label = native_plugins::catalogFormatLabel(extension);
  // `problem` means a package is installed but failed validation. Saying
  // "Not installed" there would send the user to install something they
  // already have, and the real reason would never reach the screen.
  pendingPluginSubject_ = std::string(label != nullptr ? label : extension) + " · " +
                          (problem != nullptr && *problem != '\0' ? problem
                                                                   : tr(STR_FONT_EXTRAS_NOT_INSTALLED));
  confirm_.ask(tr(STR_PLUGIN_MANAGER), pendingPluginSubject_.c_str(),
               problem != nullptr ? tr(STR_RETRY) : tr(STR_DOWNLOAD), [this] {
    const std::string extension = pendingPluginExtension_;
    const std::string source = pendingPluginPath_;
    const bool started = startActivityForResultWith<PluginsActivity>(
        [this, source](const ActivityResult& result) {
          if (std::get_if<PluginInstallResult>(&result.data) == nullptr) {
            // Back/cancel from the manager: leave the book row where it was.
            requestUpdate();
            return;
          }
          {
            RenderLock lock(*this);
            loadFiles();
          }
          requestUpdate();
          activateSourcePath(source);
        },
        extension);
    if (!started) showNotice(StrId::STR_FILE_OPERATION_FAILED);
  });
  requestUpdate();
}

void FileBrowserActivity::activateSourcePath(const std::string& sourcePath) {
  for (size_t i = 0; i < files.size(); ++i) {
    if (files[i].empty() || files[i].back() == '/') continue;
    const std::string full = basepath.back() == '/' ? basepath + files[i] : basepath + "/" + files[i];
    if (full != sourcePath) continue;
    // follow() only fixes the viewport for the current selection; the selection
    // itself has to move before activateSelected() reads it.
    nav.requestSelection(static_cast<int>(i));
    activateSelected();
    return;
  }
  showNotice(StrId::STR_FILE_OPERATION_FAILED);
}
#endif  // CROSSPOINT_PLUGIN_RUNTIME

void FileBrowserActivity::showEditMenu() {
  if (mode != Mode::Books || browserState != BrowserState::Browsing || files.empty() || nav.selected < 0 ||
      nav.selected >= listCount()) {
    return;
  }

  const std::string entry = cleanEntryName(files[nav.selected]);
  if (FsHelpers::isProtectedPathComponent(entry)) return;

  if (UITheme::getInstance().hasMainTabs()) {
    const char* actions[] = {tr(STR_RENAME), tr(STR_MOVE), tr(STR_DELETE)};
    editPopup.show(entry.c_str(), actions, static_cast<int>(std::size(actions)), 0,
                   [this](const int index) { executeEditAction(static_cast<EditAction>(index)); });
  } else {
    constexpr StrId actions[] = {StrId::STR_OPEN, StrId::STR_DELETE, StrId::STR_RENAME, StrId::STR_MOVE};
    static constexpr EditAction order[] = {EditAction::Open, EditAction::Delete, EditAction::Rename, EditAction::Move};
    editPopup.show(StrId::STR_FILENAME, actions, static_cast<int>(std::size(actions)), 0, [this](const int index) {
      if (index >= 0 && index < static_cast<int>(std::size(order))) executeEditAction(order[index]);
    });
  }
  requestUpdate();
}

void FileBrowserActivity::executeEditAction(const EditAction action) {
  switch (action) {
    case EditAction::Rename:
      promptRename();
      return;
    case EditAction::Move:
      beginMove();
      return;
    case EditAction::Delete:
      if (!files.empty() && nav.selected >= 0 && nav.selected < listCount()) {
        promptDelete(selectedPath(), files[nav.selected]);
      }
      return;
    case EditAction::Open:
      activateSelected();
      return;
  }
}

void FileBrowserActivity::promptRename() {
  if (files.empty() || nav.selected < 0 || nav.selected >= listCount()) return;

  const std::string entry = files[nav.selected];
  const std::string oldPath = selectedPath();
  const bool isDirectory = entry.back() == '/';
  const std::string extension = isDirectory ? std::string() : getFileExtension(entry);
  const size_t maxLength = MAX_COMPONENT_BYTES > extension.size() ? MAX_COMPONENT_BYTES - extension.size() : 0;
  const std::string initialName = isDirectory ? cleanEntryName(entry) : getFileName(entry);
  const int returnIndex = nav.selected;
  const std::string returnPath = basepath;

  auto handler = [this, oldPath, extension, isDirectory, returnIndex, returnPath](const ActivityResult& result) {
    if (result.isCancelled || !std::holds_alternative<KeyboardResult>(result.data)) return;

    const std::string& name = std::get<KeyboardResult>(result.data).text;
    if (!FsHelpers::isValidPathComponent(name) || FsHelpers::isProtectedPathComponent(name)) {
      showNotice(StrId::STR_INVALID_FILE_NAME);
      return;
    }

    const std::string newEntry = FileEditUtils::withPreservedExtension(name, extension);
    const std::string newPath = joinPath(returnPath, newEntry);
    if (newPath == oldPath) return;
    if (Storage.exists(newPath.c_str())) {
      showNotice(StrId::STR_TARGET_EXISTS);
      return;
    }
    if (!Storage.rename(oldPath.c_str(), newPath.c_str())) {
      LOG_ERR("FileBrowser", "Failed to rename %s to %s", oldPath.c_str(), newPath.c_str());
      showNotice(StrId::STR_FILE_OPERATION_FAILED);
      return;
    }

    const bool dataOk = relocatePathData(oldPath, newPath, isDirectory);
    finishEdit(returnPath, returnIndex, newEntry + (isDirectory ? "/" : ""));
    if (!dataOk) showNotice(StrId::STR_FILE_DATA_MIGRATION_FAILED);
  };

  if (!startActivityForResultWith<KeyboardEntryActivity>(std::move(handler), tr(STR_RENAME), initialName, maxLength,
                                                         InputType::Text)) {
    showNotice(StrId::STR_FILE_OPERATION_FAILED);
  }
}

void FileBrowserActivity::beginMove() {
  if (files.empty() || nav.selected < 0 || nav.selected >= listCount()) return;
  moveSourceEntry = files[nav.selected];
  moveSourcePath = selectedPath();
  moveReturnPath = basepath;
  moveReturnIndex = nav.selected;
  moveSourceIsDirectory = moveSourceEntry.back() == '/';
  browserState = BrowserState::ChoosingMoveDestination;
  {
    RenderLock lock(*this);
    loadFiles();
    nav.selected = 0;
    nav.top = 0;
  }
  requestUpdate();
}

void FileBrowserActivity::cancelMove() {
  const std::string returnPath = moveReturnPath;
  const std::string sourceEntry = moveSourceEntry;
  const int returnIndex = moveReturnIndex;
  browserState = BrowserState::Browsing;
  finishEdit(returnPath, returnIndex, sourceEntry);
  moveSourcePath.clear();
  moveSourceEntry.clear();
  moveReturnPath.clear();
}

void FileBrowserActivity::completeMove() {
  if (browserState != BrowserState::ChoosingMoveDestination || moveSourcePath.empty()) return;

  const std::string cleanSourceEntry = cleanEntryName(moveSourceEntry);
  const std::string newPath = joinPath(basepath, cleanSourceEntry);
  const auto destinationError = FileEditUtils::validateMoveDestination(
      moveSourcePath, moveReturnPath, basepath, moveSourceIsDirectory, Storage.exists(newPath.c_str()));
  switch (destinationError) {
    case FileEditUtils::MoveDestinationError::None:
      break;
    case FileEditUtils::MoveDestinationError::SameDirectory:
    case FileEditUtils::MoveDestinationError::OwnDescendant:
      showNotice(StrId::STR_CANNOT_MOVE_HERE);
      return;
    case FileEditUtils::MoveDestinationError::TargetExists:
      showNotice(StrId::STR_TARGET_EXISTS);
      return;
  }
  if (!Storage.rename(moveSourcePath.c_str(), newPath.c_str())) {
    LOG_ERR("FileBrowser", "Failed to move %s to %s", moveSourcePath.c_str(), newPath.c_str());
    showNotice(StrId::STR_FILE_OPERATION_FAILED);
    return;
  }

  const bool dataOk = relocatePathData(moveSourcePath, newPath, moveSourceIsDirectory);
  const std::string returnPath = moveReturnPath;
  const int returnIndex = moveReturnIndex;
  browserState = BrowserState::Browsing;
  finishEdit(returnPath, returnIndex);
  moveSourcePath.clear();
  moveSourceEntry.clear();
  moveReturnPath.clear();
  if (!dataOk) showNotice(StrId::STR_FILE_DATA_MIGRATION_FAILED);
}

bool FileBrowserActivity::relocateDirectoryData(const std::string& oldPath, const std::string& newPath) {
  if (!fileNameBuffer) return false;

  bool ok = true;
  std::vector<std::string> directories;
  directories.reserve(16);
  directories.push_back(newPath);
  while (!directories.empty()) {
    std::string directoryPath = std::move(directories.back());
    directories.pop_back();
    auto directory = Storage.open(directoryPath.c_str());
    if (!directory || !directory.isDirectory()) {
      LOG_ERR("FileBrowser", "Failed to scan moved directory: %s", directoryPath.c_str());
      ok = false;
      continue;
    }

    directory.rewindDirectory();
    for (auto entry = directory.openNextFile(); entry; entry = directory.openNextFile()) {
      entry.getName(fileNameBuffer.get(), NAME_BUFFER_SIZE);
      if (strcmp(fileNameBuffer.get(), ".") == 0 || strcmp(fileNameBuffer.get(), "..") == 0) continue;
      const std::string entryPath = joinPath(directoryPath, fileNameBuffer.get());
      if (entry.isDirectory()) {
        directories.push_back(entryPath);
        continue;
      }
      const std::string oldEntryPath = FsHelpers::rebasePath(entryPath, newPath, oldPath);
      if (!relocateBookArtifacts(oldEntryPath, entryPath)) ok = false;
    }
  }

  if (!RECENT_BOOKS.updatePathPrefix(oldPath, newPath)) ok = false;
  if (!READING_STATS.updateBookPathPrefix(oldPath, newPath)) ok = false;
  if (FsHelpers::isSameOrDescendantPath(APP_STATE.openEpubPath, oldPath)) {
    APP_STATE.openEpubPath = FsHelpers::rebasePath(APP_STATE.openEpubPath, oldPath, newPath);
    if (!APP_STATE.saveToFile()) ok = false;
  }
  return ok;
}

bool FileBrowserActivity::relocatePathData(const std::string& oldPath, const std::string& newPath,
                                           const bool isDirectory) {
  if (isDirectory) return relocateDirectoryData(oldPath, newPath);
  return relocateBookArtifacts(oldPath, newPath) && relocateBookReferences(oldPath, newPath);
}

void FileBrowserActivity::finishEdit(const std::string& returnPath, const int fallbackIndex,
                                     const std::string& selectedEntry) {
  RenderLock lock(*this);
  basepath = returnPath;
  loadFiles();
  if (!selectedEntry.empty()) {
    nav.selected = static_cast<int>(findEntry(selectedEntry));
  } else if (files.empty()) {
    nav.selected = 0;
  } else {
    nav.selected = std::clamp(fallbackIndex, 0, listCount() - 1);
  }
  nav.follow(listCount());
  lock.unlock();
  requestUpdate(true);
}

void FileBrowserActivity::promptDelete(const std::string& fullPath, const std::string& entry) {
  const int returnIndex = nav.selected;
  const std::string heading = tr(STR_DELETE_ITEM_CONFIRM);
  confirm_.ask(heading.c_str(), cleanEntryName(entry).c_str(), tr(STR_DELETE), [this, fullPath, returnIndex] {
    if (removeDirFile(fullPath)) {
      finishEdit(basepath, returnIndex);
      return;
    }
    LOG_ERR("FileBrowser", "Failed to delete: %s", fullPath.c_str());
    showNotice(StrId::STR_FILE_OPERATION_FAILED);
  });
  requestUpdate();
}

bool FileBrowserActivity::paintOverlayBeforePresent() {
  if (!confirm_.active()) return false;
  confirm_.paint(renderer);
  return true;
}

void FileBrowserActivity::activateIndex(const int index) {
  (void)index;  // base already synced nav.selected to the tapped row
  // Activation navigates or opens; a lingering flash would gray an unrelated
  // row on the next list.
  app.clearTapFlash();
  activateSelected();
}

void FileBrowserActivity::onRowLongPress(const int index) {
  (void)index;  // base already synced nav.selected to the pressed row
  app.clearTapFlash();
  if (mode != Mode::Books && !UITheme::getInstance().hasMainTabs()) {
    activateSelected();
  } else {
    showEditMenu();
  }
}

void FileBrowserActivity::activateSelected() {
  if (files.empty()) return;
  // A touch activation can carry a row index captured before a delete/reload
  // shrank the list; the next render re-registers the rows.
  if (nav.selected < 0 || nav.selected >= listCount()) return;

  const std::string& entry = files[nav.selected];
  if (browserState == BrowserState::ChoosingMoveDestination && entry == MOVE_HERE_ENTRY) {
    completeMove();
    return;
  }
  const bool isDirectory = (entry.back() == '/');

  if (mode != Mode::Books && !isDirectory) {
    std::string cleanBasePath = basepath;
    if (cleanBasePath.back() != '/') cleanBasePath += "/";
    ActivityResult res{FilePathResult{cleanBasePath + entry}};
    res.isCancelled = false;
    setResult(std::move(res));
    finish();
    return;
  }

  if (UITheme::getInstance().hasMainTabs() && mode == Mode::Books && browserState == BrowserState::Browsing &&
      mappedInput.getHeldTime() >= GO_HOME_MS) {
    showEditMenu();
    return;
  }

#if defined(CROSSPOINT_PLUGIN_RUNTIME)
  if (!isDirectory && mode == Mode::Books && browserState == BrowserState::Browsing) {
    const std::string extension = lowerExtension(entry);
    if (!extension.empty()) {
      const std::string fullPath = basepath.back() == '/' ? basepath + entry : basepath + "/" + entry;
      const native_plugins::PluginInfo* converter = native_plugins::converterForExtension(extension);
      if (converter != nullptr) {
        std::string existing;
        if (converted_books::freshOutputFor(fullPath, &existing)) {
          // The source has not changed since the last conversion: open the
          // generated EPUB directly, with no converter UI and no duplicate row.
          onSelectBook(existing);
          return;
        }
        native_plugins::PluginInfo info = *converter;
        PluginLaunchRequest request;
        request.sourcePath = fullPath;
        request.convert = true;
        const bool started = startActivityForResultWith<PluginActivity>(
            [this](const ActivityResult& result) {
              if (const auto* converted = std::get_if<ConvertedBookResult>(&result.data)) {
                {
                  // The render task reads `files`; reload under the same lock
                  // the other folder transitions use.
                  RenderLock lock(*this);
                  loadFiles();
                }
                requestUpdate();
                onSelectBook(converted->epubPath);
                return;
              }
              if (const auto* failed = std::get_if<ConversionFailureResult>(&result.data)) {
                showNoticeText(failed->reason);
                return;
              }
              if (!result.isCancelled) showNotice(StrId::STR_FILE_OPERATION_FAILED);
            },
            std::move(info), std::move(request));
        if (!started) showNotice(StrId::STR_FILE_OPERATION_FAILED);
        return;
      }
      if (native_plugins::isCatalogConverterExtension(extension)) {
        const native_plugins::PluginInfo* broken = native_plugins::brokenConverterForExtension(extension);
        promptInstallConverter(extension, fullPath, broken != nullptr ? broken->error.c_str() : nullptr);
        return;
      }
    }
  }
#endif

  RenderLock lock(*this);
  if (basepath.back() != '/') basepath += "/";
  if (isDirectory) {
    basepath += entry.substr(0, entry.length() - 1);
    loadFiles();
    nav.selected = 0;
    nav.top = 0;
    lock.unlock();
    requestUpdate();
  } else {
    const std::string fullPath = basepath + entry;
    lock.unlock();
#if defined(CROSSPOINT_PLUS_PORT)
    if (book_format::isAudioFile(fullPath)) {
      activityManager.goToMusic(fullPath);
      return;
    }
#endif
    onSelectBook(fullPath);
  }
}

bool FileBrowserActivity::handleCustomInput() {
  if (confirm_.handleInput(mappedInput, [this] { requestUpdate(); })) return true;
  if (editPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return true;

  if (usesIconLayout()) {
    const auto swipe = mappedInput.wasSwipe();
    if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
      const int next =
          swipe == MappedInputManager::SwipeDir::Up
              ? ButtonNavigator::nextPageIndex(nav.selected, listCount(), InxGridGeometry::itemsPerPage)
              : ButtonNavigator::previousPageIndex(nav.selected, listCount(), InxGridGeometry::itemsPerPage);
      moveSelectionTo(next);
      return true;
    }
  }

  // Long press BACK (1s+) goes to root folder (Books mode only).
  // In firmware-pick mode we keep navigation simple: short Back = up dir / cancel.
  if (mode == Mode::Books && browserState == BrowserState::Browsing &&
      mappedInput.wasReleased(MappedInputManager::Button::Back) && mappedInput.getHeldTime() >= GO_HOME_MS &&
      basepath != "/") {
    {
      // buildScreen() runs on the render task and reads basepath plus the
      // row caches rebuildRowItems() frees; mutate only under the render lock.
      RenderLock lock(*this);
      basepath = "/";
      loadFiles();
      nav.selected = 0;
      nav.top = 0;
    }
    requestUpdate();
    return true;
  }

  return false;
}

bool FileBrowserActivity::handleButtons() {
  if (!UITheme::getInstance().hasMainTabs() && mode == Mode::Books && browserState == BrowserState::Browsing &&
      mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, GO_HOME_MS)) {
    app.clearTapFlash();
    showEditMenu();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateSelected();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    // Short press: go up one directory, or go home if at root
    if (mappedInput.getHeldTime() < GO_HOME_MS) {
      if (basepath != "/") {
        const std::string oldPath = basepath;

        {
          // buildScreen() runs on the render task and reads basepath plus the
          // row caches rebuildRowItems() frees; mutate only under the render lock.
          RenderLock lock(*this);
          basepath.replace(basepath.find_last_of('/'), std::string::npos, "");
          if (basepath.empty()) basepath = "/";
          loadFiles();

          const auto pos = oldPath.find_last_of('/');
          const std::string dirName = oldPath.substr(pos + 1) + "/";
          nav.selected = static_cast<int>(findEntry(dirName));
          nav.top = 0;
          nav.follow(listCount());
        }

        requestUpdate();
      } else if (browserState == BrowserState::ChoosingMoveDestination) {
        cancelMove();
      } else if (mode != Mode::Books) {
        ActivityResult res;
        res.isCancelled = true;
        setResult(std::move(res));
        finish();
      } else {
        onGoHome();
      }
    }
    return true;
  }

  return false;
}

std::string getFileName(std::string filename) {
  if (filename.back() == '/') {
    filename.pop_back();
    if (!UITheme::getInstance().getTheme().showsFileIcons()) {
      return "[" + filename + "]";
    }
    return filename;
  }
  const auto pos = filename.rfind('.');
  return filename.substr(0, pos);
}

std::string getFileExtension(const std::string& filename) {
  if (filename.back() == '/') {
    return "";
  }
  const auto pos = filename.rfind('.');
  return filename.substr(pos);
}

void FileBrowserActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect content = pageContentRect();
  // Same 30 px dock-overhang reserve as Settings: CpyTheme's duck rides
  // rect.y - 30 and the wave rect.y, so a partial trailing row that peeks
  // through them would be sliced by the chrome.
  const int16_t dockReserve =
      usesMainTabBar() && UITheme::getInstance().usesCpyLayout() ? static_cast<int16_t>(30) : static_cast<int16_t>(0);
  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(content.y), static_cast<int16_t>(renderer.getScreenWidth() - content.x - content.width),
      static_cast<int16_t>(renderer.getScreenHeight() - content.y - content.height + dockReserve),
      static_cast<int16_t>(content.x)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  // Full path band at the bottom: separator on top, left-truncated so the
  // deepest directory stays visible.
  {
    const int pathLineHeight = renderer.getLineHeight(SMALL_FONT_ID);
    const fui::Rect band = screen.takeBottom(static_cast<int16_t>(pathLineHeight + metrics.verticalSpacing));
    screen.target().fill(fui::Rect{band.x, band.y, band.width, 3}, fui::Paint::solid(fui::Color::Black));
    const int pathY =
        band.y + metrics.verticalSpacing / 2 + (band.height - metrics.verticalSpacing / 2 - pathLineHeight) / 2;
    const int pathMaxWidth = band.width - metrics.contentSidePadding * 2;
    const char* pathStr = basepath.c_str();
    const char* pathDisplay = pathStr;
    char leftTruncBuf[256];
    if (renderer.getTextWidth(SMALL_FONT_ID, pathStr) > pathMaxWidth) {
      const char ellipsis[] = "\xe2\x80\xa6";  // UTF-8 ellipsis (…)
      const int ellipsisWidth = renderer.getTextWidth(SMALL_FONT_ID, ellipsis);
      const int available = pathMaxWidth - ellipsisWidth;
      // Walk forward from the start until the suffix fits, skipping UTF-8 continuation bytes
      const char* p = pathStr;
      while (*p) {
        if (renderer.getTextWidth(SMALL_FONT_ID, p) <= available) break;
        ++p;
        while (*p && (static_cast<unsigned char>(*p) & 0xC0) == 0x80) ++p;
      }
      snprintf(leftTruncBuf, sizeof(leftTruncBuf), "%s%s", ellipsis, p);
      pathDisplay = leftTruncBuf;
    }
    renderer.drawText(SMALL_FONT_ID, band.x + metrics.contentSidePadding, pathY, pathDisplay);
  }

  if (files.empty()) {
    // Books mode paints the placeholder in render(): the theme's
    // drawEmptyState adds the CPY duck backdrop under the message, which a
    // plain centred-text component cannot do. Pickers keep the stock text.
    if (mode != Mode::Books) {
      screen.centeredText(mode == Mode::PickFirmware ? tr(STR_NO_BIN_FILES) : tr(STR_NO_FILES_FOUND),
                          screen.theme().bodyText);
    }
    return;
  }

  // rowNames/rowExtensions/rowItems are built once per loadFiles() call (see
  // rebuildRowItems()) and reused here. getFileName()'s folder-bracket format
  // depends on the theme, so a theme change picked up while this activity was
  // paused underneath another screen invalidates the cache before it's read.
  if (rowsUseFileIcons != UITheme::getInstance().getTheme().showsFileIcons()) {
    rebuildRowItems();
  }

  if (usesIconLayout()) {
    nav.visibleRows = InxGridGeometry::itemsPerPage;
    nav.drawnRows = InxGridGeometry::itemsPerPage;
    nav.top = InxGridGeometry::pageStart(nav.selected, listCount());
    drawIconGrid(screen, screen.body());
    return;
  }

  fui::ListProps props;
  props.rowProvider = &FileBrowserActivity::provideRow;
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(files.size());
  props.action = ACTION_ROW;
  // Tap opens/navigates; long-press prompts delete (physical buttons stay in loop()).
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.valueInset = 8;  // air between the extension and the row edge
  // Match the pre-FreeInkUI file-list size while keeping two-line wrapping for
  // long names.
  fui::TextStyle label = UITheme::getInstance().hasMainTabs() ? screen.theme().bodyText : screen.theme().smallText;
  label.maxLines = 2;
  props.labelText = label;
  // The trailing value here is just the short extension: skip the balanced
  // 60%-band wrap cap and let both name lines run the full width before it.
  props.balanceWrappedLabelWithValue = false;
  // Wrapped two-line names shrink how many rows fit a page, so the last row
  // of a page can end up in leftover space: draw it as a partial preview so
  // files past the fold are visibly present, not silently absent.
  props.partialTrailingRow = UITheme::getInstance().hasMainTabs();
  syncListViewport(screen, props);
  prewarmRowGlyphs(nav.top);
  screen.list(props);
}

void FileBrowserActivity::drawChrome() {
  const auto pageWidth = renderer.getScreenWidth();
  const auto& metrics = UITheme::getInstance().getMetrics();

  std::string folderName = browserState == BrowserState::ChoosingMoveDestination ? std::string(tr(STR_MOVE))
                           : mode == Mode::PickFirmware ? std::string(tr(STR_SELECT_FIRMWARE_FILE))
                           : mode == Mode::PickPng      ? std::string(tr(STR_CUSTOM_IMAGE))
                                                        : ((basepath == "/") ? std::string(tr(STR_SD_CARD))
                                                                             : basepath.substr(basepath.rfind('/') + 1));
  // Header via GUI.drawHeader (already FreeInkUI-themed) for the battery
  // indicator; the rest of the screen renders through the app.
  drawPageHeader(Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, folderName.c_str());
}

void FileBrowserActivity::drawFooter() {
  const char* backLabel =
      browserState == BrowserState::ChoosingMoveDestination
          ? tr(STR_BACK)
          : ((basepath == "/") ? (mode != Mode::Books ? tr(STR_BACK) : tr(STR_HOME)) : tr(STR_BACK));
  // In PickFirmware mode, Confirm on a .bin returns the path to the caller (not "open"); show
  // STR_SELECT instead. Directories in the same picker still descend, so keep STR_OPEN there.
  const bool selectingFile = mode != Mode::Books && !files.empty() && nav.selected >= 0 && nav.selected < listCount() &&
                             files[nav.selected].back() != '/';
  const bool movingHere = browserState == BrowserState::ChoosingMoveDestination && !files.empty() &&
                          nav.selected >= 0 && nav.selected < listCount() && files[nav.selected] == MOVE_HERE_ENTRY;
  const char* confirmLabel =
      files.empty() ? "" : (movingHere ? tr(STR_MOVE_HERE) : (selectingFile ? tr(STR_SELECT) : tr(STR_OPEN)));
  const auto labels = mainTabButtonLabels(backLabel, confirmLabel, !files.empty());
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void FileBrowserActivity::render(RenderLock&& lock) {
  if (editPopup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
  // Empty Books view: the frame drew the chrome and the bottom path band and
  // left the middle blank, so the backdrop + message land on top with one
  // more half refresh. The band spans what the old centred-text placeholder
  // used (below the content spacer, above the path band), so both themes
  // keep the message where it was.
  if (mode == Mode::Books && files.empty() && !editPopup.isActive()) {
    const auto& metrics = UITheme::getInstance().getMetrics();
    Rect band = pageContentRect();
    band.y += metrics.verticalSpacing;
    band.height = std::max(0, band.height - metrics.verticalSpacing * 2 - renderer.getLineHeight(SMALL_FONT_ID));
    GUI.drawEmptyState(renderer, band, tr(STR_NO_FILES_FOUND));
    renderer.displayBuffer(HalDisplay::HALF_REFRESH);
  }
}

size_t FileBrowserActivity::findEntry(const std::string& name) const {
  const auto found = std::find(files.begin(), files.end(), name);
  return found == files.end() ? 0 : static_cast<size_t>(found - files.begin());
}

void formatFileName(const std::string& filename, char* buffer, const size_t bufferSize) {
  if (filename.empty()) {
    buffer[0] = '\0';
    return;
  }
  const bool isDirectory = filename.back() == '/';
  const size_t dot = isDirectory ? filename.size() - 1 : filename.rfind('.');
  const int length = static_cast<int>(dot == std::string::npos ? filename.size() : dot);
  const char* format = isDirectory && !UITheme::getInstance().getTheme().showsFileIcons() ? "[%.*s]" : "%.*s";
  snprintf(buffer, bufferSize, format, length, filename.c_str());
  // Compose only the display copy; filesystem lookup needs the raw entry bytes.
  utf8ComposeNfcInPlace(buffer);
}

// The right-aligned tag: a book format when the reader can open the file
// ("EPUB", "PDF", "FB2"...), otherwise the plain uppercase extension.
void formatRowBadge(const std::string& filename, char* buffer, const size_t bufferSize) {
  buffer[0] = '\0';
  if (filename.empty() || filename.back() == '/') return;
  if (const char* badge = book_format::badgeFor(filename)) {
    snprintf(buffer, bufferSize, "%s", badge);
    return;
  }
  const char* dot = strrchr(filename.c_str(), '.');
  if (dot == nullptr || dot[1] == '\0') return;
  size_t n = 0;
  for (const char* c = dot + 1; *c != '\0' && n + 1 < bufferSize; ++c, ++n) {
    buffer[n] = (*c >= 'a' && *c <= 'z') ? static_cast<char>(*c - 'a' + 'A') : *c;
  }
  buffer[n] = '\0';
}

void FileBrowserActivity::provideRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  auto* self = static_cast<FileBrowserActivity*>(ctx);
  if (index >= self->files.size()) return;
  const std::string& entry = self->files[index];
  if (entry == MOVE_HERE_ENTRY) {
    item.label = tr(STR_MOVE_HERE);
    item.actionValue = static_cast<int16_t>(index);
    return;
  }
  formatFileName(entry, self->rowNameBuf, sizeof(self->rowNameBuf));
  item.label = self->rowNameBuf;
  formatRowBadge(entry, self->rowExtBuf, sizeof(self->rowExtBuf));
  if (self->rowExtBuf[0] != '\0') {
    item.value = self->rowExtBuf;
  }
  item.icon = fileRowIcon(entry);
  item.actionValue = static_cast<int16_t>(index);
}

void FileBrowserActivity::prewarmRowGlyphs(const int start) {
  const int total = static_cast<int>(files.size());
  int clamped = start;
  if (clamped > total - PREWARM_WINDOW) clamped = total - PREWARM_WINDOW;
  if (clamped < 0) clamped = 0;
  if (clamped == prewarmedStart) return;
  prewarmedStart = clamped;
  const int count = total - clamped < PREWARM_WINDOW ? total - clamped : PREWARM_WINDOW;

  struct PrewarmCtx {
    FileBrowserActivity* self;
    int first;
    int count;
  } prewarmCtx{this, clamped, count};
  renderer.prewarmFallbackText(
      uiScaleSpec().smallFontId,
      [](const void* ctx, uint32_t i) -> const char* {
        auto* c = const_cast<PrewarmCtx*>(static_cast<const PrewarmCtx*>(ctx));
        if (i < static_cast<uint32_t>(c->count)) {
          formatFileName(c->self->files[c->first + i], c->self->rowNameBuf, sizeof(c->self->rowNameBuf));
          return c->self->rowNameBuf;
        }
        return c->self->basepath.c_str();
      },
      &prewarmCtx, static_cast<uint32_t>(count) + 1);
}
