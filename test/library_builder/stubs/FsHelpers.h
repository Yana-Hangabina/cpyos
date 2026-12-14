#pragma once

#include <string>
#include <string_view>

namespace FsHelpers {
// Signatures follow lib/FsHelpers/FsHelpers.h (string_view, not string):
// LibraryBuilder passes the walk's string_view paths straight in.
inline bool checkFileExtension(std::string_view path, const char* extension) { return path.ends_with(extension); }
inline bool hasEpubExtension(std::string_view path) { return checkFileExtension(path, ".epub"); }
inline bool hasFb2Extension(std::string_view path) { return checkFileExtension(path, ".fb2"); }
inline bool hasXtcExtension(std::string_view path) {
  return checkFileExtension(path, ".xtc") || checkFileExtension(path, ".xtch");
}
// Mirrors lib/FsHelpers: firmware-owned and OS-owned names the shelf never indexes.
inline bool isProtectedPathComponent(const std::string_view component) {
  return component.empty() || component.front() == '.' || component == "System Volume Information" ||
         component == "XTCache";
}
}  // namespace FsHelpers
