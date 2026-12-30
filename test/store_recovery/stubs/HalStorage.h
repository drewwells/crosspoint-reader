#pragma once
// The calls PersistableStore makes, on the SDK's card code and a fake card with power cuts.
#include <SDCardManager.h>

#include <cstdint>
#include <string>

inline constexpr int O_WRONLY = 8, O_APPEND = 16;

// Files are written from their start to their end; only that is modelled.
class HalFile {
 public:
  FsFile file;
  size_t pos = 0;
  explicit operator bool() const { return static_cast<bool>(file); }
  bool isDirectory() const { return false; }
  bool close() { return file.close(); }
  void flush() {}
  HalFile openNextFile() { return {}; }
  size_t getName(char*, size_t) const { return 0; }
  size_t fileSize() const { return static_cast<size_t>(file.fileSize()); }
  size_t size() const { return fileSize(); }
  uint64_t fileSize64() const { return file.fileSize(); }
  size_t position() const { return pos; }
  int available() const { return static_cast<int>(fileSize() - pos); }
  bool seek(size_t offset) {
    if (offset > fileSize()) return false;
    pos = offset;
    return file.seek(offset);
  }
  bool seekSet(size_t offset) { return seek(offset); }
  bool seekCur(size_t offset) { return seek(pos + offset); }
  bool truncate(size_t) { return false; }
  int read(void* destination, size_t count) {
    const int got = file.read(destination, count);
    if (got > 0) pos += got;
    return got;
  }
  size_t write(const void* data, size_t count) {
    if (count == 0) return 0;
    pos += count;
    return file.write(data, count);
  }
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage storage;
    return storage;
  }
  SDCardManager card;
  bool exists(const char* path) { return card.exists(path); }
  bool mkdir(const char* path) { return card.mkdir(path); }
  bool remove(const char* path) { return card.remove(path); }
  bool rename(const char* from, const char* to) { return card.rename(from, to); }
  bool removeDir(const char* path) { return card.removeDir(path); }
  String readFile(const char* path) { return card.readFile(path); }
  bool writeFile(const char* path, const String& content) { return card.writeFile(path, content); }
  bool openFileForWrite(const char* module, const char* path, HalFile& file) {
    return card.openFileForWrite(module, path, file.file);
  }
  bool openFileForRead(const char* module, const char* path, HalFile& file) {
    file.pos = 0;
    return card.openFileForRead(module, path, file.file);
  }
  bool openFileForRead(const char* module, const std::string& path, HalFile& file) {
    return openFileForRead(module, path.c_str(), file);
  }
  HalFile open(const char* path, int flags = O_RDONLY) {
    HalFile file;
    if (flags & O_TRUNC) {
      card.openFileForWrite("TEST", path, file.file);
    } else if (card.exists(path)) {
      card.openFileForRead("TEST", path, file.file);
    }
    return file;
  }
};

#define Storage HalStorage::getInstance()
