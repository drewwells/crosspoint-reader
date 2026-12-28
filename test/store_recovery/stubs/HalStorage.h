#pragma once
// The calls PersistableStore makes, on the SDK's card code and its fake card with power cuts.
#include <SDCardManager.h>

#include <cstdint>

class HalFile {
 public:
  uint64_t bytes = 0;
  size_t fileSize() const { return static_cast<size_t>(bytes); }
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
  bool openFileForRead(const char*, const char* path, HalFile& file) {
    if (!card.exists(path)) return false;
    file.bytes = fakeSd::files.at(path).size();
    return true;
  }
};

#define Storage HalStorage::getInstance()
