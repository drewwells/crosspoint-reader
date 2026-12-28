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
  for (int i = 0; i < 40; i++) memprobe::addBlock(census, table, 1636, true);
  for (int i = 0; i < 100; i++) memprobe::addBlock(census, table, 32, true);
  memprobe::addBlock(census, table, 16396, true);
  memprobe::addBlock(census, table, 500, false);
  memprobe::addBlock(census, table, 9000, false);
  memprobe::finishCensus(census, table);

  EXPECT_EQ(141u, census.usedBlocks);
  EXPECT_EQ(40u * 1636 + 100u * 32 + 16396, census.usedBytes);
  EXPECT_EQ(40u, census.classCount[4]);
  EXPECT_EQ(100u, census.classCount[0]);
  EXPECT_EQ(2u, census.freeBlocks);
  EXPECT_EQ(9500u, census.freeBytes);
  EXPECT_EQ(9000u, census.largestFree);
  EXPECT_EQ(16396u, census.largestUsed[0]);
  EXPECT_EQ(1636u, census.largestUsed[1]);
  EXPECT_EQ(1636u, census.top[0].size);
  EXPECT_EQ(40u, census.top[0].count);
  EXPECT_EQ(16396u, census.top[1].size);
  EXPECT_EQ(32u, census.top[2].size);
  EXPECT_EQ(0u, census.top[3].count);
  EXPECT_EQ(0u, census.uncounted);
}

TEST(MemProbeCensus, FullSizeTableIsReported) {
  memprobe::Census census{};
  memprobe::SizeTable table{};
  for (uint32_t i = 0; i < 200; i++) memprobe::addBlock(census, table, 16 + i * 4, true);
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
