#pragma once
// A card whose names point at cluster chains, as FAT's do. A power cut can stop a rename with both names
// on one chain; removing or truncating either frees it, and the next write takes it over.
// Only what SDCardManager.cpp needs to build and to replace files.
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <string>

#include "WString.h"

using oflag_t = int;
constexpr oflag_t O_RDONLY = 0, O_RDWR = 1, O_CREAT = 2, O_TRUNC = 4;
using Sector_t = uint32_t;
constexpr uint8_t SHARED_SPI = 0;
constexpr uint8_t USER_SPI_BEGIN = 1;
constexpr uint8_t SD_CARD_ERROR_CMD0 = 1;
struct SdSpiConfig {
  SdSpiConfig(uint8_t, uint8_t, uint32_t) {}
  SdSpiConfig(uint8_t, uint8_t, uint32_t, void*) {}
};
class FsBlockDeviceInterface {
 public:
  virtual ~FsBlockDeviceInterface() = default;
  virtual void end() {}
  virtual bool isBusy() { return false; }
  virtual bool readSector(Sector_t, uint8_t*) { return false; }
  virtual bool readSectors(Sector_t, uint8_t*, size_t) { return false; }
  virtual bool writeSector(Sector_t, const uint8_t*) { return false; }
  virtual bool writeSectors(Sector_t, const uint8_t*, size_t) { return false; }
  virtual Sector_t sectorCount() { return 1024; }
  virtual bool syncDevice() { return true; }
};

namespace fakeSd {
struct PowerCut {};
inline std::map<std::string, int> names;   // name -> chain, 0 while empty
inline std::map<int, std::string> chains;  // what a chain holds, also after it is freed
inline std::set<int> used;
inline unsigned mutation = 0, cutAfter = 0, cutInside = 0;
inline bool fileSyncFails = false;
inline std::set<std::string> renameFails, readFails;

inline bool has(const std::string& name) { return names.count(name) != 0; }
inline std::string get(const std::string& name) {
  const int chain = names.at(name);
  return chain == 0 ? std::string() : chains[chain];
}
// Freed through another name: SdFat fails to free it a second time, and the name stays.
inline bool dangles(const std::string& name) { return has(name) && names[name] != 0 && !used.count(names[name]); }
inline void release(const std::string& name) {
  used.erase(names[name]);
  names[name] = 0;
}
// Takes the lowest free chain, as soon as a freed one can be taken.
inline void append(const std::string& name, const char* data, size_t size) {
  int& chain = names[name];
  if (chain == 0) {
    for (chain = 1; used.count(chain);) ++chain;
    used.insert(chain);
    chains[chain].clear();
  }
  chains[chain].append(data, size);
}
inline void put(const std::string& name, const std::string& content) {
  if (has(name)) release(name);
  names[name] = 0;
  if (!content.empty()) append(name, content.data(), content.size());
}
inline void clear() {
  names.clear();
  chains.clear();
  used.clear();
}
inline void afterMutation() {
  if (mutation == cutAfter) throw PowerCut{};
}
}  // namespace fakeSd

class FsVolume;
class FsFile {
 public:
  FsFile() = default;
  explicit FsFile(const char* path) : open_(true), path_(path) {}
  explicit operator bool() const { return open_; }
  bool openRoot(FsVolume*) { return open_ = true; }
  bool sync() { return !fakeSd::fileSyncFails; }
  uint64_t fileSize() const { return fakeSd::get(path_).size(); }
  uint64_t size() const { return fileSize(); }
  bool isDirectory() const { return false; }
  bool close() {
    open_ = false;
    return true;
  }
  int available() const { return cursor_ < fileSize(); }
  int read(void* destination, size_t count) {
    if (fakeSd::readFails.count(path_)) return -1;
    const std::string contents = fakeSd::get(path_);
    const size_t accepted = std::min(count, contents.size() - std::min(cursor_, contents.size()));
    std::memcpy(destination, contents.data() + cursor_, accepted);
    cursor_ += accepted;
    return static_cast<int>(accepted);
  }
  int read() {
    uint8_t byte;
    return read(&byte, 1) == 1 ? byte : -1;
  }
  FsFile openNextFile() { return FsFile(); }
  size_t getName(char*, size_t) const { return 0; }
  bool seek(size_t offset) {
    cursor_ = offset;
    return true;
  }
  size_t write(const void* data, size_t count) {
    ++fakeSd::mutation;
    fakeSd::append(path_, static_cast<const char*>(data), count);
    fakeSd::afterMutation();
    return count;
  }
  size_t print(const String& text) {
    ++fakeSd::mutation;
    fakeSd::append(path_, text.data(), text.size());
    fakeSd::afterMutation();
    return text.size();
  }

 private:
  bool open_ = false;
  std::string path_;
  size_t cursor_ = 0;
};

class FsVolume {
 public:
  bool begin(FsBlockDeviceInterface*) { return true; }
  void end() {}
  FsFile open(const char* path, oflag_t flags = O_RDONLY) {
    if (flags & O_TRUNC) {
      if (fakeSd::dangles(path)) return FsFile();
      ++fakeSd::mutation;
      fakeSd::put(path, "");
      fakeSd::afterMutation();
    }
    return fakeSd::has(path) ? FsFile(path) : FsFile();
  }
  bool exists(const char* path) const { return fakeSd::has(path); }
  bool mkdir(const char*, bool = true) { return true; }
  bool rmdir(const char*) { return true; }
  bool remove(const char* path) {
    if (!fakeSd::has(path) || fakeSd::dangles(path)) return false;
    ++fakeSd::mutation;
    fakeSd::release(path);
    fakeSd::names.erase(path);
    fakeSd::afterMutation();
    return true;
  }
  bool rename(const char* from, const char* to) {
    if (fakeSd::renameFails.count(from) || !fakeSd::has(from) || fakeSd::has(to)) return false;
    ++fakeSd::mutation;
    fakeSd::names[to] = fakeSd::names[from];
    if (fakeSd::mutation == fakeSd::cutInside) throw fakeSd::PowerCut{};
    fakeSd::names.erase(from);
    fakeSd::afterMutation();
    return true;
  }
  uint32_t clusterCount() const { return 1; }
  uint32_t bytesPerCluster() const { return 512; }
  int32_t freeClusterCount() const { return 1; }
};

class SdFat : public FsVolume {
 public:
  FsBlockDeviceInterface* card() { return &card_; }
  bool begin(uint8_t, uint32_t) { return true; }
  bool cardBegin(SdSpiConfig) { return true; }
  bool volumeBegin() { return true; }
  int sdErrorCode() const { return 0; }
  int sdErrorData() const { return 0; }

 private:
  FsBlockDeviceInterface card_;
};
