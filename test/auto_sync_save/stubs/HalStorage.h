#pragma once
// A card that can refuse each step of saving the sync records.
#include <cstddef>
#include <functional>
#include <map>
#include <string>

namespace fakeCard {
inline bool openFails = false, shortWrite = false, closeFails = false, replaceFails = false;
inline bool parkFails = false;
inline unsigned attempts = 0;
inline unsigned replaceFailuresLeft = 0;
inline std::string written, saved;
inline std::map<std::string, std::string> files;  // what there is to read at start
inline std::function<void()> duringWrite;
}  // namespace fakeCard

class HalFile {
 public:
  size_t write(const void* data, size_t size) {
    fakeCard::written.assign(static_cast<const char*>(data), size);
    if (fakeCard::duringWrite) fakeCard::duringWrite();
    return fakeCard::shortWrite ? size / 2 : size;
  }
  void flush() {}
  bool close() { return !fakeCard::closeFails; }
};

class HalStorage {
 public:
  bool exists(const char*) { return true; }
  bool ensureDirectoryExists(const char*) { return true; }
  bool readFileToString(const char*, const std::string& path, size_t, std::string& out) {
    const auto found = fakeCard::files.find(path);
    if (found == fakeCard::files.end()) return false;
    out = found->second;
    return true;
  }
  bool remove(const char* path) { return fakeCard::files.erase(path) > 0; }
  bool openFileForWrite(const char*, const char*, HalFile&) {
    ++fakeCard::attempts;
    return !fakeCard::openFails;
  }
  bool replaceFile(const char*, const char*) {
    if (fakeCard::replaceFails) return false;
    if (fakeCard::replaceFailuresLeft > 0) return fakeCard::replaceFailuresLeft-- == 0;
    fakeCard::saved = fakeCard::written;
    return true;
  }
};
inline HalStorage Storage;
