#include <Arduino.h>
#include <HalStorage.h>
#include <KOReaderCredentialStore.h>
#include <freertos/task.h>
#include <gtest/gtest.h>

#include <string>

#include "network/WifiService.h"
#include "sync/AutoSync.h"
#include "sync/SyncEngine.h"
#include "sync/SyncRequest.h"

// What AutoSync.cpp links against; none of it is reached while the reader is offline.
namespace wifiservice {
State state() { return State::Off; }
void Lease::hold(Reason) {}
void Lease::drop() {}
}  // namespace wifiservice
namespace syncEngine {
std::string documentId(const std::string&) { return {}; }
KOReaderProgress localProgress(const std::string&, const std::string&, Epub*, const CrossPointPosition&,
                               const SavedProgressPosition&) {
  return {};
}
}  // namespace syncEngine
std::string SyncRequest::account() { return "reader"; }

namespace {
constexpr char BOOK[] = "/book.epub";

void turnTo(const uint16_t page) {
  placesync::Place place;
  place.offset = page * 100;
  place.hasOffset = true;
  autosync::pageShown(BOOK, place, page, 50, true, true);
}

uint16_t savedPage() {
  placesync::Store store;
  if (!store.decode(fakeCard::saved)) return 0;
  const placesync::Entry* entry = store.find(BOOK);
  return entry ? entry->page : 0;
}

// Longer than a turn waits to be saved.
constexpr uint32_t SAVED_AFTER_MS = 5000;

// Main-loop passes, 100 ms apart.
void run(const uint32_t ms) {
  for (uint32_t passed = 0; passed < ms; passed += 100) {
    fakeMillis += 100;
    autosync::tick(false);
  }
}

class AutoSyncSave : public ::testing::Test {
 protected:
  void SetUp() override {
    fakeCard::openFails = fakeCard::shortWrite = fakeCard::closeFails = fakeCard::replaceFails = false;
    fakeCard::parkFails = false;
    fakeTaskFails = false;
    fakeCard::duringWrite = nullptr;
    fakeMillis += 3600000;
    autosync::tick(false);  // saves whatever an earlier test left
    placesync::Place unsent;
    autosync::bookOpened(BOOK, true, unsent);
    // The first turn since a sync saves at once; after this one, turns wait.
    turnTo(1);
    run(10000);
    fakeCard::attempts = fakeTaskCreates = 0;
    fakeCard::saved.clear();
  }
};

constexpr char RECORDS[] = "/.crosspoint/placesync.bin";
constexpr char RECORDS_BAK[] = "/.crosspoint/placesync.bin.bak";

// The records as saved after turning to `page`.
std::string recordsAt(const uint16_t page) {
  turnTo(page);
  run(SAVED_AFTER_MS);
  return fakeCard::saved;
}

// The page the reader would be sent back to for a book opened with no saved place.
uint32_t unsentOffset() {
  placesync::Place unsent;
  return autosync::bookOpened(BOOK, false, unsent) ? unsent.offset : 0;
}

TEST_F(AutoSyncSave, DamagedRecordsFallBackToTheBackup) {
  const std::string good = recordsAt(4);
  recordsAt(9);
  fakeCard::files = {{RECORDS, "damaged"}, {RECORDS_BAK, good}};
  autosync::begin();
  EXPECT_EQ(unsentOffset(), 400u);
  fakeCard::files.clear();
}

TEST_F(AutoSyncSave, AStaleBackupBesideGoodRecordsIsRemovedAtStart) {
  const std::string old = recordsAt(4);
  const std::string current = recordsAt(9);
  fakeCard::files = {{RECORDS, current}, {RECORDS_BAK, old}};
  autosync::begin();
  EXPECT_EQ(unsentOffset(), 900u);
  EXPECT_EQ(fakeCard::files.count(RECORDS_BAK), 0u);
  // An identical one may share the file's clusters: set aside, not removed.
  fakeCard::files = {{RECORDS, current}, {RECORDS_BAK, current}};
  autosync::begin();
  EXPECT_EQ(fakeCard::files.count(RECORDS_BAK), 0u);
  EXPECT_EQ(fakeCard::files.count("/.crosspoint/placesync.bin.cut0"), 1u);
  // What cannot be set aside is left alone.
  fakeCard::files = {{RECORDS, current}, {RECORDS_BAK, old}};
  fakeCard::parkFails = true;
  autosync::begin();
  EXPECT_EQ(fakeCard::files.count(RECORDS_BAK), 1u);
  fakeCard::parkFails = false;
  fakeCard::files.clear();
}

// A save whose temporary file would truncate or replace a cut rename's second name must not start.
TEST_F(AutoSyncSave, NothingIsWrittenWhileASecondNameCannotBeSetAside) {
  fakeCard::parkFails = true;
  turnTo(7);
  run(SAVED_AFTER_MS);
  EXPECT_EQ(fakeCard::attempts, 0u);
  EXPECT_EQ(savedPage(), 0);
  fakeCard::parkFails = false;
  run(5000);
  EXPECT_EQ(savedPage(), 7);
}

TEST_F(AutoSyncSave, AFailedSaveIsTriedAgainUntilItWorks) {
  for (bool* failure : {&fakeCard::openFails, &fakeCard::shortWrite, &fakeCard::closeFails, &fakeCard::replaceFails}) {
    fakeCard::attempts = 0;
    fakeCard::saved.clear();
    *failure = true;
    turnTo(7);
    run(SAVED_AFTER_MS);
    EXPECT_EQ(fakeCard::attempts, 1u);
    EXPECT_EQ(savedPage(), 0);
    *failure = false;
    run(5000);
    EXPECT_EQ(fakeCard::attempts, 2u);
    EXPECT_EQ(savedPage(), 7);
    run(60000);
    EXPECT_EQ(fakeCard::attempts, 2u);
    turnTo(8);
    run(SAVED_AFTER_MS);
    EXPECT_EQ(savedPage(), 8);
  }
}

TEST_F(AutoSyncSave, RetriesBackOffToFiveMinutesAndTurnsDoNotHurryThem) {
  fakeCard::replaceFails = true;
  turnTo(3);
  run(SAVED_AFTER_MS);
  ASSERT_EQ(fakeCard::attempts, 1u);
  unsigned attempts = 1;
  uint16_t page = 3;
  for (const uint32_t wait : {5000u, 10000u, 20000u, 40000u, 80000u, 160000u, 300000u, 300000u}) {
    SCOPED_TRACE(wait);
    run(wait - 1000);
    turnTo(++page);
    run(900);
    EXPECT_EQ(fakeCard::attempts, attempts);
    run(100);
    EXPECT_EQ(fakeCard::attempts, ++attempts);
  }
  fakeCard::replaceFails = false;
  run(300000);
  EXPECT_EQ(fakeCard::attempts, attempts + 1);
  EXPECT_EQ(savedPage(), page);
  // The wait starts short again after a success.
  fakeCard::replaceFails = true;
  turnTo(40);
  run(SAVED_AFTER_MS);
  fakeCard::replaceFails = false;
  run(5000);
  EXPECT_EQ(savedPage(), 40);
}

TEST_F(AutoSyncSave, AnUrgentChangeDoesNotSitOutALongBackoff) {
  fakeCard::replaceFails = true;
  turnTo(5);
  run(SAVED_AFTER_MS + 5000 + 10000 + 20000 + 40000 + 80000);
  ASSERT_EQ(fakeCard::attempts, 6u);  // the next wait is 160 s
  fakeCard::replaceFails = false;
  autosync::bookClosed(BOOK);
  run(5000);
  EXPECT_EQ(fakeCard::attempts, 7u);
  EXPECT_EQ(savedPage(), 5);
}

TEST_F(AutoSyncSave, ASaveThatFailsWhileAPassIsUnderWayIsNotRetriedInThatPass) {
  turnTo(6);
  fakeCard::replaceFails = true;
  // As the sync task would, after the pass has begun: the failure is stamped later than the pass.
  duringAccountCheck = [] {
    fakeMillis += 1;
    placesync::Place place;
    autosync::recordSynced(BOOK, "doc", place, {"there", place});
  };
  fakeMillis += 1000;
  autosync::tick(false);
  EXPECT_EQ(fakeCard::attempts, 1u);
}

TEST_F(AutoSyncSave, AChangeMadeDuringAFailingOrWorkingWriteIsNotLost) {
  for (const bool fails : {true, false}) {
    SCOPED_TRACE(fails);
    fakeCard::replaceFails = fails;
    fakeCard::duringWrite = [] {
      fakeCard::duringWrite = nullptr;
      turnTo(12);
    };
    turnTo(11);
    run(SAVED_AFTER_MS);
    fakeCard::replaceFails = false;
    run(10000);
    EXPECT_EQ(savedPage(), 12);
  }
}

TEST_F(AutoSyncSave, ATaskThatDoesNotStartIsNotRetriedEveryPass) {
  fakeTaskFails = true;
  turnTo(9);
  run(SAVED_AFTER_MS + 4000);
  EXPECT_EQ(fakeTaskCreates, 1u);
  fakeTaskFails = false;
  run(2000);
  EXPECT_EQ(savedPage(), 9);
}

TEST_F(AutoSyncSave, StopSavesAtOnceWithoutWaitingForTheRetry) {
  // Last in the file: stop() is final. The card also refuses its first two tries.
  fakeCard::replaceFails = true;
  turnTo(20);
  run(SAVED_AFTER_MS);
  fakeCard::replaceFails = false;
  fakeCard::replaceFailuresLeft = 2;
  autosync::stop();
  EXPECT_EQ(savedPage(), 20);
}
}  // namespace
