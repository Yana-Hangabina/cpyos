#pragma once

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <cstdint>
#include <string>

// One row per source book that an installed converter has turned into an EPUB.
// The file browser uses this registry to:
//   * keep the source row as the single visible entry and hide the generated
//     EPUB artifact, and
//   * reopen the existing EPUB without re-running the converter when the source
//     size/mtime still match.
//
// The registry lives under /.crosspoint/plugin_convert/index.txt and is owned by
// the host, never by a plugin.
namespace converted_books {

// Reloads the registry and drops entries whose source or EPUB disappeared. Call
// when a folder is listed; it is cheap (one small file, one stat per live row).
void refresh();

// Records a committed conversion. `sourceSize`/`sourceMtime` identify the
// version that produced `epubPath`.
void record(const std::string& sourcePath, const std::string& epubPath, uint64_t sourceSize,
            uint32_t sourceMtime, const std::string& pluginId);

// Returns true and fills `epubPath` when the registry has a fresh conversion for
// this source (the EPUB exists and the source size/mtime still match).
bool freshOutputFor(const std::string& sourcePath, std::string* epubPath);
// Any recorded output for this source, even if stale. Conversion reuses the
// path so a changed source does not leave the old artifact visible.
bool outputForSource(const std::string& sourcePath, std::string* epubPath);

// True when `epubPath` is a generated artifact listed in the registry. The file
// browser hides these rows so the user sees one book, not source + artifact.
bool isGeneratedEpub(const std::string& epubPath);

// Drops a registry entry (used when the user deletes the source). Not required
// for correctness: refresh() prunes missing sources.
void forgetSource(const std::string& sourcePath);

}  // namespace converted_books

#endif  // CROSSPOINT_PLUGIN_RUNTIME