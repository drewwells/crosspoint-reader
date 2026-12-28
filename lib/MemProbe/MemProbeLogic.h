#pragma once

// Pure logic of the memory probe: block size classes and low-memory episodes. Host tested.
// Nothing here allocates, locks or logs: addBlock() runs inside the heap walk.

#include <cstddef>
#include <cstdint>

namespace memprobe {

constexpr size_t CLASS_COUNT = 7;
// Upper bound of each class, in heap block bytes (the block includes the allocator's overhead).
constexpr uint32_t CLASS_LIMITS[CLASS_COUNT - 1] = {64, 256, 1024, 1433, 1843, 4096};

constexpr size_t classOf(const uint32_t size) {
  size_t i = 0;
  while (i < CLASS_COUNT - 1 && size > CLASS_LIMITS[i]) i++;
  return i;
}

constexpr size_t SIZE_SLOTS = 64;
constexpr size_t PROBE_LIMIT = 8;
constexpr size_t TOP_SIZES = 6;
// Enough that the few printed can be told apart from what a calm census already had.
constexpr size_t LARGEST_BLOCKS = 32;
constexpr size_t REGIONS = 4;

struct SizeCount {
  uint32_t size;
  uint32_t count;
};

struct Block {
  uint32_t address;
  uint32_t size;
};

// One heap region (ESP-IDF keeps internal memory in several).
struct Region {
  uint32_t start;  // 0 = unused slot
  uint32_t usedBlocks;
  uint32_t usedBytes;
  uint32_t freeBytes;
  uint32_t largestFree;
};

struct Census {
  uint32_t classCount[CLASS_COUNT];
  uint32_t classBytes[CLASS_COUNT];
  uint32_t usedBlocks;
  uint32_t usedBytes;
  uint32_t freeBlocks;
  uint32_t freeBytes;
  uint32_t largestFree;
  Block largest[LARGEST_BLOCKS];  // used blocks, biggest first
  Region regions[REGIONS];
  SizeCount top[TOP_SIZES];  // exact sizes holding the most bytes, filled by finishCensus()
  uint32_t uncounted;        // used blocks that found no slot in the size table
  bool truncated;            // the walk hit its block limit
};

// Working table for exact sizes. Kept apart from Census so finished censuses stay small.
struct SizeTable {
  SizeCount slot[SIZE_SLOTS];
};

inline Region* regionFor(Census& census, const uint32_t start) {
  for (Region& r : census.regions) {
    if (r.start == 0) r.start = start;
    if (r.start == start) return &r;
  }
  return nullptr;  // more regions than slots: counted in the totals only
}

inline void addBlock(Census& census, SizeTable& table, const uint32_t regionStart, const uint32_t address,
                     const uint32_t size, const bool used) {
  Region* region = regionFor(census, regionStart);
  if (!used) {
    census.freeBlocks++;
    census.freeBytes += size;
    if (size > census.largestFree) census.largestFree = size;
    if (region) {
      region->freeBytes += size;
      if (size > region->largestFree) region->largestFree = size;
    }
    return;
  }
  census.usedBlocks++;
  census.usedBytes += size;
  if (region) {
    region->usedBlocks++;
    region->usedBytes += size;
  }
  const size_t cls = classOf(size);
  census.classCount[cls]++;
  census.classBytes[cls] += size;

  if (size > census.largest[LARGEST_BLOCKS - 1].size) {
    size_t i = LARGEST_BLOCKS - 1;
    for (; i > 0 && size > census.largest[i - 1].size; i--) census.largest[i] = census.largest[i - 1];
    census.largest[i] = {address, size};
  }

  const size_t home = (size >> 2) % SIZE_SLOTS;
  for (size_t i = 0; i < PROBE_LIMIT; i++) {
    SizeCount& s = table.slot[(home + i) % SIZE_SLOTS];
    if (s.count == 0) s.size = size;
    if (s.size == size) {
      s.count++;
      return;
    }
  }
  census.uncounted++;
}

enum class Seen : uint8_t { InBaseline, New, Unknown };

// Unknown: too small to have made the baseline's list, so it may have been there.
inline Seen seenIn(const Census& baseline, const Block& block) {
  for (const Block& b : baseline.largest) {
    if (b.address == block.address && b.size == block.size) return Seen::InBaseline;
  }
  const Block& smallest = baseline.largest[LARGEST_BLOCKS - 1];
  return smallest.size != 0 && block.size <= smallest.size ? Seen::Unknown : Seen::New;
}

// Picks the sizes that hold the most bytes. Consumes the table.
inline void finishCensus(Census& census, SizeTable& table) {
  for (size_t t = 0; t < TOP_SIZES; t++) {
    size_t best = SIZE_SLOTS;
    uint64_t bestBytes = 0;
    for (size_t i = 0; i < SIZE_SLOTS; i++) {
      const uint64_t bytes = static_cast<uint64_t>(table.slot[i].size) * table.slot[i].count;
      if (bytes > bestBytes) {
        best = i;
        bestBytes = bytes;
      }
    }
    if (best == SIZE_SLOTS) return;
    census.top[t] = table.slot[best];
    table.slot[best].count = 0;
  }
}

// One episode runs from free memory falling below `threshold` until it is back above
// `threshold + hysteresis`.
class EpisodeTracker {
 public:
  struct Config {
    uint32_t threshold = 60000;
    uint32_t hysteresis = 8000;
    uint32_t deeperStep = 12000;  // a further fall of this much earns another census
    uint32_t minWalkGapMs = 20;
    uint32_t newEpisodeGapMs = 500;
    uint32_t maxWalks = 6;
  };

  enum class Event : uint8_t { None, Started, Deeper, Ended };

  struct Episode {
    uint32_t id;
    uint32_t startMs;
    uint32_t startFree;
    uint32_t lowest;
    uint32_t lowestMs;
    uint32_t endMs;
    uint32_t walks;
  };

  EpisodeTracker() = default;
  explicit EpisodeTracker(const Config& config) : config(config) {}

  // takeCensus is set when the caller should walk the heap now.
  Event update(const uint32_t freeBytes, const uint32_t nowMs, bool& takeCensus) {
    takeCensus = false;
    if (!active_) {
      if (freeBytes >= config.threshold) return Event::None;
      active_ = true;
      current = {current.id + 1, nowMs, freeBytes, freeBytes, nowMs, 0, 0};
      // Memory that hovers at the threshold must not walk the heap over and over.
      if (!walked || nowMs - lastWalkMs >= config.newEpisodeGapMs) {
        takeCensus = true;
        noteWalk(freeBytes, nowMs);
      } else {
        censusAt = freeBytes;
      }
      return Event::Started;
    }
    if (freeBytes < current.lowest) {
      current.lowest = freeBytes;
      current.lowestMs = nowMs;
    }
    if (freeBytes > config.threshold + config.hysteresis) {
      active_ = false;
      current.endMs = nowMs;
      return Event::Ended;
    }
    if (current.walks < config.maxWalks && freeBytes + config.deeperStep <= censusAt &&
        nowMs - lastWalkMs >= config.minWalkGapMs) {
      takeCensus = true;
      noteWalk(freeBytes, nowMs);
      return Event::Deeper;
    }
    return Event::None;
  }

  bool active() const { return active_; }
  const Episode& episode() const { return current; }

 private:
  void noteWalk(const uint32_t freeBytes, const uint32_t nowMs) {
    censusAt = freeBytes;
    lastWalkMs = nowMs;
    walked = true;
    current.walks++;
  }

  Config config{};
  Episode current{};
  uint32_t censusAt = 0;
  uint32_t lastWalkMs = 0;
  bool walked = false;
  bool active_ = false;
};

// Requests seen by the Wi-Fi driver's malloc, by exact size. No allocation, no log: the caller runs it
// under a spinlock inside the allocation itself.
constexpr size_t WIFI_SIZES = 24;
constexpr uint32_t WIFI_SMALL = 512;  // up to this size only a total is kept

struct WifiSize {
  uint32_t size;  // 0 = unused slot
  uint32_t calls;
  uint32_t external;  // of those, returned from external RAM
};

struct WifiTally {
  uint32_t calls;
  uint32_t external;
  uint32_t failed;
  uint32_t small;
  uint32_t smallExternal;
  uint32_t other;  // bigger than WIFI_SMALL, no slot left
  uint32_t otherExternal;
  WifiSize sizes[WIFI_SIZES];
};

__attribute__((always_inline)) inline void tallyWifi(WifiTally& t, const uint32_t size, const bool external,
                                                     const bool failed) {
  t.calls++;
  if (external) t.external++;
  if (failed) t.failed++;
  if (size <= WIFI_SMALL) {
    t.small++;
    if (external) t.smallExternal++;
    return;
  }
  for (size_t i = 0; i < WIFI_SIZES; i++) {
    WifiSize& slot = t.sizes[i];
    if (slot.size != 0 && slot.size != size) continue;
    slot.size = size;
    slot.calls++;
    if (external) slot.external++;
    return;
  }
  t.other++;
  if (external) t.otherExternal++;
}

}  // namespace memprobe
