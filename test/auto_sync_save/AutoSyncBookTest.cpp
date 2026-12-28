#include <Arduino.h>
#include <Epub.h>
#include <HalMemory.h>
#include <KOReaderDocumentId.h>
#include <KOReaderSyncClient.h>
#include <WiFi.h>
#include <gtest/gtest.h>

#include <string>

#include "network/WifiService.h"
#include "sync/AutoSync.h"
#include "sync/SyncEngine.h"
#include "sync/SyncRequest.h"

// A different book put at the path of an earlier one. The server keeps places by file name,
// so it goes on answering for that name with the earlier book's place.
namespace {
bool online = false;
bool radioHeld = false;
}  // namespace

namespace wifiservice {
State state() { return online ? State::Connected : State::Off; }
void Lease::hold(Reason) { radioHeld = true; }
void Lease::drop() { radioHeld = false; }
}  // namespace wifiservice
namespace syncEngine {
std::string documentId(const std::string&) { return "the file name"; }
KOReaderProgress localProgress(const std::string&, const std::string&, Epub*, const CrossPointPosition&,
                               const SavedProgressPosition&) {
  return {"mine", 0.1f};
}
}  // namespace syncEngine
std::string SyncRequest::account() { return "reader"; }

namespace {
constexpr char BOOK[] = "/book.epub";

placesync::Place at(const float pct) {
  placesync::Place place;
  place.offset = static_cast<uint32_t>(pct * 100000);
  place.hasOffset = true;
  place.pct = pct;
  return place;
}

void turnTo(const float pct) { autosync::pageShown(BOOK, at(pct), 1, 50, true, true); }

// Long enough for the pause after a turn and any sync that follows.
void run() {
  for (int pass = 0; pass < 600; pass++) {
    fakeMillis += 100;
    autosync::tick(false);
  }
}

void setOnline(const bool on) {
  online = on;
  WiFi.current = on ? WL_CONNECTED : 0;
}

class AutoSyncBook : public ::testing::Test {
 protected:
  // The first book is open and synced at 60%.
  void SetUp() override {
    fakeHeap::internalFree = 99768;
    Epub::loads = true;
    fakeCard::content = "first book";
    fakeServer::xpath = "earlier";
    fakeServer::percentage = 0.6f;
    fakeServer::sends = 0;
    setOnline(false);
    placesync::Place unsent;
    autosync::bookOpened(BOOK, true, unsent);
    autosync::recordSynced(BOOK, "the file name", at(0.6f), {"earlier", at(0.6f)});
  }

  // The other book is opened: it has no saved place, and nobody has turned a page yet.
  static void openOtherBook() {
    fakeCard::content = "another book";
    placesync::Place unsent;
    EXPECT_FALSE(autosync::bookOpened(BOOK, false, unsent));
    autosync::pageShown(BOOK, at(0.0f), 0, 50, false, false);
  }

  static void expectLeftAlone() {
    setOnline(true);
    run();
    autosync::ServerPlace incoming;
    EXPECT_FALSE(autosync::takeServerPlace(BOOK, incoming));
    EXPECT_EQ(fakeServer::sends, 0u);
  }
};

TEST_F(AutoSyncBook, ADifferentBookDoesNotTakeTheEarlierOnesUnsentPlace) {
  turnTo(0.7f);
  autosync::bookClosed(BOOK);
  openOtherBook();
  expectLeftAlone();
}

TEST_F(AutoSyncBook, ADifferentBookIsNotMovedByTheServersPlaceForTheEarlierOne) {
  autosync::bookClosed(BOOK);
  openOtherBook();
  expectLeftAlone();
  // Closed without a turn and opened again: still nothing saved, still nothing to follow.
  autosync::bookClosed(BOOK);
  setOnline(false);
  openOtherBook();
  expectLeftAlone();
}

TEST_F(AutoSyncBook, ADifferentBookKeepsItsOwnPlaceOnceRead) {
  autosync::bookClosed(BOOK);
  openOtherBook();
  turnTo(0.1f);
  setOnline(true);
  run();
  EXPECT_EQ(fakeServer::sends, 1u);
  EXPECT_EQ(fakeServer::xpath, "mine");
}

TEST_F(AutoSyncBook, AClosedBookThatWasReplacedSendsNothing) {
  turnTo(0.7f);
  autosync::bookClosed(BOOK);
  fakeCard::content = "another book";
  expectLeftAlone();
}

TEST_F(AutoSyncBook, TheSameBookStillGoesBackToItsUnsentPlace) {
  turnTo(0.7f);
  autosync::bookClosed(BOOK);
  placesync::Place unsent;
  EXPECT_TRUE(autosync::bookOpened(BOOK, false, unsent));
  EXPECT_EQ(unsent.offset, at(0.7f).offset);
}

// Free internal memory as measured: calm with Wi-Fi on, and inside the 21 ms drop.
constexpr size_t CALM = 99768;
constexpr size_t IN_THE_DROP = 19228;

class AutoSyncMemory : public AutoSyncBook {};

TEST_F(AutoSyncMemory, AShortDropDelaysTheSendOnlyUntilItIsOver) {
  turnTo(0.7f);
  setOnline(true);
  fakeHeap::internalFree = IN_THE_DROP;
  fakeMillis += 100;
  autosync::tick(false);
  EXPECT_EQ(fakeServer::sends, 0u);
  fakeHeap::internalFree = CALM;
  fakeMillis += 100;
  autosync::tick(false);
  EXPECT_EQ(fakeServer::sends, 1u);
}

TEST_F(AutoSyncMemory, ALastingShortageKeepsThePlacePendingAndLetsTheRadioRest) {
  turnTo(0.7f);
  autosync::bookClosed(BOOK);
  fakeHeap::internalFree = IN_THE_DROP;
  setOnline(true);
  int held = 0;
  for (int pass = 0; pass < 6000; pass++) {  // ten minutes
    fakeMillis += 100;
    autosync::tick(false);
    if (radioHeld) held++;
  }
  EXPECT_EQ(fakeServer::sends, 0u);
  EXPECT_LT(held, 1500);
  fakeHeap::internalFree = CALM;
  fakeMillis += 1800000;
  run();
  EXPECT_EQ(fakeServer::sends, 1u);
}
}  // namespace
