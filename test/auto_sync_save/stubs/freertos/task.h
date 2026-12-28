#pragma once
#include <cstdint>

// The sync task runs to its end inside the call that creates it.
inline bool fakeTaskFails = false;
inline unsigned fakeTaskCreates = 0;
inline int xTaskCreatePinnedToCore(void (*task)(void*), const char*, uint32_t, void* argument, int, void*, int) {
  ++fakeTaskCreates;
  if (fakeTaskFails) return 0;
  task(argument);
  return 1;
}
inline void vTaskDelete(void*) {}
inline unsigned uxTaskGetStackHighWaterMark(void*) { return 0; }
