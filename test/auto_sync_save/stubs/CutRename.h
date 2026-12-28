#pragma once
// The real one is tested on a card with cluster chains (store_recovery). Here a .bak equal to the file is set
// aside as it would be, or the call refuses.
#include <string>

#include "HalStorage.h"

namespace cutRename {
inline bool park(const char* path) {
  if (fakeCard::parkFails) return false;
  const auto file = fakeCard::files.find(path);
  const auto backup = fakeCard::files.find(std::string(path) + ".bak");
  if (file != fakeCard::files.end() && backup != fakeCard::files.end() && file->second == backup->second) {
    fakeCard::files[std::string(path) + ".cut0"] = backup->second;
    fakeCard::files.erase(backup);
  }
  return true;
}
}  // namespace cutRename
