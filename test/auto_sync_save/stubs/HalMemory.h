#pragma once
#include <cstddef>

// Free memory: the internal kind, and the default kind, which counts external memory too.
namespace fakeHeap {
inline size_t internalFree = 99768;
}  // namespace fakeHeap

struct HalMemory {
  struct HeapStats {
    size_t freeBytes;
  };
  static HeapStats getInternalHeap() { return {fakeHeap::internalFree}; }
  static HeapStats getDefaultHeap() { return {fakeHeap::internalFree + 8 * 1024 * 1024}; }
};
