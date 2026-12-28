#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

// Not MD5: any function of the bytes does here.
class MD5Builder {
 public:
  void begin() { data.clear(); }
  void add(const uint8_t* bytes, size_t size) { data.append(reinterpret_cast<const char*>(bytes), size); }
  void add(const char* text) { data += text; }
  void calculate() {}
  std::string toString() const { return std::to_string(std::hash<std::string>{}(data)); }

 private:
  std::string data;
};
