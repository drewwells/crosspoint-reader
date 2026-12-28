#pragma once
// A card that can refuse each step of saving the sync records.
#include <cstddef>
#include <functional>
#include <string>

namespace fakeCard {
inline bool openFails = false, shortWrite = false, closeFails = false, replaceFails = false;
inline unsigned attempts = 0;
inline unsigned replaceFailuresLeft = 0;
inline std::string written, saved;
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
  bool readFileToString(const char*, const std::string&, size_t, std::string&) { return false; }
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
