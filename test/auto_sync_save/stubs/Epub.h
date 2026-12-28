#pragma once
#include <cstddef>
#include <string>

class Epub {
 public:
  Epub(const std::string&, const std::string&) {}
  static inline bool loads = false;
  bool load(bool, bool) { return loads; }
  size_t getBookSize() const { return 0; }
  int getSpineIndexForSize(size_t) const { return 0; }
};
