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
// version that produced `epubPath`; `pluginVersion`/`pluginSha` identify the
// converter, so a plugin update re-converts instead of reusing an output the
// old build wrote. Both default to empty for callers that do not track them,
// which reads as "unknown" and therefore as stale.
void record(const std::string& sourcePath, const std::string& epubPath, uint64_t sourceSize,
            uint32_t sourceMtime, const std::string& pluginId, const std::string& pluginVersion = std::string(),
            const std::string& pluginSha = std::string());

// Returns true and fills `epubPath` when the registry has a fresh conversion for
// this source: the recorded converter is the one installed now, the source
// size/mtime still match, and the output still passes structural EPUB
// validation. A recorded output that fails validation is dropped from the index.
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