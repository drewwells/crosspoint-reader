#pragma once
#include <cstdint>

struct CrossPointPosition {
  int spineIndex;
  int pageNumber;
  int totalPages;
  uint32_t visibleTextOffset = 0;
  bool hasVisibleTextOffset = false;
  bool hasResolvedSpineIndex = false;
};
