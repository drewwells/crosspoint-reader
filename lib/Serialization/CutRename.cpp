#include "CutRename.h"

#include <HalStorage.h>
#include <Logging.h>

#include <cstring>
#include <string>

namespace cutRename {
namespace {
// Two names of one chain have the same size and bytes; anything that differs has its own.
enum class Compare { Same, Differ, Unknown };

Compare compareFiles(const char* path, const char* other) {
  HalFile a, b;
  if (!Storage.openFileForRead("CUT", path, a) || !Storage.openFileForRead("CUT", other, b)) return Compare::Unknown;
  size_t left = a.fileSize();
  // An empty file has no cluster to share.
  if (left != b.fileSize() || left == 0) return Compare::Differ;
  uint8_t chunkA[64];
  uint8_t chunkB[64];
  while (left > 0) {
    const size_t want = left < sizeof(chunkA) ? left : sizeof(chunkA);
    if (a.read(chunkA, want) != static_cast<int>(want) || b.read(chunkB, want) != static_cast<int>(want))
      return Compare::Unknown;
    if (memcmp(chunkA, chunkB, want) != 0) return Compare::Differ;
    left -= want;
  }
  return Compare::Same;
}

// Renames `file` to <base>.cut<N>, which frees nothing.
bool setAside(const char* file, const char* base) {
  std::string parked;
  for (int n = 0; n < 100; ++n) {
    parked = std::string(base) + ".cut" + std::to_string(n);
    if (!Storage.exists(parked.c_str())) break;
  }
  if (Storage.rename(file, parked.c_str())) return true;
  LOG_ERR("CUT", "Could not set %s aside", file);
  return false;
}
}  // namespace

bool park(const char* path) {
  if (!Storage.exists(path)) return true;
  for (const char* suffix : {".bak", ".tmp"}) {
    const std::string spare = std::string(path) + suffix;
    if (!Storage.exists(spare.c_str())) continue;
    const Compare compared = compareFiles(path, spare.c_str());
    if (compared == Compare::Differ) continue;
    if (compared == Compare::Unknown) return false;
    // Named after `path`, not after the spare.
    if (!setAside(spare.c_str(), path)) return false;
  }
  return true;
}

bool setAsideCopy(const char* path, const char* copy) {
  return compareFiles(path, copy) == Compare::Same && setAside(copy, copy);
}

}  // namespace cutRename
