#pragma once
// One file on a card that can fail a seek or a read.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace fakeCard {
inline std::string file;
inline size_t failSeekAt = SIZE_MAX, failReadAt = SIZE_MAX;
inline int failedRead = -1;  // what that read returns
}  // namespace fakeCard

class HalFile {
 public:
  size_t fileSize() const { return fakeCard::file.size(); }
  bool seekSet(size_t offset) {
    at = offset;
    return offset != fakeCard::failSeekAt;
  }
  int read(void* out, size_t size) {
    if (at == fakeCard::failReadAt) return fakeCard::failedRead;
    std::memcpy(out, fakeCard::file.data() + at, size);
    return static_cast<int>(size);
  }

 private:
  size_t at = 0;
};

class HalStorage {
 public:
  bool openFileForRead(const char*, const std::string&, HalFile&) { return true; }
};
inline HalStorage Storage;
