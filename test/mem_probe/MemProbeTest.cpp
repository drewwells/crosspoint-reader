#include <gtest/gtest.h>

#include "MemProbeLogic.h"

using memprobe::EpisodeTracker;
using Event = EpisodeTracker::Event;

TEST(MemProbeClasses, Bounds) {
  EXPECT_EQ(0u, memprobe::classOf(1));
  EXPECT_EQ(0u, memprobe::classOf(64));
  EXPECT_EQ(1u, memprobe::classOf(65));
  EXPECT_EQ(2u, memprobe::classOf(1024));
  EXPECT_EQ(3u, memprobe::classOf(1025));
  EXPECT_EQ(3u, memprobe::classOf(1433));
  EXPECT_EQ(4u, memprobe::classOf(1434));
  EXPECT_EQ(4u, memprobe::classOf(1843));
  EXPECT_EQ(5u, memprobe::classOf(4096));
  EXPECT_EQ(6u, memprobe::classOf(4097));
}

TEST(MemProbeCensus, CountsBlocksAndPicksSizes) {
  memprobe::Census census{};
  memprobe::SizeTable table{};
  uint32_t address = 0x1000;
  const auto add = [&](const uint32_t region, const uint32_t size, const bool used) {
    memprobe::addBlock(census, table, region, address += 8, size, used);
  };
  for (int i = 0; i < 40; i++) add(1, 1636, true);
  for (int i = 0; i < 100; i++) add(1, 32, true);
  add(2, 16396, true);
  add(1, 500, false);
  add(2, 9000, false);
  memprobe::finishCensus(census, table);

  EXPECT_EQ(141u, census.usedBlocks);
  EXPECT_EQ(40u * 1636 + 100u * 32 + 16396, census.usedBytes);
  EXPECT_EQ(40u, census.classCount[4]);
  EXPECT_EQ(100u, census.classCount[0]);
  EXPECT_EQ(2u, census.freeBlocks);
  EXPECT_EQ(9500u, census.freeBytes);
  EXPECT_EQ(9000u, census.largestFree);
  EXPECT_EQ(16396u, census.largest[0].size);
  EXPECT_EQ(1636u, census.largest[1].size);
  EXPECT_EQ(1636u, census.top[0].size);
  EXPECT_EQ(40u, census.top[0].count);
  EXPECT_EQ(16396u, census.top[1].size);
  EXPECT_EQ(32u, census.top[2].size);
  EXPECT_EQ(0u, census.top[3].count);
  EXPECT_EQ(0u, census.uncounted);
  EXPECT_EQ(1u, census.regions[0].start);
  EXPECT_EQ(140u, census.regions[0].usedBlocks);
  EXPECT_EQ(500u, census.regions[0].freeBytes);
  EXPECT_EQ(2u, census.regions[1].start);
  EXPECT_EQ(16396u, census.regions[1].usedBytes);
  EXPECT_EQ(9000u, census.regions[1].largestFree);
  EXPECT_EQ(0u, census.regions[2].start);
}

TEST(MemProbeCensus, BlocksComparedWithTheBaseline) {
  memprobe::Census baseline{};
  memprobe::SizeTable table{};
  for (uint32_t i = 0; i < memprobe::LARGEST_BLOCKS + 5; i++) {
    memprobe::addBlock(baseline, table, 1, 0x1000 + i, 5000 + i, true);
  }
  EXPECT_EQ(5000u + memprobe::LARGEST_BLOCKS + 4, baseline.largest[0].size);
  EXPECT_EQ(5005u, baseline.largest[memprobe::LARGEST_BLOCKS - 1].size);
  EXPECT_EQ(memprobe::Seen::InBaseline, memprobe::seenIn(baseline, baseline.largest[3]));
  EXPECT_EQ(memprobe::Seen::New, memprobe::seenIn(baseline, {0x9000, 20000}));
  EXPECT_EQ(memprobe::Seen::Unknown, memprobe::seenIn(baseline, {0x9000, 4000}));
}

TEST(MemProbeCensus, FullSizeTableIsReported) {
  memprobe::Census census{};
  memprobe::SizeTable table{};
  for (uint32_t i = 0; i < 200; i++) memprobe::addBlock(census, table, 1, i, 16 + i * 4, true);
  EXPECT_EQ(200u, census.usedBlocks);
  EXPECT_EQ(200u - memprobe::SIZE_SLOTS, census.uncounted);
}

TEST(MemProbeEpisode, OnceWithHysteresis) {
  EpisodeTracker tracker;
  bool walk = false;
  EXPECT_EQ(Event::None, tracker.update(100000, 0, walk));
  EXPECT_EQ(Event::Started, tracker.update(59000, 5, walk));
  EXPECT_TRUE(walk);
  // Back over the threshold but inside the hysteresis: still the same episode.
  EXPECT_EQ(Event::None, tracker.update(65000, 10, walk));
  EXPECT_EQ(Event::None, tracker.update(59000, 15, walk));
  EXPECT_FALSE(walk);
  EXPECT_EQ(Event::Ended, tracker.update(70000, 100, walk));
  EXPECT_EQ(1u, tracker.episode().id);
  EXPECT_EQ(59000u, tracker.episode().lowest);
  EXPECT_EQ(5u, tracker.episode().startMs);
  EXPECT_EQ(100u, tracker.episode().endMs);
}

TEST(MemProbeEpisode, DeeperFallsGetAnotherCensusUpToTheCap) {
  EpisodeTracker::Config config;
  config.maxWalks = 3;
  EpisodeTracker tracker(config);
  bool walk = false;
  EXPECT_EQ(Event::Started, tracker.update(59000, 1000, walk));
  EXPECT_EQ(Event::None, tracker.update(50000, 1100, walk));
  // Too soon after the last walk.
  EXPECT_EQ(Event::None, tracker.update(40000, 1010, walk));
  EXPECT_EQ(Event::Deeper, tracker.update(40000, 1105, walk));
  EXPECT_TRUE(walk);
  EXPECT_EQ(Event::Deeper, tracker.update(20000, 1200, walk));
  EXPECT_EQ(Event::None, tracker.update(500, 1300, walk));
  EXPECT_EQ(500u, tracker.episode().lowest);
  EXPECT_EQ(1300u, tracker.episode().lowestMs);
  EXPECT_EQ(3u, tracker.episode().walks);
}

TEST(MemProbeEpisode, HoveringDoesNotWalkAgainAtOnce) {
  EpisodeTracker tracker;
  bool walk = false;
  tracker.update(59000, 1000, walk);
  tracker.update(70000, 1010, walk);
  EXPECT_EQ(Event::Started, tracker.update(59000, 1020, walk));
  EXPECT_FALSE(walk);
  EXPECT_EQ(2u, tracker.episode().id);
  tracker.update(70000, 1030, walk);
  EXPECT_EQ(Event::Started, tracker.update(59000, 1600, walk));
  EXPECT_TRUE(walk);
}

TEST(MemProbeWifi, CountsBySizeAndWhereItLanded) {
  memprobe::WifiTally t{};
  memprobe::tallyWifi(t, 2312, false, false);
  memprobe::tallyWifi(t, 2312, true, false);
  memprobe::tallyWifi(t, 100, false, false);
  memprobe::tallyWifi(t, 1700, false, true);
  EXPECT_EQ(4u, t.calls);
  EXPECT_EQ(1u, t.external);
  EXPECT_EQ(1u, t.failed);
  EXPECT_EQ(1u, t.small);
  EXPECT_EQ(2312u, t.sizes[0].size);
  EXPECT_EQ(2u, t.sizes[0].calls);
  EXPECT_EQ(1u, t.sizes[0].external);
  EXPECT_EQ(1700u, t.sizes[1].size);
}

TEST(MemProbeWifi, SizesBeyondTheTableAreTotalled) {
  memprobe::WifiTally t{};
  for (uint32_t i = 0; i <= memprobe::WIFI_SIZES; i++) memprobe::tallyWifi(t, 1000 + i, true, false);
  EXPECT_EQ(1u, t.other);
  EXPECT_EQ(1u, t.otherExternal);
  EXPECT_EQ(memprobe::WIFI_SIZES + 1, t.calls);
}
