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
constexpr size_t LARGEST_BLOCKS = 5;

struct SizeCount {
  uint32_t size;
  uint32_t count;
};

struct Census {
  uint32_t classCount[CLASS_COUNT];
  uint32_t classBytes[CLASS_COUNT];
  uint32_t usedBlocks;
  uint32_t usedBytes;
  uint32_t freeBlocks;
  uint32_t freeBytes;
  uint32_t largestFree;
  uint32_t largestUsed[LARGEST_BLOCKS];  // descending
  SizeCount top[TOP_SIZES];              // exact sizes holding the most bytes, filled by finishCensus()
  uint32_t uncounted;                    // used blocks that found no slot in the size table
  bool truncated;                        // the walk hit its block limit
};

// Working table for exact sizes. Kept apart from Census so finished censuses stay small.
struct SizeTable {
  SizeCount slot[SIZE_SLOTS];
};

inline void addBlock(Census& census, SizeTable& table, const uint32_t size, const bool used) {
  if (!used) {
    census.freeBlocks++;
    census.freeBytes += size;
    if (size > census.largestFree) census.largestFree = size;
    return;
  }
  census.usedBlocks++;
  census.usedBytes += size;
  const size_t cls = classOf(size);
  census.classCount[cls]++;
  census.classBytes[cls] += size;

  for (size_t i = 0; i < LARGEST_BLOCKS; i++) {
    if (size <= census.largestUsed[i]) continue;
    for (size_t j = LARGEST_BLOCKS - 1; j > i; j--) census.largestUsed[j] = census.largestUsed[j - 1];
    census.largestUsed[i] = size;
    break;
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

}  // namespace memprobe
