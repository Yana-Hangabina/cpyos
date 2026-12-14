#include "EpubValidation.h"

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <HalStorage.h>
#include <Logging.h>
#include <ZipFile.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace epub_validation {
namespace {

// Minimum archive that can carry an EOCD record.
constexpr uint64_t kMinZipBytes = 22;
// container.xml is a few hundred bytes in every real EPUB (even with a handful
// of renditions); the cap only stops a hostile converter from making this file
// malloc an arbitrary block out of internal RAM.
constexpr size_t kMaxContainerBytes = 16 * 1024;
// A package document bigger than this is not a book we can open anyway, and it
// bounds the streamed scan's run time.
constexpr uint64_t kMaxPackageBytes = 64ull * 1024 * 1024;
constexpr size_t kScanChunk = 1024;
// Enough to keep a whole tag (including a namespace prefix) that straddles two
// streamed chunks; the matcher also accepts a prefix whose start was dropped.
constexpr size_t kOverlapBytes = 32;
constexpr char kContainerPath[] = "META-INF/container.xml";

bool asciiLowerEquals(std::string_view a, const char* b) {
  size_t i = 0;
  for (; i < a.size() && b[i] != '\0'; ++i) {
    char c = a[i];
    char d = b[i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (d >= 'A' && d <= 'Z') d = static_cast<char>(d - 'A' + 'a');
    if (c != d) return false;
  }
  return i == a.size() && b[i] == '\0';
}

// Reads the rootfile/@full-path attribute out of container.xml. Deliberately a
// substring scan, not an XML parse: container.xml has exactly one rootfile, and
// pulling in expat here would dwarf the check.
bool findPackagePath(const std::string& xml, std::string& out) {
  size_t at = 0;
  while ((at = xml.find("full-path", at)) != std::string::npos) {
    size_t cursor = at + 9;
    while (cursor < xml.size() && (xml[cursor] == ' ' || xml[cursor] == '\t' || xml[cursor] == '\r' ||
                                   xml[cursor] == '\n')) {
      ++cursor;
    }
    if (cursor >= xml.size() || xml[cursor] != '=') {
      at = cursor;
      continue;
    }
    ++cursor;
    while (cursor < xml.size() && (xml[cursor] == ' ' || xml[cursor] == '\t' || xml[cursor] == '\r' ||
                                   xml[cursor] == '\n')) {
      ++cursor;
    }
    if (cursor >= xml.size() || (xml[cursor] != '"' && xml[cursor] != '\'')) return false;
    const char quote = xml[cursor++];
    const size_t end = xml.find(quote, cursor);
    if (end == std::string::npos || end == cursor) return false;
    std::string path = xml.substr(cursor, end - cursor);
    // The value is an archive-relative path. Anything absolute or climbing
    // upwards is not what a spec-compliant container.xml can contain.
    if (path.empty() || path[0] == '/' || path.find("..") != std::string::npos) return false;
    out = std::move(path);
    return true;
  }
  return false;
}

// "%20" -> ' '. Returns the input unchanged when there is nothing to decode.
std::string percentDecode(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '%' && i + 2 < value.size()) {
      const auto hex = [](const char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
      };
      const int high = hex(value[i + 1]);
      const int low = hex(value[i + 2]);
      if (high >= 0 && low >= 0) {
        out.push_back(static_cast<char>((high << 4) | low));
        i += 2;
        continue;
      }
    }
    out.push_back(value[i]);
  }
  return out;
}

// True when `localName` starts an element at or after `from`, matching the
// reader's xmlLocalNameEquals(): "<spine" and "<opf:spine" are the same element.
// The ":" branch is only for a prefix whose "<" was dropped by the window trim.
bool findLocalElement(const std::string& window, const size_t from, const char* localName, size_t& at) {
  const size_t nameLen = std::strlen(localName);
  const auto isNameChar = [](const char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
           c == '-';
  };
  const auto isDelimiter = [](const char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '>' || c == '/';
  };
  for (size_t p = window.find('<', from); p != std::string::npos; p = window.find('<', p + 1)) {
    size_t nameAt = p + 1;
    if (nameAt >= window.size()) break;  // tag split after "<": the tail keeps it
    if (window[nameAt] == ':') {
      nameAt += 1;  // the prefix was trimmed away, ":" is what is left of it
    } else if (isNameChar(window[nameAt])) {
      size_t cursor = nameAt;
      while (cursor < window.size() && isNameChar(window[cursor])) ++cursor;
      if (cursor < window.size() && window[cursor] == ':') nameAt = cursor + 1;
    }
    if (window.compare(nameAt, nameLen, localName) != 0) continue;
    const size_t end = nameAt + nameLen;
    if (end < window.size() && isDelimiter(window[end])) {
      at = p;
      return true;
    }
  }
  return false;
}

// Streams the package document and looks for a spine that actually holds at
// least one itemref. Streaming keeps a huge OPF from costing a huge allocation.
class SpineProbe : public Print {
 public:
  size_t write(uint8_t data) override { return write(&data, 1); }

  size_t write(const uint8_t* data, size_t size) override {
    if (data == nullptr || size == 0) return size;
    window_.append(reinterpret_cast<const char*>(data), size);
    scan();
    keepTail();
    return size;  // never signal an early stop: the spine can sit past any prefix
  }

  bool sawSpine() const { return sawSpine_; }
  bool sawItemref() const { return sawItemref_; }

 private:
  void scan() {
    if (!sawSpine_) {
      size_t at = 0;
      if (!findLocalElement(window_, 0, "spine", at)) return;
      sawSpine_ = true;
      spineEnd_ = at + 6;
    }
    if (!sawItemref_) {
      size_t at = 0;
      if (findLocalElement(window_, spineEnd_, "itemref", at)) sawItemref_ = true;
    }
  }

  // Keep only the bytes that could still be the start of a split tag; spineEnd_
  // is rebased to stay valid for the next chunk.
  void keepTail() {
    if (window_.size() <= kOverlapBytes) return;
    const size_t drop = window_.size() - kOverlapBytes;
    window_.erase(0, drop);
    spineEnd_ = spineEnd_ > drop ? spineEnd_ - drop : 0;
  }

  std::string window_;
  size_t spineEnd_ = 0;
  bool sawSpine_ = false;
  bool sawItemref_ = false;
};

}  // namespace

bool validateEpubFile(const std::string& path, std::string& reason) {
  reason.clear();
  if (path.empty()) {
    reason = "no output path";
    return false;
  }

  HalFile probe = Storage.open(path.c_str(), O_RDONLY);
  if (!probe.isOpen() || probe.isDirectory()) {
    probe.close();
    reason = "output file is missing";
    return false;
  }
  const uint64_t fileSize = probe.fileSize64();
  probe.close();
  if (fileSize < kMinZipBytes) {
    reason = "output is not a ZIP archive";
    return false;
  }

  ZipFile zip(path);
  std::string containerName;
  const bool listed = zip.enumerateFileEntries([&containerName](std::string_view entry, uint32_t, uint32_t) {
    if (containerName.empty() && asciiLowerEquals(entry, kContainerPath)) containerName = entry;
  });
  if (!listed) {
    // No readable EOCD/central directory: a truncated or non-ZIP stream.
    reason = "output is not a ZIP archive";
    return false;
  }
  if (containerName.empty()) {
    reason = "missing META-INF/container.xml";
    return false;
  }

  size_t containerSize = 0;
  if (!zip.getInflatedFileSize(containerName.c_str(), &containerSize) || containerSize == 0) {
    reason = "cannot read META-INF/container.xml";
    return false;
  }
  if (containerSize > kMaxContainerBytes) {
    reason = "META-INF/container.xml is oversized";
    return false;
  }
  size_t containerBytes = 0;
  uint8_t* raw = zip.readFileToMemory(containerName.c_str(), &containerBytes, true);
  if (raw == nullptr) {
    reason = "cannot read META-INF/container.xml";
    return false;
  }
  const std::string container(reinterpret_cast<const char*>(raw), containerBytes);
  free(raw);

  std::string packagePath;
  if (!findPackagePath(container, packagePath)) {
    reason = "container.xml names no package document";
    return false;
  }

  size_t packageSize = 0;
  if (!zip.getInflatedFileSize(packagePath.c_str(), &packageSize)) {
    // Some packagers percent-encode spaces in full-path while the archive entry
    // keeps the literal name. Try the decoded spelling before rejecting.
    const std::string decoded = percentDecode(packagePath);
    if (decoded == packagePath || !zip.getInflatedFileSize(decoded.c_str(), &packageSize)) {
      reason = "package document is missing from the archive";
      return false;
    }
    packagePath = decoded;
  }
  if (packageSize == 0) {
    reason = "package document is empty";
    return false;
  }
  if (packageSize > kMaxPackageBytes) {
    reason = "package document is unreasonably large";
    return false;
  }

  // Stream the whole package document, like the reader does when it opens a
  // book (Epub.cpp reads the OPF the same way): the spine has to be found
  // wherever the manifest ends, and a 16 KB early-stop prefix would report a
  // false failure on a book with a large manifest.
  SpineProbe spine;
  if (!zip.readFileToStream(packagePath.c_str(), spine, kScanChunk)) {
    reason = "cannot read the package document";
    return false;
  }
  if (!spine.sawSpine()) {
    reason = "package document has no spine";
    return false;
  }
  if (!spine.sawItemref()) {
    reason = "package document has no spine items";
    return false;
  }
  return true;
}

}  // namespace epub_validation

#endif  // CROSSPOINT_PLUGIN_RUNTIME