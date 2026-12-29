#pragma once
// The calls PersistableStore makes, on the SDK's card code and a fake card with power cuts.
#include <SDCardManager.h>

#include <cstdint>

class HalFile {
 public:
  FsFile file;
  size_t fileSize() const { return static_cast<size_t>(file.fileSize()); }
  size_t size() const { return fileSize(); }
  uint64_t fileSize64() const { return file.fileSize(); }
  explicit operator bool() const { return static_cast<bool>(file); }
  bool close() { return file.close(); }
  int read(void* destination, size_t count) { return file.read(destination, count); }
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
  String readFile(const char* path) { return card.readFile(path); }
  bool writeFile(const char* path, const String& content) { return card.writeFile(path, content); }
  bool openFileForWrite(const char* module, const char* path, HalFile& file) {
    return card.openFileForWrite(module, path, file.file);
  }
  bool openFileForRead(const char* module, const char* path, HalFile& file) {
    return card.openFileForRead(module, path, file.file);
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
