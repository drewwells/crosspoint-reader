#pragma once
#include <string>

// What BookCacheUtils asks for. No cache folder: removeBookFile() has its own concerns here.
struct Epub {
  static std::string findCachePath(const std::string&, const char*) { return ""; }
};
