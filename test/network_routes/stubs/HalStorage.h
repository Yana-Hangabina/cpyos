#pragma once
// Host-test stub for the SD layer src/network/RouteMemory.cpp uses.
//
// It exists so the *persistence* half of the module -- the part that cannot be reached
// from a pure header test -- runs against the shipped .cpp instead of against a
// description of it. The real API surface is the four calls FontExtras.cpp already makes
// (readFileToString / ensureDirectoryExists / openFileForWrite / exists+remove), copied in
// shape from test/library_builder/stubs/HalStorage.h.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace route_stub {

inline std::map<std::string, std::string> files;
inline std::vector<std::string> dirs;
inline int writes = 0;
inline int reads = 0;
inline bool failOpenForWrite = false;
inline bool failMkdir = false;
inline bool failShortWrite = false;

inline void reset() {
  files.clear();
  dirs.clear();
  writes = 0;
  reads = 0;
  failOpenForWrite = false;
  failMkdir = false;
  failShortWrite = false;
}

}  // namespace route_stub

// HttpDownloader.h reaches millis() transitively through Arduino.h on every real target.
// The stub declares it so the same translation unit can be type-checked off-device; it is
// never called by the route-memory test, which does not go near the clock.
inline unsigned long millis() { return 0UL; }

class HalFile {
 public:
  HalFile() = default;
  explicit HalFile(std::string path) : path_(std::move(path)), open_(true) {}

  size_t write(const uint8_t* data, size_t length) {
    if (!open_) return 0;
    size_t accepted = length;
    // Half the record, not the last byte: dropping a trailing newline still parses, so a
    // one-byte truncation would let the "power loss" case pass as a whole write.
    if (route_stub::failShortWrite) accepted = length / 2;
    route_stub::files[path_].assign(reinterpret_cast<const char*>(data), accepted);
    ++route_stub::writes;
    return accepted;
  }
  int read(void* output, size_t length) {
    if (!open_) return -1;
    const std::string& content = route_stub::files[path_];
    const size_t n = (length < content.size() - position_) ? length : content.size() - position_;
    std::memcpy(output, content.data() + position_, n);
    position_ += n;
    return static_cast<int>(n);
  }
  size_t size() const {
    auto it = route_stub::files.find(path_);
    return it == route_stub::files.end() ? 0u : it->second.size();
  }
  bool close() { return true; }  // the stub flushes on write; DESTRUCTOR_CLOSES_FILE is real-hardware behaviour

 private:
  std::string path_;
  bool open_ = false;
  size_t position_ = 0;
};

struct RouteStubStorage {
  bool readFileToString(const char*, const std::string& path, size_t cap, std::string& out) {
    ++route_stub::reads;
    auto it = route_stub::files.find(path);
    if (it == route_stub::files.end()) return false;
    out = it->second.substr(0, cap);
    return true;
  }
  bool readFileToString(const char* module, const char* path, size_t cap, std::string& out) {
    return readFileToString(module, std::string(path), cap, out);
  }
  bool ensureDirectoryExists(const std::string& dir) {
    if (route_stub::failMkdir) return false;
    if (std::find(route_stub::dirs.begin(), route_stub::dirs.end(), dir) == route_stub::dirs.end()) {
      route_stub::dirs.push_back(dir);
    }
    return true;
  }
  bool ensureDirectoryExists(const char* dir) { return ensureDirectoryExists(std::string(dir)); }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) {
    if (route_stub::failOpenForWrite) return false;
    file = HalFile(path);
    return true;
  }
  bool openFileForWrite(const char* module, const char* path, HalFile& file) {
    return openFileForWrite(module, std::string(path), file);
  }
  bool exists(const std::string& path) const { return route_stub::files.count(path) != 0; }
  bool exists(const char* path) const { return exists(std::string(path)); }
  bool remove(const std::string& path) { return route_stub::files.erase(path) != 0; }
  bool remove(const char* path) { return remove(std::string(path)); }
};

inline RouteStubStorage Storage;
