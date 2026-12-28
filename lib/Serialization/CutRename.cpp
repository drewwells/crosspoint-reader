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
}  // namespace

bool park(const char* path) {
  if (!Storage.exists(path)) return true;
  for (const char* suffix : {".bak", ".tmp"}) {
    const std::string spare = std::string(path) + suffix;
    if (!Storage.exists(spare.c_str())) continue;
    const Compare compared = compareFiles(path, spare.c_str());
    if (compared == Compare::Differ) continue;
    if (compared == Compare::Unknown) return false;
    std::string parked;
    for (int n = 0; n < 100; ++n) {
      parked = std::string(path) + ".cut" + std::to_string(n);
      if (!Storage.exists(parked.c_str())) break;
    }
    if (!Storage.rename(spare.c_str(), parked.c_str())) {
      LOG_ERR("CUT", "Could not set %s aside", spare.c_str());
      return false;
    }
  }
  return true;
}

}  // namespace cutRename
