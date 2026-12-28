#pragma once
// The real one is tested on a card with cluster chains (store_recovery). Here it only allows or refuses.
#include "HalStorage.h"

namespace cutRename {
inline bool park(const char*) { return !fakeCard::parkFails; }
}  // namespace cutRename
