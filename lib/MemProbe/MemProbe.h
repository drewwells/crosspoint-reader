#pragma once

// Memory measuring probe for the test build (env x4pro-memprobe). Call sites wrap everything in
// MEMPROBE(...), which expands to nothing unless CROSSPOINT_MEMPROBE is set.

#if defined(CROSSPOINT_MEMPROBE) && CROSSPOINT_MEMPROBE

#include <cstddef>
#include <cstdint>

#define MEMPROBE(...) __VA_ARGS__

namespace memprobe {

// Bits of the step mask. Keep STEP_NAMES in MemProbe.cpp in the same order.
enum class Step : uint8_t {
  Sync,    // background sync task alive
  Fetch,   // reading the place from the server
  Send,    // sending the place
  Tls,     // secure handshake
  Jump,    // chapter jump asked, its page not drawn yet
  Build,   // a chapter build is open (may be idle between steps)
  Layout,  // a chapter build is working
  Render,  // drawing a screen
  Shot,    // screenshot
  Web,     // web server handling a request
  Upload,  // web upload in progress
  Scan,    // Wi-Fi scan
  Join,    // Wi-Fi join
  Count
};

void begin();
// Main loop: prints what the probe collected.
void poll();
// Main loop, every 10 s, in this order: closeWindow() before the [MEM] line reads the heap,
// readInternal() for that line, logWindow() after it.
void closeWindow();
// Free and largest free block of internal memory from one call.
void readInternal(size_t& freeBytes, size_t& largestBlock);
void logWindow();

// Counted, for steps that may overlap themselves. `log` writes a step mark.
void enter(Step step, bool log = true);
void leave(Step step, bool log = true);
// Flags: setting twice is the same as once.
void set(Step step);
void clear(Step step);
// A step mark with no state change.
void note(const char* what);

// A/B test only. The size above which malloc tries external RAM: 4096 (the core's) or 1536 (the fix).
// Prints the Wi-Fi malloc counts, then starts them again. False for any other value.
bool setMallocLimit(uint32_t bytes);
// Prints the Wi-Fi driver's malloc counts since the last limit change, with the link state.
void logWifi();

class Scope {
 public:
  explicit Scope(const Step step, const bool log = true) : step(step), log(log) { enter(step, log); }
  ~Scope() { leave(step, log); }
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  const Step step;
  const bool log;
};

}  // namespace memprobe

#else

#define MEMPROBE(...)

#endif
