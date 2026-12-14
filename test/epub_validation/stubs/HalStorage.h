#pragma once

// In-memory stand-in for the SD HAL. It keeps the parts of HalFile/HalStorage
// that the converted-book registry and the EPUB probe actually touch, so both
// can be linked on the host unchanged.

#include <Print.h>

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifndef O_RDONLY
#define O_RDONLY 0
#endif
#ifndef O_WRONLY
#define O_WRONLY 1
#endif
#define O_CREAT 2
#define O_TRUNC 4
#define O_APPEND 8
using oflag_t = int;

namespace testfs {

struct Node {
  std::vector<uint8_t> data;
  uint32_t mtime = 1700000000;
  bool isDir = false;
};

std::map<std::string, Node>& files();
void clear();
inline std::map<std::string, Node>& files() {
  static std::map<std::string, Node> store;
  return store;
}
inline void clear() { files().clear(); }

}  // namespace testfs

class HalFile : public Print {
 public:
  HalFile() = default;
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;
  HalFile(HalFile&& other) { moveFrom(other); }
  HalFile& operator=(HalFile&& other) {
    if (this != &other) moveFrom(other);
    return *this;
  }
  ~HalFile() = default;

  bool isOpen() const { return open; }
  operator bool() const { return open; }
  bool close() {
    open = false;
    path.clear();
    return true;
  }
  bool isDirectory() const { return dir; }

  size_t size() { return fileSize(); }
  size_t fileSize() {
    testfs::Node* node = find();
    return node == nullptr ? 0 : node->data.size();
  }
  uint64_t fileSize64() { return fileSize(); }
  uint32_t modificationTime() {
    testfs::Node* node = find();
    return node == nullptr ? 0 : node->mtime;
  }
  size_t position() const { return pos; }
  bool seek(size_t offset) { return seekSet(offset); }
  bool seekSet(size_t offset) {
    testfs::Node* node = find();
    if (!open || node == nullptr || offset > node->data.size()) return false;
    pos = offset;
    return true;
  }
  bool seek64(uint64_t offset) { return seekSet(static_cast<size_t>(offset)); }
  bool seekCur(int64_t offset) {
    const int64_t target = static_cast<int64_t>(pos) + offset;
    return target >= 0 && seekSet(static_cast<size_t>(target));
  }
  bool truncate(uint64_t length) {
    testfs::Node* node = find();
    if (node == nullptr) return false;
    node->data.resize(static_cast<size_t>(length));
    return true;
  }
  int available() const { return 0; }

  int read(void* buf, size_t count) {
    testfs::Node* node = find();
    if (!open || node == nullptr) return 0;
    if (pos >= node->data.size()) return 0;
    const size_t availableBytes = node->data.size() - pos;
    const size_t take = count < availableBytes ? count : availableBytes;
    if (take > 0) std::memcpy(buf, node->data.data() + pos, take);
    pos += take;
    return static_cast<int>(take);
  }
  int read() {
    uint8_t byte = 0;
    return read(&byte, 1) == 1 ? byte : -1;
  }

  size_t write(const uint8_t* buf, size_t count) override {
    if (!writable) return 0;
    testfs::Node& node = testfs::files()[path];
    if (node.data.size() < pos + count) node.data.resize(pos + count);
    std::memcpy(node.data.data() + pos, buf, count);
    pos += count;
    return count;
  }
  size_t write(const void* buf, size_t count) { return write(static_cast<const uint8_t*>(buf), count); }
  size_t write(uint8_t byte) override { return write(&byte, 1); }

  void flush() {}

  friend class HalStorage;

 private:
  void moveFrom(HalFile& other) {
    open = other.open;
    writable = other.writable;
    dir = other.dir;
    pos = other.pos;
    path = std::move(other.path);
    other.open = false;
    other.writable = false;
    other.dir = false;
    other.pos = 0;
  }

  testfs::Node* find() {
    if (path.empty()) return nullptr;
    auto it = testfs::files().find(path);
    return it == testfs::files().end() ? nullptr : &it->second;
  }

  bool open = false;
  bool writable = false;
  bool dir = false;
  size_t pos = 0;
  std::string path;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  HalFile open(const char* path, oflag_t oflag = O_RDONLY) {
    HalFile file;
    bind(file, path, (oflag & O_WRONLY) != 0);
    return file;
  }

  bool exists(const char* path) { return testfs::files().count(path) != 0; }

  bool remove(const char* path) { return testfs::files().erase(path) > 0; }

  bool rename(const char* oldPath, const char* newPath) {
    auto it = testfs::files().find(oldPath);
    if (it == testfs::files().end()) return false;
    testfs::files()[newPath] = it->second;
    testfs::files().erase(it);
    return true;
  }

  bool replaceFile(const char* tmpPath, const char* path) { return rename(tmpPath, path); }

  bool mkdir(const char*, bool = true) { return true; }
  bool ensureDirectoryExists(const char*) { return true; }
  bool removeDir(const char*) { return true; }

  bool readFileToString(const char*, const std::string& path, size_t cap, std::string& out) {
    auto it = testfs::files().find(path);
    if (it == testfs::files().end() || it->second.data.empty() || it->second.data.size() > cap) return false;
    out.assign(reinterpret_cast<const char*>(it->second.data.data()), it->second.data.size());
    return true;
  }

  bool openFileForRead(const char*, const char* path, HalFile& file) {
    bind(file, path, false);
    return file.isOpen();
  }
  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    return openFileForRead("", path.c_str(), file);
  }
  bool openFileForWrite(const char*, const char* path, HalFile& file) {
    bind(file, path, true);
    if (file.isOpen()) testfs::files()[path].data.clear();
    return file.isOpen();
  }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) {
    return openFileForWrite("", path.c_str(), file);
  }

 private:
  void bind(HalFile& file, const char* path, bool forWrite) {
    file.close();
    if (path == nullptr || *path == '\0') return;
    if (forWrite) {
      testfs::Node& node = testfs::files()[path];
      node.isDir = false;
      file.open = true;
      file.writable = true;
      file.dir = false;
      file.pos = 0;
      file.path = path;
      return;
    }
    auto it = testfs::files().find(path);
    if (it == testfs::files().end()) return;
    file.open = true;
    file.writable = false;
    file.dir = it->second.isDir;
    file.pos = 0;
    file.path = path;
  }
};

#define Storage HalStorage::getInstance()
#define SdCard HalStorage::getInstance()

// Test-side helpers (not part of the firmware HAL).
namespace testfs {
inline void put(const std::string& path, std::vector<uint8_t> data, uint32_t mtime = 1700000000) {
  Node& node = files()[path];
  node.data = std::move(data);
  node.mtime = mtime;
  node.isDir = false;
}
inline void put(const std::string& path, const std::string& text, uint32_t mtime = 1700000000) {
  put(path, std::vector<uint8_t>(text.begin(), text.end()), mtime);
}
inline std::string text(const std::string& path) {
  auto it = files().find(path);
  if (it == files().end()) return {};
  return std::string(it->second.data.begin(), it->second.data.end());
}
inline bool has(const std::string& path) { return files().count(path) != 0; }
}  // namespace testfs