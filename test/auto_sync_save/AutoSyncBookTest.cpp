#include <Arduino.h>
#include <Epub.h>
#include <HalMemory.h>
#include <KOReaderDocumentId.h>
#include <KOReaderSyncClient.h>
#include <ProgressMapper.h>
#include <WiFi.h>
#include <gtest/gtest.h>

#include <string>

#include "network/WifiService.h"
#include "sync/AutoSync.h"
#include "sync/SyncEngine.h"
#include "sync/SyncRequest.h"

// New content at the path of an earlier book: another book, or a new copy of the same one. The server
// keeps places by file name, so it goes on answering for that name: the reader asks.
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

  // The new file is opened: it has no saved place, and nobody has turned a page yet.
  static void openNewContent() {
    fakeCard::content = "new content";
    reopen();
  }
  static void reopen() {
    placesync::Place unsent;
    EXPECT_FALSE(autosync::bookOpened(BOOK, false, unsent));
    autosync::pageShown(BOOK, at(0.0f), 0, 50, false, false);
  }

  // The server's 60% is offered, not followed, and nothing has been sent.
  static autosync::ServerPlace expectAsked() {
    setOnline(true);
    run();
    autosync::ServerPlace incoming;
    EXPECT_TRUE(autosync::takeServerPlace(BOOK, incoming));
    EXPECT_TRUE(incoming.ask);
    EXPECT_FLOAT_EQ(incoming.remote.place.pct, 0.6f);
    EXPECT_EQ(fakeServer::sends, 0u);
    return incoming;
  }

  static void expectQuiet() {
    setOnline(true);
    run();
    autosync::ServerPlace incoming;
    EXPECT_FALSE(autosync::takeServerPlace(BOOK, incoming));
    EXPECT_EQ(fakeServer::sends, 0u);
  }
};

// The review's case: read to 60%, the same book re-exported, opened, one page turned.
TEST_F(AutoSyncBook, ANewCopyIsOfferedTheServersPlaceAndOverwritesNothingBeforeTheAnswer) {
  autosync::bookClosed(BOOK);
  openNewContent();
  expectAsked();
  turnTo(0.01f);
  run();
  EXPECT_EQ(fakeServer::sends, 0u);
  EXPECT_EQ(fakeServer::xpath, "earlier");
}

TEST_F(AutoSyncBook, AnotherBooksUnsentPlaceIsNotSentAndNothingMovesByItself) {
  turnTo(0.7f);
  autosync::bookClosed(BOOK);
  openNewContent();
  expectAsked();
}

TEST_F(AutoSyncBook, AnUnansweredQuestionIsAskedAgain) {
  autosync::bookClosed(BOOK);
  openNewContent();
  expectAsked();
  // Closed without an answer and without a turn.
  autosync::bookClosed(BOOK);
  expectQuiet();
  setOnline(false);
  reopen();
  expectAsked();
  // Read on while unanswered, then closed: the closed book is not sent either.
  turnTo(0.1f);
  autosync::bookClosed(BOOK);
  expectQuiet();
  setOnline(false);
  placesync::Place unsent;
  autosync::bookOpened(BOOK, true, unsent);
  autosync::pageShown(BOOK, at(0.1f), 1, 50, false, true);
  expectAsked();
}

TEST_F(AutoSyncBook, NothingIsSentAtSleepWhileUnanswered) {
  autosync::bookClosed(BOOK);
  openNewContent();
  turnTo(0.6f);
  const placesync::Remote remote{"earlier", at(0.6f)};
  EXPECT_FALSE(autosync::sleepMayUpload(BOOK, "the file name", at(0.6f), &remote, 100000));
}

TEST_F(AutoSyncBook, AfterStayingTheNewPlaceWins) {
  autosync::bookClosed(BOOK);
  openNewContent();
  autosync::dismissed(expectAsked());
  turnTo(0.1f);
  run();
  EXPECT_EQ(fakeServer::sends, 1u);
  EXPECT_EQ(fakeServer::xpath, "mine");
}

TEST_F(AutoSyncBook, AfterStayingWithoutATurnItIsNeitherMovedNorAskedAgain) {
  autosync::bookClosed(BOOK);
  openNewContent();
  autosync::dismissed(expectAsked());
  autosync::bookClosed(BOOK);
  reopen();
  expectQuiet();
}

TEST_F(AutoSyncBook, AfterGoingThereNothingIsAskedOrSent) {
  autosync::bookClosed(BOOK);
  openNewContent();
  autosync::followed(expectAsked());
  expectQuiet();
}

TEST_F(AutoSyncBook, WithNoPlaceOnTheServerThereIsNoQuestion) {
  autosync::bookClosed(BOOK);
  fakeServer::xpath.clear();
  openNewContent();
  expectQuiet();
  turnTo(0.1f);
  run();
  EXPECT_EQ(fakeServer::sends, 1u);
}

TEST_F(AutoSyncBook, AClosedBookThatWasReplacedSendsNothing) {
  turnTo(0.7f);
  autosync::bookClosed(BOOK);
  fakeCard::content = "new content";
  expectQuiet();
}

TEST_F(AutoSyncBook, ABookReplacedWhileItsPlaceIsBeingMappedSendsNothing) {
  turnTo(0.7f);
  autosync::bookClosed(BOOK);
  ProgressMapper::duringMapping = [] { fakeCard::content = "new content"; };
  expectQuiet();
  ProgressMapper::duringMapping = nullptr;
}

TEST_F(AutoSyncBook, AnUnreadableFileKeepsTheUnsentPlace) {
  turnTo(0.7f);
  autosync::bookClosed(BOOK);
  fakeCard::content.clear();
  expectQuiet();
  fakeCard::content = "first book";
  placesync::Place unsent;
  EXPECT_TRUE(autosync::bookOpened(BOOK, false, unsent));
  EXPECT_EQ(unsent.offset, at(0.7f).offset);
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
