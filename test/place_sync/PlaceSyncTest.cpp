#include <gtest/gtest.h>

#include <map>

#include "PlaceSync.h"

using namespace placesync;

namespace {

constexpr size_t BOOK = 500000;
constexpr uint32_t CHAPTER = 25000;  // characters in each of 20 spine items
constexpr uint32_t PAGE = 900;

Place at(const uint32_t position) {
  Place place;
  place.spine = static_cast<uint16_t>(position / CHAPTER);
  place.offset = position % CHAPTER;
  place.hasOffset = true;
  place.pct = static_cast<float>(position) / BOOK;
  return place;
}
uint32_t positionOf(const Place& place) { return place.spine * CHAPTER + place.offset; }
std::string xpathOf(const Place& place) { return std::to_string(positionOf(place)); }
Remote remoteAt(const uint32_t position) { return Remote{xpathOf(at(position)), at(position)}; }

struct Server {
  std::map<std::string, Remote> places;
  int sends = 0;
  Reply trouble = Reply::Ok;
  bool loseAnswer = false;  // takes the upload, then the reader never hears of it
  bool dropUpload = false;  // the upload never gets there
  void set(const uint32_t position) { places["doc"] = remoteAt(position); }
  uint32_t position() { return positionOf(places.at("doc").place); }
};

// One reader with one book, driven the way AutoSync drives the unit.
struct Device : Io {
  Server& server;
  Store store;
  OpenBook book;
  Outcome offer;
  bool userTurned = false;
  bool stopping = false;
  uint32_t page = 0;
  uint32_t now = 1000;

  explicit Device(Server& server) : server(server) {}

  Entry& entry() { return *store.use("/b.epub", "me"); }
  void show(const bool userMoved, const bool hadPlace) {
    shown(entry(), at(page), static_cast<uint16_t>(page / PAGE), 100, userMoved, hadPlace);
    book.shown = true;
    if (userMoved) book.movedAt = now;
  }
  void open(const uint32_t saved, const bool hadPlace = true) {
    book = OpenBook{};
    book.path = "/b.epub";
    book.fetchDue = true;
    userTurned = false;
    page = saved;
    entry().held = false;
    show(false, hadPlace);
  }
  void turnTo(const uint32_t position) {
    page = position;
    userTurned = true;
    show(true, true);
  }
  void close() { book = OpenBook{}; }
  // Opened after the saved position was lost, the way the reader does it.
  void openWithoutSavedPlace() {
    const bool unsent = openedBlank(entry());
    open(unsent ? positionOf(entry().current) : 0, unsent);
  }
  // The automatic page turn: the reader's place, but not a move.
  void autoTurnTo(const uint32_t position) {
    page = position;
    show(false, true);
  }
  void pause() { now += PAUSE_MS; }
  // Follows the way the reader does: straight away, unless the user has turned a page.
  void goThere() {
    // The reader lands on the page holding the place.
    page = positionOf(offer.remote.place) / PAGE * PAGE;
    followed(entry(), offer.remote);
    book.offering = false;
    show(false, true);
  }
  void stay() {
    dismissed(entry(), offer.remote);
    book.offering = false;
  }
  // Returns the kind of the sync that ran; Unchanged when none was due.
  Outcome::Kind run() {
    const std::string path = nextDue(store, "me", book, now);
    if (path.empty()) return Outcome::Kind::Unchanged;
    const Entry snapshot = *store.find(path);
    const bool isOpen = path == book.path;
    Outcome out = sync(snapshot, isOpen, *this);
    apply(*store.find(path), snapshot, out);
    if (isOpen && out.kind != Outcome::Kind::Retry) book.fetchDue = false;
    if (out.kind == Outcome::Kind::Follow || out.kind == Outcome::Kind::Ask) {
      offer = out;
      book.offering = true;
      if (out.kind == Outcome::Kind::Follow && !userTurned) {
        goThere();
      }
    }
    return out.kind;
  }
  void restart() {
    const std::string saved = store.encode();
    store = Store{};
    ASSERT_TRUE(store.decode(saved));
    book = OpenBook{};
  }

  Reply open(const Entry&, std::string& document, Tolerance& tolerance) override {
    document = "doc";
    tolerance = toleranceFor(BOOK);
    return Reply::Ok;
  }
  Reply fetch(const std::string& document, Remote& remote) override {
    if (server.trouble != Reply::Ok) return server.trouble;
    const auto it = server.places.find(document);
    if (it == server.places.end()) return Reply::None;
    remote = it->second;
    return Reply::Ok;
  }
  Reply send(const Entry& entry, Remote& sent) override {
    sending(this->entry(), "doc", xpathOf(entry.current), entry.current);
    if (server.dropUpload) return Reply::Retry;
    sent = Remote{xpathOf(entry.current), entry.current};
    server.places["doc"] = sent;
    server.sends++;
    return server.loseAnswer ? Reply::Retry : Reply::Ok;
  }
  void confirmed(const Remote& remote) override { confirmSent(entry(), remote); }
  bool cancelled() override { return stopping; }
};

// A first sync that agrees, so that there is a record.
void settle(Device& device, const uint32_t position) {
  device.server.set(position);
  device.open(position);
  device.run();
  ASSERT_TRUE(device.entry().synced);
}

}  // namespace

TEST(PlaceSync, OnlyServerMovedIsFollowed) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.set(60000);
  device.open(9000);
  EXPECT_EQ(device.run(), Outcome::Kind::Follow);
  EXPECT_EQ(device.page, 60000u / PAGE * PAGE);
  EXPECT_EQ(server.sends, 0);
}

TEST(PlaceSync, OnlyReaderMovedIsSentAfterAPause) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.turnTo(9900);
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
  EXPECT_EQ(server.sends, 0);
  device.pause();
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 9900u);
  EXPECT_FALSE(device.entry().moved);
}

TEST(PlaceSync, ReadingBackwardsIsSent) {
  Server server;
  Device device(server);
  settle(device, 90000);
  device.turnTo(89100);
  device.pause();
  device.run();
  EXPECT_EQ(server.position(), 89100u);
}

TEST(PlaceSync, ClosingSendsWithoutWaiting) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.turnTo(12000);
  device.close();
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 12000u);
}

TEST(PlaceSync, NeitherMovedDoesNothing) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.open(9000);
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
  EXPECT_EQ(server.sends, 0);
}

TEST(PlaceSync, TurningBackToTheSamePageIsNotAMove) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.turnTo(9900);
  device.turnTo(9000);
  device.pause();
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
  EXPECT_EQ(server.sends, 0);
  EXPECT_FALSE(device.entry().moved);
}

TEST(PlaceSync, BothMovedAsksOnce) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.set(60000);
  device.open(9000);
  device.turnTo(9900);
  device.pause();
  EXPECT_EQ(device.run(), Outcome::Kind::Ask);
  EXPECT_EQ(device.page, 9900u);
  device.pause();
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);  // no second question
  EXPECT_EQ(server.sends, 0);
  device.stay();
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 9900u);
}

TEST(PlaceSync, AcceptingTheOfferSendsNothingBack) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.set(60000);
  device.open(9000);
  device.turnTo(9900);
  device.pause();
  device.run();
  device.goThere();
  device.pause();
  device.run();
  device.close();
  device.run();
  EXPECT_EQ(server.sends, 0);
}

TEST(PlaceSync, NeverMovesAfterAPageTurn) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.set(60000);
  device.open(9000);
  device.turnTo(9900);
  device.run();  // the fetch on open finishes late
  EXPECT_EQ(device.page, 9900u);
  EXPECT_TRUE(device.book.offering);
}

TEST(PlaceSync, FollowingAParagraphPlaceDoesNotPingPong) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.set(60350);  // a paragraph start in the middle of a page
  device.open(9000);
  device.run();
  for (int i = 0; i < 3; i++) {
    device.close();
    device.run();
    device.open(device.page);
    EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
  }
  EXPECT_EQ(server.sends, 0);
  EXPECT_EQ(server.position(), 60350u);
}

TEST(PlaceSync, ServerAnsweringWithOurParagraphStartIsNotAMove) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.set(7600);  // the start of the paragraph holding 9000
  device.open(9000);
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
  EXPECT_EQ(device.page, 9000u);
}

TEST(PlaceSync, SmallServerStepsAddUpToAMove) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.set(9300);
  device.open(9000);
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
  server.set(9600);
  device.open(9000);
  EXPECT_EQ(device.run(), Outcome::Kind::Follow);
}

TEST(PlaceSync, ReflowedPageIsNotAMove) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.open(8700);  // another font: the page now starts earlier
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
  EXPECT_EQ(server.sends, 0);
}

TEST(PlaceSync, ReadingElsewhereOnThisReaderCounts) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.open(30000);  // read with sync off, or by an older build
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 30000u);
}

TEST(PlaceSync, FirstSyncWithDifferentPlacesAsks) {
  Server server;
  server.set(60000);
  Device device(server);
  device.open(9000);
  EXPECT_EQ(device.run(), Outcome::Kind::Ask);
  EXPECT_EQ(device.page, 9000u);
  EXPECT_EQ(server.sends, 0);
}

TEST(PlaceSync, FirstSyncOfAnUnreadBookFollows) {
  Server server;
  server.set(60000);
  Device device(server);
  device.open(0, false);
  EXPECT_EQ(device.run(), Outcome::Kind::Follow);
  EXPECT_EQ(device.page, 60000u / PAGE * PAGE);
}

TEST(PlaceSync, FirstSyncWithAnEmptyServer) {
  Server server;
  Device unread(server);
  unread.open(0, false);
  EXPECT_EQ(unread.run(), Outcome::Kind::Unchanged);
  EXPECT_EQ(server.sends, 0);
  Device read(server);
  read.open(9000);
  EXPECT_EQ(read.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 9000u);
}

TEST(PlaceSync, TwoDevices) {
  Server server;
  Device a(server);
  Device b(server);
  settle(a, 9000);
  b.open(9000);
  b.run();
  a.turnTo(18000);
  a.close();
  a.run();
  b.open(9000);
  EXPECT_EQ(b.run(), Outcome::Kind::Follow);
  b.turnTo(27000);
  b.close();
  b.run();
  a.open(18000);
  EXPECT_EQ(a.run(), Outcome::Kind::Follow);
  EXPECT_EQ(server.sends, 2);
}

TEST(PlaceSync, OfflinePlaceSurvivesARestartAndIsSent) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.trouble = Reply::Retry;
  device.turnTo(12000);
  device.close();
  EXPECT_EQ(device.run(), Outcome::Kind::Retry);
  device.restart();
  server.trouble = Reply::Ok;
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 12000u);
}

TEST(PlaceSync, OfflinePlaceNeverOverwritesANewerOne) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.trouble = Reply::Retry;
  device.turnTo(12000);
  device.close();
  device.run();
  server.set(60000);  // read further elsewhere meanwhile
  server.trouble = Reply::Ok;
  EXPECT_EQ(device.run(), Outcome::Kind::Held);
  EXPECT_EQ(server.position(), 60000u);
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);  // not tried again until opened
  device.open(12000);
  EXPECT_EQ(device.run(), Outcome::Kind::Ask);
}

TEST(PlaceSync, PageTurnedDuringASendStaysPending) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.turnTo(9900);
  device.pause();
  const Entry snapshot = device.entry();
  const Outcome out = sync(snapshot, true, device);
  device.turnTo(10800);
  apply(device.entry(), snapshot, out);
  EXPECT_TRUE(device.entry().moved);
  device.pause();
  device.run();
  EXPECT_EQ(server.position(), 10800u);
}

TEST(PlaceSync, RecordChangedDuringASyncDropsItsResult) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.turnTo(9900);
  const Entry snapshot = device.entry();
  const Outcome out = sync(snapshot, true, device);
  recordSync(device.entry(), at(30000), remoteAt(30000));  // a manual sync
  EXPECT_FALSE(apply(device.entry(), snapshot, out));
  EXPECT_EQ(positionOf(device.entry().local), 30000u);
}

TEST(PlaceSync, StoppingSendsNothing) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.turnTo(9900);
  device.stopping = true;
  device.pause();
  EXPECT_EQ(device.run(), Outcome::Kind::Cancelled);
  EXPECT_EQ(server.sends, 0);
  EXPECT_TRUE(device.entry().moved);
}

TEST(PlaceSync, SleepUploadNeverUndoesAFollowedOrUnseenPlace) {
  Server server;
  Device device(server);
  settle(device, 9000);
  const Tolerance tolerance = toleranceFor(BOOK);
  // Sleep has only the server's percentage and text, no offset.
  const auto server_ = [](const uint32_t position) {
    Remote remote = remoteAt(position);
    remote.place.hasOffset = false;
    return remote;
  };
  server.set(60350);
  device.open(9000);
  device.run();
  Remote remote = server_(60350);
  EXPECT_FALSE(mayUploadAtSleep(&device.entry(), at(device.page), &remote, tolerance));
  // Read on from there: ahead of an unmoved server.
  device.turnTo(62000);
  EXPECT_TRUE(mayUploadAtSleep(&device.entry(), at(62000), &remote, tolerance));
  // Backwards on purpose, too.
  device.turnTo(55000);
  EXPECT_TRUE(mayUploadAtSleep(&device.entry(), at(55000), &remote, tolerance));
  // The server moved as well: left for the question.
  remote = server_(90000);
  EXPECT_FALSE(mayUploadAtSleep(&device.entry(), at(55000), &remote, tolerance));
  // No record and a different place.
  EXPECT_FALSE(mayUploadAtSleep(nullptr, at(99000), &remote, tolerance));
  EXPECT_TRUE(mayUploadAtSleep(nullptr, at(9000), nullptr, tolerance));
}

TEST(PlaceSync, BlindToTime) {
  // Places carry no time, so a wrong clock on either side cannot change a decision. Only the
  // retry wait and reading pause use elapsed time, which may wrap.
  Gate gate;
  gate.failed(0xFFFFFF00u);
  EXPECT_FALSE(gate.allows(0x00000100u, "s"));
  EXPECT_TRUE(gate.allows(0xFFFFFF00u + BACKOFF_MS[0], "s"));
  Server server;
  Device device(server);
  device.now = 0xFFFFFF00u;
  settle(device, 9000);
  device.turnTo(9900);
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
  device.pause();
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
}

TEST(PlaceSync, BacksOffAndStopsOnAWrongSignIn) {
  Gate gate;
  uint32_t now = 1000;
  for (const uint32_t wait : BACKOFF_MS) {
    gate.failed(now);
    EXPECT_FALSE(gate.allows(now + wait - 1, "s"));
    now += wait;
    EXPECT_TRUE(gate.allows(now, "s"));
  }
  gate.refused("s");
  EXPECT_FALSE(gate.allows(now + 100000000, "s"));
  EXPECT_TRUE(gate.allows(now + 100000000, "new password"));
  gate.succeeded();
  EXPECT_TRUE(gate.allows(now, "s"));
}

TEST(PlaceSync, AnotherAccountStartsOver) {
  Server server;
  Device device(server);
  settle(device, 9000);
  Entry* other = device.store.use("/b.epub", "you");
  EXPECT_FALSE(other->synced);
  EXPECT_FALSE(other->moved);
}

TEST(PlaceSync, StoreIsBoundedAndKeepsPendingPlaces) {
  Store store;
  store.use("/pending", "me")->moved = true;
  for (size_t i = 0; i < Store::MAX_ENTRIES * 2; i++) store.use("/book" + std::to_string(i), "me");
  EXPECT_EQ(store.entries().size(), Store::MAX_ENTRIES);
  EXPECT_NE(store.find("/pending"), nullptr);
  EXPECT_EQ(store.use(std::string(Store::MAX_PATH + 1, 'x'), "me"), nullptr);
}

TEST(PlaceSync, DamagedFileIsIgnored) {
  Store store;
  Entry* entry = store.use("/b.epub", "me");
  shown(*entry, at(9000), 10, 100, true, true);
  const std::string good = store.encode();
  Store read;
  ASSERT_TRUE(read.decode(good));
  ASSERT_EQ(read.entries().size(), 1u);
  EXPECT_TRUE(read.entries()[0].moved);
  EXPECT_EQ(positionOf(read.entries()[0].current), 9000u);
  for (size_t cut = 0; cut < good.size(); cut++) {
    EXPECT_FALSE(read.decode(good.substr(0, cut)));
  }
  for (size_t i = 0; i < good.size(); i++) {
    std::string bad = good;
    bad[i] = static_cast<char>(bad[i] ^ 0x40);
    EXPECT_FALSE(read.decode(bad));
    EXPECT_TRUE(read.entries().empty());
  }
}

TEST(PlaceSync, RenamedBookKeepsItsRecord) {
  Store store;
  store.use("/a", "me")->synced = true;
  store.rename("/a", "/Read/a");
  ASSERT_NE(store.find("/Read/a"), nullptr);
  EXPECT_TRUE(store.find("/Read/a")->synced);
  EXPECT_EQ(store.find("/a"), nullptr);
}

TEST(PlaceSync, UploadWithALostRecordIsNotAskedAbout) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.loseAnswer = true;
  device.turnTo(12000);
  device.pause();
  EXPECT_EQ(device.run(), Outcome::Kind::Retry);
  device.turnTo(30000);  // read on, far past what was sent
  device.restart();      // the note survives on the card
  server.loseAnswer = false;
  device.open(30000);
  const Remote there = server.places.at("doc");
  EXPECT_TRUE(mayUploadAtSleep(&device.entry(), at(30000), &there, toleranceFor(BOOK)));
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 30000u);
}

TEST(PlaceSync, AnUploadConfirmedLateIsKeptWhenTheNextOneNeverArrives) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.loseAnswer = true;
  device.turnTo(12000);
  device.pause();
  device.run();
  server.loseAnswer = false;
  server.dropUpload = true;  // the next round sees 12000, then its own upload is lost on the way
  device.turnTo(30000);
  device.pause();
  EXPECT_EQ(device.run(), Outcome::Kind::Retry);
  server.dropUpload = false;
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 30000u);
}

TEST(PlaceSync, AFirstUploadWithALostAnswerIsNotAskedAbout) {
  Server server;
  Device device(server);
  server.loseAnswer = true;
  device.open(9000);
  EXPECT_EQ(device.run(), Outcome::Kind::Retry);
  device.turnTo(20000);
  server.loseAnswer = false;
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 20000u);
}

TEST(PlaceSync, AMoveByAnotherDeviceAfterALostAnswerStillCounts) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.loseAnswer = true;
  device.turnTo(12000);
  device.pause();
  device.run();
  server.set(60000);
  server.loseAnswer = false;
  EXPECT_EQ(device.run(), Outcome::Kind::Ask);
}

TEST(PlaceSync, FirstSyncDoesNotAskAboutTheShownPage) {
  Entry entry;
  entry.hasPlace = true;
  entry.current = at(9000);
  entry.current.end = 9000 + PAGE;
  const Tolerance tolerance = toleranceFor(BOOK);
  Remote remote = remoteAt(9000 + PAGE - 1);  // further down the page than the tolerance reaches
  EXPECT_EQ(decide(entry, &remote, tolerance), Verdict::Adopt);
  remote = remoteAt(9000 + PAGE);  // the next page
  EXPECT_EQ(decide(entry, &remote, tolerance), Verdict::Ask);
  entry.current.end = 0;  // not known
  remote = remoteAt(9000 + PAGE - 1);
  EXPECT_EQ(decide(entry, &remote, tolerance), Verdict::Ask);
  entry.current.end = UINT32_MAX;  // the chapter's last page
  EXPECT_EQ(decide(entry, &remote, tolerance), Verdict::Adopt);
}

TEST(PlaceSync, ABookThatWillNotLoadKeepsItsPendingPlace) {
  Store store;
  OpenBook open;
  store.use("/closed", "me")->moved = true;
  unreadable(store, open, "/closed", true);
  ASSERT_NE(store.find("/closed"), nullptr);
  EXPECT_TRUE(store.find("/closed")->moved);
  EXPECT_TRUE(nextDue(store, "me", open, 0).empty());  // waits until it is opened

  store.use("/open", "me")->moved = true;
  open.path = "/open";
  open.shown = true;
  open.fetchDue = true;
  unreadable(store, open, "/open", true);
  EXPECT_TRUE(store.find("/open")->moved);
  EXPECT_TRUE(nextDue(store, "me", open, PAUSE_MS).empty());

  unreadable(store, open, "/closed", false);
  EXPECT_EQ(store.find("/closed"), nullptr);
}

TEST(PlaceSync, ARenamedFolderKeepsItsBooksRecords) {
  Store store;
  store.use("/shelf/a", "me")->moved = true;
  store.use("/shelf/sub/b", "me");
  store.use("/shelfish", "me");
  EXPECT_TRUE(store.rename("/shelf", "/done"));
  ASSERT_NE(store.find("/done/a"), nullptr);
  EXPECT_TRUE(store.find("/done/a")->moved);
  EXPECT_NE(store.find("/done/sub/b"), nullptr);
  EXPECT_NE(store.find("/shelfish"), nullptr);
  EXPECT_FALSE(store.rename("/nothing", "/x"));
}

TEST(PlaceSync, OnlyInputBegunOnAPaintedPromptAnswersIt) {
  PromptGate gate;
  // Not painted: never armed.
  EXPECT_FALSE(gate.poll(0, false, true));
  EXPECT_FALSE(gate.poll(5000, false, true));
  // Painted, with a key already held: its release must not count.
  EXPECT_FALSE(gate.poll(10000, true, false));
  EXPECT_FALSE(gate.poll(10000 + PROMPT_SETTLE_MS, true, false));
  EXPECT_FALSE(gate.armed());
  // The first quiet pass arms; it cannot answer itself.
  EXPECT_FALSE(gate.poll(12000, true, true));
  EXPECT_TRUE(gate.armed());
  EXPECT_TRUE(gate.poll(12010, true, false));
  // Covered and painted again: starts over, and does not arm before it has settled.
  gate.reset();
  EXPECT_FALSE(gate.poll(20000, true, true));
  EXPECT_FALSE(gate.poll(20000 + PROMPT_SETTLE_MS - 1, true, true));
  EXPECT_FALSE(gate.armed());
  EXPECT_FALSE(gate.poll(20000 + PROMPT_SETTLE_MS, true, true));
  EXPECT_TRUE(gate.armed());
}

TEST(PlaceSync, ClearedCacheFollowsAnUnchangedServer) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.close();
  device.openWithoutSavedPlace();
  EXPECT_EQ(device.run(), Outcome::Kind::Follow);
  EXPECT_EQ(server.sends, 0);
  EXPECT_EQ(server.position(), 9000u);
  EXPECT_EQ(device.page, 9000u);
}

TEST(PlaceSync, ClearedCacheFollowsANewerServer) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.set(60000);
  device.openWithoutSavedPlace();
  EXPECT_EQ(device.run(), Outcome::Kind::Follow);
  EXPECT_EQ(server.sends, 0);
  EXPECT_EQ(server.position(), 60000u);
}

TEST(PlaceSync, ClearedCacheSendsNothingToAServerWithoutAPlace) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.places.clear();
  device.openWithoutSavedPlace();
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
  EXPECT_EQ(server.sends, 0);
}

TEST(PlaceSync, ClearedCacheKeepsAPlaceNeverSent) {
  Server server;
  Device device(server);
  settle(device, 9000);
  server.trouble = Reply::Retry;
  device.turnTo(12000);
  device.close();
  device.run();
  device.openWithoutSavedPlace();
  EXPECT_EQ(device.page, 12000u);
  server.trouble = Reply::Ok;
  EXPECT_EQ(device.run(), Outcome::Kind::Recorded);
  EXPECT_EQ(server.position(), 12000u);
}

TEST(PlaceSync, TheStartPageNeverReplacesAPlaceTheReaderCouldNotReturnTo) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.turnTo(12000);
  device.close();
  openedBlank(device.entry());
  device.open(0, false);  // the place lies outside the replaced book
  EXPECT_EQ(positionOf(device.entry().current), 12000u);
}

TEST(PlaceSync, ClearedCacheThenAPageTurnAsksInsteadOfSending) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.openWithoutSavedPlace();
  device.turnTo(900);
  EXPECT_EQ(device.run(), Outcome::Kind::Ask);
  EXPECT_EQ(server.sends, 0);
}

TEST(PlaceSync, ClearedCacheNeverUploadsTheStartPageAtSleep) {
  Server server;
  Device device(server);
  settle(device, 9000);
  device.openWithoutSavedPlace();
  const Remote there = remoteAt(9000);
  EXPECT_FALSE(mayUploadAtSleep(&device.entry(), at(0), &there, toleranceFor(BOOK)));
  EXPECT_FALSE(mayUploadAtSleep(nullptr, at(0), &there, toleranceFor(BOOK)));
}

TEST(PlaceSync, PagesTurnedAutomaticallyAreNotJumpedFromSilently) {
  Server server;
  Device device(server);
  server.set(60000);
  device.open(0, false);
  device.autoTurnTo(5000);
  EXPECT_EQ(device.run(), Outcome::Kind::Ask);
  EXPECT_EQ(server.sends, 0);
}

TEST(PlaceSync, TheShownPageIsJudgedOnceItsEndIsKnown) {
  Place page = at(9000);
  const Place further = at(9000 + PAGE - 1);
  EXPECT_EQ(checkShownPage(further, page, true), PageCheck::Wait);
  EXPECT_EQ(checkShownPage(further, page, false), PageCheck::Elsewhere);
  page.end = 9000 + PAGE;
  EXPECT_EQ(checkShownPage(further, page, true), PageCheck::OnPage);
  EXPECT_EQ(checkShownPage(at(9000 + PAGE), page, true), PageCheck::Elsewhere);
  EXPECT_EQ(checkShownPage(at(8999), page, true), PageCheck::Elsewhere);
  EXPECT_EQ(checkShownPage(at(CHAPTER + 5), page, true), PageCheck::Elsewhere);
  page.hasOffset = false;  // the page itself is not laid out yet
  EXPECT_EQ(checkShownPage(further, page, true), PageCheck::Wait);
}

TEST(PlaceSync, NewContentAtThePathAsksUntilAnswered) {
  Server server;
  Device device(server);
  replaced(device.entry(), "first");
  settle(device, 5000);
  device.close();
  EXPECT_TRUE(replaced(device.entry(), "second"));
  device.open(0, false);
  EXPECT_EQ(device.run(), Outcome::Kind::Ask);
  // The answer never came, and the reader restarted.
  device.restart();
  EXPECT_FALSE(replaced(device.entry(), "second"));
  device.open(0, false);
  EXPECT_EQ(device.run(), Outcome::Kind::Ask);
  EXPECT_EQ(server.sends, 0);
  device.stay();
  device.restart();
  device.open(0, false);
  EXPECT_EQ(device.run(), Outcome::Kind::Unchanged);
}

TEST(PlaceSync, AnUnansweredRecordIsNotTheOneEvicted) {
  Store store;
  replaced(*store.use("/asked.epub", "me"), "first");
  replaced(*store.use("/asked.epub", "me"), "second");
  for (size_t i = 0; i < Store::MAX_ENTRIES; i++) store.use("/" + std::to_string(i), "me");
  EXPECT_NE(store.find("/asked.epub"), nullptr);
}
