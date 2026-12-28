#include "MemProbe.h"

#if defined(CROSSPOINT_MEMPROBE) && CROSSPOINT_MEMPROBE

#include <Arduino.h>
#include <Logging.h>
#include <WiFi.h>
#include <esp_attr.h>
#include <esp_cpu_utils.h>
#include <esp_debug_helpers.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <esp_private/cache_utils.h>
#include <esp_private/wifi_os_adapter.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <cstdio>

#include "MemProbeLogic.h"

#ifndef CROSSPOINT_MEMPROBE_LOW
#define CROSSPOINT_MEMPROBE_LOW 60000
#endif

namespace memprobe {
namespace {

constexpr uint32_t CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t PERIOD_MS = 5;
constexpr uint32_t STACK_BYTES = 3072;
// Above the app's tasks, below the Wi-Fi and lwIP tasks.
constexpr UBaseType_t PRIORITY = 15;
// Bounds the walk, which holds the heap lock with interrupts masked (watchdog: 300 ms).
constexpr uint32_t MAX_WALK_BLOCKS = 6000;
constexpr size_t MARKS = 64;
// An episode makes up to eight; the main loop can be busy for seconds.
constexpr size_t REPORTS = 12;
constexpr size_t BACKTRACE = 8;
constexpr size_t ALLOCS = 24;
constexpr size_t ALLOC_MIN = 4096;
constexpr size_t ALLOC_BACKTRACE = 8;
constexpr size_t TASK_NAME = 12;
constexpr size_t LARGEST_PRINTED = 8;
constexpr uint32_t BASELINE_BOOT_MS = 30000;
constexpr uint32_t BASELINE_WIFI_MS = 15000;
constexpr size_t STEPS = static_cast<size_t>(Step::Count);
constexpr const char* STEP_NAMES[STEPS] = {"sync",   "fetch", "send", "tls",    "jump", "build", "layout",
                                           "render", "shot",  "web",  "upload", "scan", "join"};

struct Mark {
  uint32_t ms;
  const char* what;  // flash string
  char sign;         // '+' start, '-' end, ' ' event
  uint16_t mask;
  uint32_t freeBytes;
  uint32_t low;
  uint32_t largest;
};

// One internal allocation of ALLOC_MIN bytes or more. seq 0 = empty.
struct Alloc {
  uint32_t seq;
  uint32_t ms;
  uint32_t size;
  uint32_t caps;
  uint32_t address;
  uint32_t pc[ALLOC_BACKTRACE];
  char task[TASK_NAME];
};

enum class Kind : uint8_t { BaselineBoot, BaselineWifi, Start, First, Deeper, End };

struct Report {
  Kind kind;
  uint16_t mask;  // Start: steps active then. End: every step seen during the episode.
  uint32_t ms;
  uint32_t freeBytes;
  uint32_t largest;  // End only, read with freeBytes
  uint32_t walkUs;
  uint32_t maxGapMs;
  EpisodeTracker::Episode episode;
  Census census;
};

struct Failure {
  uint32_t ms;
  uint32_t size;
  uint32_t caps;
  uint32_t freeBytes;
  const char* function;
  uint32_t pc[BACKTRACE];
};

StaticTask_t taskBuffer;
StackType_t taskStack[STACK_BYTES];
TaskHandle_t task = nullptr;

std::atomic<uint8_t> active[STEPS];
std::atomic<uint16_t> seen{0};  // steps entered since the sampler last looked
std::atomic<uint32_t> lowSinceMark{UINT32_MAX};
std::atomic<uint32_t> windowLow{UINT32_MAX};
std::atomic<uint32_t> gotIpMs{0};
std::atomic<uint32_t> windowGapMs{0};
uint32_t regionLow = 0;  // main loop only

// The wrappers run from any task or interrupt, early in boot and with the flash cache off. So until
// begin() sets allocsOn they only forward, and afterwards they touch internal RAM and IRAM or ROM code only.
portMUX_TYPE allocLock = portMUX_INITIALIZER_UNLOCKED;
DRAM_ATTR Alloc allocs[ALLOCS];
DRAM_ATTR uint32_t allocSeq = 0;
DRAM_ATTR volatile bool allocsOn = false;
DRAM_ATTR bool recording = false;  // guarded by allocLock

// Marks: several tasks write, the main loop reads.
portMUX_TYPE markLock = portMUX_INITIALIZER_UNLOCKED;
size_t markHead = 0;
size_t markCount = 0;
uint32_t marksDropped = 0;

// Reports: the sampler writes, the main loop reads.
std::atomic<uint32_t> reportHead{0};
std::atomic<uint32_t> reportTail{0};
std::atomic<uint32_t> reportsDropped{0};

// The buffers live in PSRAM, so that the probe takes as little as it can of the memory it measures.
// Allocated once in begin(); null means the probe is off. working and sizeTable are the sampler's.
struct Buffers {
  Mark marks[MARKS];
  Report reports[REPORTS];
  Report working;
  SizeTable sizeTable;
  // Main loop only: the calm census later ones are compared with.
  Census baseline;
  bool hasBaseline;
};
Buffers* buffers = nullptr;

portMUX_TYPE failLock = portMUX_INITIALIZER_UNLOCKED;
DRAM_ATTR Failure firstFailure;
DRAM_ATTR Failure lastFailure;
DRAM_ATTR uint32_t failures = 0;

uint32_t freeNow() { return heap_caps_get_free_size(CAPS); }

void atomicMax(std::atomic<uint32_t>& target, const uint32_t value) {
  uint32_t seenValue = target.load(std::memory_order_relaxed);
  while (value > seenValue && !target.compare_exchange_weak(seenValue, value)) {
  }
}

void atomicMin(std::atomic<uint32_t>& target, const uint32_t value) {
  uint32_t seenValue = target.load(std::memory_order_relaxed);
  while (value < seenValue && !target.compare_exchange_weak(seenValue, value)) {
  }
}

uint16_t stepMask() {
  uint16_t mask = 0;
  for (size_t i = 0; i < STEPS; i++) {
    if (active[i].load()) mask |= 1u << i;
  }
  return mask;
}

void addMark(const char* what, const char sign) {
  if (!buffers) return;
  Mark mark;
  mark.ms = millis();
  mark.what = what;
  mark.sign = sign;
  mark.mask = stepMask();
  // One call for both, so they belong together. Walks the heap under its lock.
  multi_heap_info_t info;
  heap_caps_get_info(&info, CAPS);
  mark.freeBytes = info.total_free_bytes;
  mark.largest = info.largest_free_block;
  mark.low = std::min(lowSinceMark.exchange(UINT32_MAX), mark.freeBytes);
  portENTER_CRITICAL(&markLock);
  if (markCount < MARKS) {
    buffers->marks[(markHead + markCount) % MARKS] = mark;
    markCount++;
  } else {
    marksDropped++;
  }
  portEXIT_CRITICAL(&markLock);
}

struct Walk {
  Census* census;
  uint32_t blocks;
};

// Runs with the heap lock held: no allocation, no logging, no blocking.
bool onBlock(walker_heap_into_t heap, walker_block_info_t block, void* context) {
  auto* walk = static_cast<Walk*>(context);
  if (walk->blocks >= MAX_WALK_BLOCKS) {
    walk->census->truncated = true;
    return false;
  }
  walk->blocks++;
  // The address malloc handed out: light poisoning puts 8 bytes in front of it.
  addBlock(*walk->census, buffers->sizeTable, heap.start, reinterpret_cast<uint32_t>(block.ptr) + 8, block.size,
           block.used);
  return true;
}

void takeCensus(Report& report) {
  report.census = {};
  buffers->sizeTable = {};
  Walk walk{&report.census, 0};
  report.ms = millis();
  report.freeBytes = freeNow();
  const int64_t start = esp_timer_get_time();
  heap_caps_walk(CAPS, onBlock, &walk);
  report.walkUs = static_cast<uint32_t>(esp_timer_get_time() - start);
  finishCensus(report.census, buffers->sizeTable);
}

void publish(const Report& report) {
  const uint32_t tail = reportTail.load();
  if (tail - reportHead.load() >= REPORTS) {
    reportsDropped++;
    return;
  }
  buffers->reports[tail % REPORTS] = report;
  reportTail.store(tail + 1);
}

void sampler(void*) {
  Report& working = buffers->working;
  EpisodeTracker::Config config;
  config.threshold = CROSSPOINT_MEMPROBE_LOW;
  EpisodeTracker tracker(config);
  uint16_t episodeSteps = 0;
  bool bootBaseline = false;
  bool wifiBaseline = false;
  uint32_t lastMs = millis();
  uint32_t maxGap = 0;

  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(PERIOD_MS));
    const uint32_t now = millis();
    const uint32_t freeBytes = freeNow();
    atomicMin(lowSinceMark, freeBytes);
    atomicMin(windowLow, freeBytes);
    const uint16_t mask = stepMask();
    const uint16_t entered = seen.exchange(0);
    if (tracker.active()) {
      episodeSteps |= mask | entered;
      maxGap = std::max(maxGap, now - lastMs);
    }
    atomicMax(windowGapMs, now - lastMs);
    lastMs = now;

    bool walkNow = false;
    switch (tracker.update(freeBytes, now, walkNow)) {
      case EpisodeTracker::Event::Started:
        episodeSteps = mask | entered;
        maxGap = 0;
        working = {};
        working.kind = Kind::Start;
        working.mask = mask;
        working.ms = now;
        working.freeBytes = freeBytes;
        working.episode = tracker.episode();
        publish(working);
        if (walkNow) {
          takeCensus(working);
          working.kind = Kind::First;
          working.mask = stepMask();
          working.episode = tracker.episode();
          publish(working);
        }
        break;
      case EpisodeTracker::Event::Deeper:
        // Printed at once: a stop or a reflash may follow a drop closely.
        working = {};
        takeCensus(working);
        working.kind = Kind::Deeper;
        working.mask = stepMask();
        working.episode = tracker.episode();
        publish(working);
        break;
      case EpisodeTracker::Event::Ended:
        working = {};
        working.kind = Kind::End;
        working.mask = episodeSteps;
        working.ms = now;
        {
          multi_heap_info_t info;
          heap_caps_get_info(&info, CAPS);
          working.freeBytes = info.total_free_bytes;
          working.largest = info.largest_free_block;
        }
        working.maxGapMs = maxGap;
        working.episode = tracker.episode();
        publish(working);
        break;
      case EpisodeTracker::Event::None:
        break;
    }

    // Calm censuses to compare against: radio off after boot, and settled on Wi-Fi.
    if (tracker.active() || mask != 0 || freeBytes <= config.threshold + config.hysteresis) continue;
    const uint32_t ip = gotIpMs.load();
    const bool bootDue = !bootBaseline && now >= BASELINE_BOOT_MS && ip == 0 && WiFi.getMode() == WIFI_MODE_NULL;
    const bool wifiDue = !wifiBaseline && ip != 0 && now - ip >= BASELINE_WIFI_MS;
    if (bootDue || wifiDue) {
      working = {};
      takeCensus(working);
      working.kind = bootDue ? Kind::BaselineBoot : Kind::BaselineWifi;
      publish(working);
      (bootDue ? bootBaseline : wifiBaseline) = true;
    }
  }
}

// Return addresses, innermost first.
void IRAM_ATTR backtrace(uint32_t* pc, const size_t count) {
  esp_backtrace_frame_t frame{};
  esp_backtrace_get_start(&frame.pc, &frame.sp, &frame.next_pc);
  for (size_t i = 0; i < count && frame.next_pc != 0; i++) {
    if (!esp_backtrace_get_next_frame(&frame)) break;
    pc[i] = esp_cpu_process_stack_pc(frame.pc);
  }
}

void IRAM_ATTR __attribute__((noinline)) recordAlloc(const void* ptr, const size_t size, const uint32_t caps) {
  if (!allocsOn || size < ALLOC_MIN || !ptr || !esp_ptr_internal(ptr)) return;
  // Nothing below allocates. Should that ever change, the flag ends the recursion: the lock keeps the
  // other core out and this core's interrupts off, so a set flag can only be our own call.
  portENTER_CRITICAL_SAFE(&allocLock);
  if (recording) {
    portEXIT_CRITICAL_SAFE(&allocLock);
    return;
  }
  recording = true;
  Alloc a{};
  a.ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
  a.size = size;
  a.caps = caps;
  a.address = reinterpret_cast<uint32_t>(ptr);
  // The first entries are the probe's own; addr2line names them.
  backtrace(a.pc, ALLOC_BACKTRACE);
  const TaskHandle_t current = xTaskGetCurrentTaskHandle();
  static DRAM_ATTR const char ISR[] = "isr";
  static DRAM_ATTR const char BOOT[] = "boot";
  const char* name = xPortInIsrContext() ? ISR : current ? pcTaskGetName(current) : BOOT;
  for (size_t i = 0; i + 1 < TASK_NAME && name[i]; i++) a.task[i] = name[i];
  a.seq = ++allocSeq;
  allocs[(a.seq - 1) % ALLOCS] = a;
  recording = false;
  portEXIT_CRITICAL_SAFE(&allocLock);
}

void IRAM_ATTR onAllocFailed(const size_t size, const uint32_t caps, const char* function) {
  Failure f{};
  f.ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
  f.size = size;
  f.caps = caps;
  // In flash: not callable with the cache off.
  f.freeBytes = spi_flash_cache_enabled() ? heap_caps_get_free_size(CAPS) : 0;
  f.function = function;
  backtrace(f.pc, BACKTRACE);
  portENTER_CRITICAL_SAFE(&failLock);
  if (failures == 0) firstFailure = f;
  lastFailure = f;
  failures++;
  portEXIT_CRITICAL_SAFE(&failLock);
}

void onWifi(const arduino_event_id_t event, const arduino_event_info_t info) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_START:
      note("wifi-sta-start");
      break;
    case ARDUINO_EVENT_WIFI_STA_STOP:
      gotIpMs.store(0);
      clear(Step::Join);
      clear(Step::Scan);
      note("wifi-sta-stop");
      break;
    case ARDUINO_EVENT_WIFI_AP_START:
      note("wifi-ap-start");
      break;
    case ARDUINO_EVENT_WIFI_AP_STOP:
      note("wifi-ap-stop");
      break;
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      note("wifi-connected");
      break;
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      gotIpMs.store(millis() | 1);
      clear(Step::Join);
      clear(Step::Scan);
      note("wifi-got-ip");
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      gotIpMs.store(0);
      // A join starts by leaving; that event must not end it.
      if (info.wifi_sta_disconnected.reason != WIFI_REASON_ASSOC_LEAVE) clear(Step::Join);
      note("wifi-disconnected");
      break;
    case ARDUINO_EVENT_WIFI_SCAN_DONE:
      clear(Step::Scan);
      note("wifi-scan-done");
      break;
    default:
      break;
  }
}

void maskNames(const uint16_t mask, char* out, const size_t size) {
  size_t used = 0;
  out[0] = '\0';
  for (size_t i = 0; i < STEPS && used + 1 < size; i++) {
    if (!(mask & (1u << i))) continue;
    used += snprintf(out + used, size - used, "%s%s", used ? "," : "", STEP_NAMES[i]);
  }
  if (!out[0]) snprintf(out, size, "none");
}

void printCensus(const char* title, const Report& r) {
  const Census& c = r.census;
  LOG_INF("PRB", "census %s ep=%u t=%u free=%u walk=%uus used=%u/%u freeblk=%u/%u bigfree=%u%s", title,
          static_cast<unsigned>(r.episode.id), static_cast<unsigned>(r.ms), static_cast<unsigned>(r.freeBytes),
          static_cast<unsigned>(r.walkUs), static_cast<unsigned>(c.usedBlocks), static_cast<unsigned>(c.usedBytes),
          static_cast<unsigned>(c.freeBlocks), static_cast<unsigned>(c.freeBytes), static_cast<unsigned>(c.largestFree),
          c.truncated ? " TRUNCATED" : "");
#define PRB_CLASS(i) static_cast<unsigned>(c.classCount[i]), static_cast<unsigned>(c.classBytes[i])
  LOG_INF("PRB", " class n/bytes <=64 %u/%u <=256 %u/%u <=1K %u/%u <1.4K %u/%u 1.4-1.8K %u/%u <=4K %u/%u >4K %u/%u",
          PRB_CLASS(0), PRB_CLASS(1), PRB_CLASS(2), PRB_CLASS(3), PRB_CLASS(4), PRB_CLASS(5), PRB_CLASS(6));
#undef PRB_CLASS
#define PRB_TOP(i) static_cast<unsigned>(c.top[i].size), static_cast<unsigned>(c.top[i].count)
  LOG_INF("PRB", " top size x n: %ux%u %ux%u %ux%u %ux%u %ux%u %ux%u uncounted=%u", PRB_TOP(0), PRB_TOP(1), PRB_TOP(2),
          PRB_TOP(3), PRB_TOP(4), PRB_TOP(5), static_cast<unsigned>(c.uncounted));
#undef PRB_TOP
  for (const Region& region : c.regions) {
    if (region.start == 0) continue;
    LOG_INF("PRB", " region 0x%x used %u/%u free %u big %u", static_cast<unsigned>(region.start),
            static_cast<unsigned>(region.usedBlocks), static_cast<unsigned>(region.usedBytes),
            static_cast<unsigned>(region.freeBytes), static_cast<unsigned>(region.largestFree));
  }
  const bool isBaseline = r.kind == Kind::BaselineBoot || r.kind == Kind::BaselineWifi;
  const Census* base = !isBaseline && buffers->hasBaseline ? &buffers->baseline : nullptr;
  for (size_t i = 0; i < LARGEST_PRINTED && c.largest[i].size != 0; i++) {
    const Block& block = c.largest[i];
    const char* state = "";
    if (base) {
      const Seen seenState = seenIn(*base, block);
      state = seenState == Seen::New ? " NEW" : seenState == Seen::InBaseline ? " base" : " ?";
    }
    LOG_INF("PRB", " big%u addr=0x%x size=%u%s", static_cast<unsigned>(i), static_cast<unsigned>(block.address),
            static_cast<unsigned>(block.size), state);
  }
  if (base) {
#define PRB_DELTA(i)                                                         \
  static_cast<int>(c.classCount[i]) - static_cast<int>(base->classCount[i]), \
      static_cast<int>(c.classBytes[i]) - static_cast<int>(base->classBytes[i])
    LOG_INF("PRB", " vs baseline <=64 %d/%d <=256 %d/%d <=1K %d/%d <1.4K %d/%d 1.4-1.8K %d/%d <=4K %d/%d >4K %d/%d",
            PRB_DELTA(0), PRB_DELTA(1), PRB_DELTA(2), PRB_DELTA(3), PRB_DELTA(4), PRB_DELTA(5), PRB_DELTA(6));
#undef PRB_DELTA
  }
  if (isBaseline) {
    buffers->baseline = c;
    buffers->hasBaseline = true;
  }
}

void printAllocs() {
  static uint32_t printed = 0;
  // Bounded, so that a task that keeps allocating cannot hold the main loop here.
  for (size_t n = 0; n < ALLOCS; n++) {
    Alloc a{};
    portENTER_CRITICAL(&allocLock);
    const uint32_t newest = allocSeq;
    const uint32_t lost = newest - printed > ALLOCS ? newest - printed - ALLOCS : 0;
    printed += lost;
    if (printed < newest) a = allocs[printed++ % ALLOCS];
    portEXIT_CRITICAL(&allocLock);
    if (lost) LOG_INF("PRB", "alloc records lost: %u", static_cast<unsigned>(lost));
    if (a.seq == 0) return;
    LOG_INF("PRB", "alloc #%u t=%u size=%u caps=0x%x addr=0x%x task=%s bt 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x",
            static_cast<unsigned>(a.seq), static_cast<unsigned>(a.ms), static_cast<unsigned>(a.size),
            static_cast<unsigned>(a.caps), static_cast<unsigned>(a.address), a.task, a.pc[0], a.pc[1], a.pc[2], a.pc[3],
            a.pc[4], a.pc[5], a.pc[6], a.pc[7]);
  }
}

// Which of the alloc records fall in an episode, or up to 2 s before it.
void printEpisodeAllocs(const EpisodeTracker::Episode& e) {
  uint32_t first = 0;
  uint32_t last = 0;
  uint32_t bytes = 0;
  portENTER_CRITICAL(&allocLock);
  for (const Alloc& a : allocs) {
    if (a.seq == 0 || a.ms + 2000 < e.startMs || a.ms > e.endMs) continue;
    if (first == 0 || a.seq < first) first = a.seq;
    if (a.seq > last) last = a.seq;
    bytes += a.size;
  }
  portEXIT_CRITICAL(&allocLock);
  LOG_INF("PRB", "ep %u allocs of %u+ bytes: #%u..#%u, %u bytes (0 = none recorded)", static_cast<unsigned>(e.id),
          static_cast<unsigned>(ALLOC_MIN), static_cast<unsigned>(first), static_cast<unsigned>(last),
          static_cast<unsigned>(bytes));
}

void printReport(const Report& r) {
  char steps[96];
  maskNames(r.mask, steps, sizeof(steps));
  const auto& e = r.episode;
  switch (r.kind) {
    case Kind::Start:
      LOG_INF("PRB", "ep %u start t=%u free=%u steps=%s", static_cast<unsigned>(e.id), static_cast<unsigned>(r.ms),
              static_cast<unsigned>(r.freeBytes), steps);
      break;
    case Kind::End:
      // The low is one sample; the largest block is not read at that moment, only at the end.
      LOG_INF("PRB", "ep %u end t=%u ms=%u low=%u at=+%u walks=%u gap=%ums read-at-end free=%u big=%u seen=%s",
              static_cast<unsigned>(e.id), static_cast<unsigned>(r.ms), static_cast<unsigned>(e.endMs - e.startMs),
              static_cast<unsigned>(e.lowest), static_cast<unsigned>(e.lowestMs - e.startMs),
              static_cast<unsigned>(e.walks), static_cast<unsigned>(r.maxGapMs), static_cast<unsigned>(r.freeBytes),
              static_cast<unsigned>(r.largest), steps);
      printEpisodeAllocs(e);
      break;
    case Kind::First:
      printCensus("first", r);
      break;
    case Kind::Deeper:
      printCensus("deeper", r);
      break;
    case Kind::BaselineBoot:
      printCensus("baseline-radio-off", r);
      break;
    case Kind::BaselineWifi:
      printCensus("baseline-wifi", r);
      break;
  }
}

void printFailure(const char* which, const Failure& f) {
  LOG_ERR("PRB", "alloc failed (%s) t=%u size=%u caps=0x%x free=%u in %s", which, static_cast<unsigned>(f.ms),
          static_cast<unsigned>(f.size), static_cast<unsigned>(f.caps), static_cast<unsigned>(f.freeBytes),
          f.function ? f.function : "?");
  LOG_ERR("PRB", " backtrace 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x", f.pc[0], f.pc[1], f.pc[2], f.pc[3], f.pc[4],
          f.pc[5], f.pc[6], f.pc[7]);
}

}  // namespace

// For the wrappers below, which live outside the namespace.
inline __attribute__((always_inline)) void recordFromWrap(const void* ptr, const size_t size, const uint32_t caps) {
  recordAlloc(ptr, size, caps);
}

void enter(const Step step, const bool log) {
  const auto i = static_cast<size_t>(step);
  active[i]++;
  seen.fetch_or(1u << i);
  if (log) addMark(STEP_NAMES[i], '+');
}

void leave(const Step step, const bool log) {
  const auto i = static_cast<size_t>(step);
  // The mark is taken while the step still counts as active.
  if (log) addMark(STEP_NAMES[i], '-');
  active[i]--;
}

void set(const Step step) {
  const auto i = static_cast<size_t>(step);
  seen.fetch_or(1u << i);
  if (active[i].exchange(1) == 0) addMark(STEP_NAMES[i], '+');
}

void clear(const Step step) {
  const auto i = static_cast<size_t>(step);
  if (active[i].load() == 0) return;
  addMark(STEP_NAMES[i], '-');
  active[i].store(0);
}

void note(const char* what) { addMark(what, ' '); }

namespace {

// The Wi-Fi driver's malloc, wrapped to count. The wrapper only counts: it runs inside the driver.
void* (*wifiMalloc)(size_t) = nullptr;
portMUX_TYPE wifiLock = portMUX_INITIALIZER_UNLOCKED;
WifiTally wifiTally;
uint32_t mallocLimit = 1536;  // what setup() set for the fix

void* IRAM_ATTR countedWifiMalloc(const size_t size) {
  void* const p = wifiMalloc(size);
  const bool external = p != nullptr && esp_ptr_external_ram(p);
  portENTER_CRITICAL_SAFE(&wifiLock);
  tallyWifi(wifiTally, size, external, p == nullptr && size > 0);
  portEXIT_CRITICAL_SAFE(&wifiLock);
  return p;
}

void countWifiMalloc() {
  if (wifiMalloc) return;
  wifiMalloc = g_wifi_osi_funcs._wifi_malloc;
  g_wifi_osi_funcs._wifi_malloc = countedWifiMalloc;
}

}  // namespace

void logWifi() {
  static WifiTally copy;  // main loop only
  portENTER_CRITICAL(&wifiLock);
  copy = wifiTally;
  portEXIT_CRITICAL(&wifiLock);
  wifi_ps_type_t ps = WIFI_PS_NONE;
  const int sleep = esp_wifi_get_ps(&ps) == ESP_OK ? static_cast<int>(ps) : -1;
  LOG_INF("PRB", "wifimalloc limit=%u link=%d ps=%d calls=%u ext=%u failed=%u small=%u/%u other=%u/%u",
          static_cast<unsigned>(mallocLimit), WiFi.status() == WL_CONNECTED ? 1 : 0, sleep,
          static_cast<unsigned>(copy.calls), static_cast<unsigned>(copy.external), static_cast<unsigned>(copy.failed),
          static_cast<unsigned>(copy.small), static_cast<unsigned>(copy.smallExternal),
          static_cast<unsigned>(copy.other), static_cast<unsigned>(copy.otherExternal));
  // size:calls/external, six to a line.
  char line[160];
  size_t used = 0;
  size_t inLine = 0;
  for (size_t i = 0; i < WIFI_SIZES && copy.sizes[i].size != 0; i++) {
    const WifiSize& s = copy.sizes[i];
    used += snprintf(line + used, sizeof(line) - used, " %u:%u/%u", static_cast<unsigned>(s.size),
                     static_cast<unsigned>(s.calls), static_cast<unsigned>(s.external));
    if (++inLine == 6 || i + 1 == WIFI_SIZES || copy.sizes[i + 1].size == 0) {
      LOG_INF("PRB", "wifisizes%s", line);
      used = 0;
      inLine = 0;
    }
  }
}

bool setMallocLimit(const uint32_t bytes) {
  if (bytes != 1536 && bytes != 4096) return false;
  if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0) return false;
  logWifi();
  heap_caps_malloc_extmem_enable(bytes);
  portENTER_CRITICAL(&wifiLock);
  wifiTally = WifiTally{};
  portEXIT_CRITICAL(&wifiLock);
  mallocLimit = bytes;
  LOG_INF("PRB", "malloc limit now %u", static_cast<unsigned>(bytes));
  return true;
}

void begin() {
  if (task) return;
  countWifiMalloc();
  buffers = static_cast<Buffers*>(heap_caps_calloc(1, sizeof(Buffers), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!buffers) {
    LOG_ERR("PRB", "OOM: probe buffers (%u bytes PSRAM)", static_cast<unsigned>(sizeof(Buffers)));
    return;
  }
  heap_caps_register_failed_alloc_callback(onAllocFailed);
  allocsOn = true;
  heap_caps_monitor_local_minimum_free_size_start();
  WiFi.onEvent(onWifi);
  task = xTaskCreateStaticPinnedToCore(sampler, "memprobe", STACK_BYTES, nullptr, PRIORITY, taskStack, &taskBuffer, 1);
  LOG_INF("PRB", "memory probe on: low mark %u, every %u ms, %u bytes internal, buffers %u bytes PSRAM",
          static_cast<unsigned>(CROSSPOINT_MEMPROBE_LOW), static_cast<unsigned>(PERIOD_MS),
          static_cast<unsigned>(sizeof(taskStack) + sizeof(taskBuffer) + sizeof(allocs)),
          static_cast<unsigned>(sizeof(Buffers)));
}

void poll() {
  static uint32_t failuresPrinted = 0;
  Failure first;
  Failure last;
  portENTER_CRITICAL(&failLock);
  const uint32_t count = failures;
  first = firstFailure;
  last = lastFailure;
  portEXIT_CRITICAL(&failLock);
  if (count != failuresPrinted) {
    if (failuresPrinted == 0) printFailure("first", first);
    if (count > 1) printFailure("latest", last);
    LOG_ERR("PRB", "failed allocations so far: %u", static_cast<unsigned>(count));
    failuresPrinted = count;
  }

  for (size_t n = 0; n < MARKS; n++) {
    Mark mark;
    portENTER_CRITICAL(&markLock);
    const bool have = markCount > 0;
    if (have) {
      mark = buffers->marks[markHead];
      markHead = (markHead + 1) % MARKS;
      markCount--;
    }
    portEXIT_CRITICAL(&markLock);
    if (!have) break;
    char steps[96];
    maskNames(mark.mask, steps, sizeof(steps));
    LOG_INF("PRB", "mark t=%u %s%c free=%u low=%u big=%u steps=%s", static_cast<unsigned>(mark.ms), mark.what,
            mark.sign, static_cast<unsigned>(mark.freeBytes), static_cast<unsigned>(mark.low),
            static_cast<unsigned>(mark.largest), steps);
  }

  // Before the reports, so an episode's records are above its end line.
  printAllocs();

  uint32_t head = reportHead.load();
  while (head != reportTail.load()) {
    printReport(buffers->reports[head % REPORTS]);
    reportHead.store(++head);
  }
}

void closeWindow() {
  if (!task) return;
  // The sum of each region's own low since the last window: never misses a dip, may overstate it.
  regionLow = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
  // Puts the since-boot low back for the [MEM] line.
  heap_caps_monitor_local_minimum_free_size_stop();
}

void readInternal(size_t& freeBytes, size_t& largestBlock) {
  multi_heap_info_t info;
  heap_caps_get_info(&info, MALLOC_CAP_INTERNAL);
  freeBytes = info.total_free_bytes;
  largestBlock = info.largest_free_block;
}

void logWindow() {
  if (!task) return;
  const uint32_t low = windowLow.exchange(UINT32_MAX);
  portENTER_CRITICAL(&markLock);
  const uint32_t dropped = marksDropped;
  portEXIT_CRITICAL(&markLock);
  size_t freeBytes = 0;
  size_t largest = 0;
  readInternal(freeBytes, largest);
  LOG_INF("MEM",
          "Window low: %u bytes, region-min %u, read-at-print free %u big %u, sampler max gap %u ms, stack unused %u, "
          "dropped %u/%u",
          static_cast<unsigned>(low == UINT32_MAX ? 0 : low), static_cast<unsigned>(regionLow),
          static_cast<unsigned>(freeBytes), static_cast<unsigned>(largest),
          static_cast<unsigned>(windowGapMs.exchange(0)), static_cast<unsigned>(uxTaskGetStackHighWaterMark(task)),
          static_cast<unsigned>(dropped), static_cast<unsigned>(reportsDropped.load()));
  logWifi();
  heap_caps_monitor_local_minimum_free_size_start();
}

}  // namespace memprobe

// Internal allocations of 4 KB and up, whoever asks. In IRAM like the functions they stand in for.
extern "C" {
void* __real_heap_caps_malloc(size_t size, uint32_t caps);
void* __real_heap_caps_calloc(size_t n, size_t size, uint32_t caps);
void* __real_heap_caps_realloc(void* ptr, size_t size, uint32_t caps);
void* __real_heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps);
void* __real_heap_caps_aligned_calloc(size_t alignment, size_t n, size_t size, uint32_t caps);
void* __real_heap_caps_malloc_default(size_t size);
void* __real_heap_caps_realloc_default(void* ptr, size_t size);

void* IRAM_ATTR __wrap_heap_caps_malloc(size_t size, uint32_t caps) {
  void* ptr = __real_heap_caps_malloc(size, caps);
  memprobe::recordFromWrap(ptr, size, caps);
  return ptr;
}
void* IRAM_ATTR __wrap_heap_caps_calloc(size_t n, size_t size, uint32_t caps) {
  void* ptr = __real_heap_caps_calloc(n, size, caps);
  memprobe::recordFromWrap(ptr, n * size, caps);
  return ptr;
}
void* IRAM_ATTR __wrap_heap_caps_realloc(void* old, size_t size, uint32_t caps) {
  void* ptr = __real_heap_caps_realloc(old, size, caps);
  memprobe::recordFromWrap(ptr, size, caps);
  return ptr;
}
void* IRAM_ATTR __wrap_heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps) {
  void* ptr = __real_heap_caps_aligned_alloc(alignment, size, caps);
  memprobe::recordFromWrap(ptr, size, caps);
  return ptr;
}
void* IRAM_ATTR __wrap_heap_caps_aligned_calloc(size_t alignment, size_t n, size_t size, uint32_t caps) {
  void* ptr = __real_heap_caps_aligned_calloc(alignment, n, size, caps);
  memprobe::recordFromWrap(ptr, n * size, caps);
  return ptr;
}
// malloc, calloc, new and FreeRTOS objects come through these.
void* IRAM_ATTR __wrap_heap_caps_malloc_default(size_t size) {
  void* ptr = __real_heap_caps_malloc_default(size);
  memprobe::recordFromWrap(ptr, size, MALLOC_CAP_DEFAULT);
  return ptr;
}
void* IRAM_ATTR __wrap_heap_caps_realloc_default(void* old, size_t size) {
  void* ptr = __real_heap_caps_realloc_default(old, size);
  memprobe::recordFromWrap(ptr, size, MALLOC_CAP_DEFAULT);
  return ptr;
}
}

// The handshake lives in the SDK; the linker routes it through here (see env x4pro-memprobe).
extern "C" {
int __real_wolfSSL_connect(void* ssl);
void __real_wolfSSL_free(void* ssl);
int wolfSSL_get_error(void* ssl, int ret);

int __wrap_wolfSSL_connect(void* ssl) {
  memprobe::set(memprobe::Step::Tls);
  const int ret = __real_wolfSSL_connect(ssl);
  constexpr int SUCCESS = 1;
  constexpr int WANT_READ = 2;
  constexpr int WANT_WRITE = 3;
  if (ret == SUCCESS) {
    memprobe::clear(memprobe::Step::Tls);
  } else {
    const int error = wolfSSL_get_error(ssl, ret);
    if (error != WANT_READ && error != WANT_WRITE) memprobe::clear(memprobe::Step::Tls);
  }
  return ret;
}

// A handshake given up on (timeout, abort) ends here.
void __wrap_wolfSSL_free(void* ssl) {
  memprobe::clear(memprobe::Step::Tls);
  __real_wolfSSL_free(ssl);
}
}

#endif
