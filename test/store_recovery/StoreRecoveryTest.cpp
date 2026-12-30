#include <ClippingStore.h>
#include <HalStorage.h>
#include <PersistableStore.h>
#include <gtest/gtest.h>
#include <util/BookCacheUtils.h>
#include <util/BookMove.h>
#include <util/BookOwner.h>
#include <util/BookmarkFile.h>
#include <util/BookmarkUtil.h>

#include <string>

namespace {
constexpr char PATH[] = "/.crosspoint/settings.json";
constexpr char BAK[] = "/.crosspoint/settings.json.bak";
constexpr char TMP[] = "/.crosspoint/settings.json.tmp";
constexpr char OLD[] = R"({"v":1})";
constexpr char NEW[] = R"({"v":2})";

class Store : public PersistableStore<Store> {
 public:
  int v = 0;  // 0 is the default a store starts with
  static const char* getFilePath() { return PATH; }
  void toJson(JsonDocument& doc) const { doc["v"] = v; }
  bool fromJson(JsonVariantConst doc) {
    v = doc["v"] | 0;
    return true;
  }
};

int load() {
  Store& store = Store::getInstance();
  store.v = 0;
  store.loadFromFile();
  return store.v;
}

bool save(const int v) {
  Store::getInstance().v = v;
  return Store::getInstance().saveToFile();
}

void reboot() {
  fakeSd::mutation = fakeSd::cutAfter = fakeSd::cutInside = 0;
  fakeSd::fileSyncFails = false;
  fakeSd::renameFails.clear();
  fakeSd::readFails.clear();
}

using fakeSd::get;
using fakeSd::has;
using fakeSd::put;

void card(std::initializer_list<std::pair<const char*, std::string>> files) {
  fakeSd::clear();
  for (const auto& [name, content] : files) put(name, content);
}

// Other writes on the card: they take over whatever was freed.
void writeOtherFiles() {
  static int n = 0;
  for (int i = 0; i < 3; i++) put("/other" + std::to_string(n++), "other");
}

class StoreRecovery : public ::testing::Test {
 protected:
  void SetUp() override {
    static const bool mounted = Storage.card.begin();
    ASSERT_TRUE(mounted);
    reboot();
    fakeSd::clear();
    // A load that worked: no earlier test leaves the store marked unreadable.
    fakeSd::put(PATH, "{}");
    load();
    reboot();
    fakeSd::clear();
  }
};

TEST_F(StoreRecovery, BackupAloneIsLoadedAndSurvivesTheNextSave) {
  card({{BAK, OLD}, {TMP, NEW}});
  EXPECT_EQ(load(), 1);
  EXPECT_EQ(get(PATH), OLD);
  ASSERT_TRUE(Store::getInstance().saveToFile());
  EXPECT_EQ(load(), 1);
}

TEST_F(StoreRecovery, PowerCutAtEveryStepOfASaveKeepsOldOrNew) {
  card({{PATH, OLD}});
  ASSERT_TRUE(save(2));
  const unsigned steps = fakeSd::mutation;
  for (unsigned cut = 1; cut <= steps; ++cut) {
    SCOPED_TRACE(cut);
    reboot();
    card({{PATH, OLD}});
    fakeSd::cutAfter = cut;
    EXPECT_THROW(save(2), fakeSd::PowerCut);
    reboot();
    const int loaded = load();
    // The new file is in place from the second rename, one step before the backup goes.
    EXPECT_EQ(loaded, cut + 1 >= steps ? 2 : 1);
    ASSERT_TRUE(save(loaded));
    EXPECT_EQ(load(), loaded);
  }
}

TEST_F(StoreRecovery, PowerCutDuringRecoveryKeepsTheBackup) {
  for (const bool damagedMain : {false, true}) {
    card({{BAK, OLD}});
    if (damagedMain) put(PATH, "{");
    reboot();
    EXPECT_EQ(load(), 1);
    const unsigned steps = fakeSd::mutation;
    for (unsigned cut = 1; cut <= steps; ++cut) {
      SCOPED_TRACE(cut);
      card({{BAK, OLD}});
      if (damagedMain) put(PATH, "{");
      reboot();
      fakeSd::cutAfter = cut;
      EXPECT_THROW(load(), fakeSd::PowerCut);
      reboot();
      EXPECT_EQ(load(), 1);
    }
  }
}

TEST_F(StoreRecovery, BackupIsReadWhenItCannotBeRenamed) {
  card({{BAK, OLD}});
  fakeSd::renameFails = {BAK};
  EXPECT_EQ(load(), 1);
  EXPECT_EQ(get(BAK), OLD);
}

TEST_F(StoreRecovery, GoodMainWinsOverStaleBackupAndTemporary) {
  card({{PATH, NEW}, {BAK, OLD}, {TMP, "{"}});
  EXPECT_EQ(load(), 2);
  EXPECT_FALSE(has(BAK));
  // A save that fails must leave the current file, not bring the stale one back.
  fakeSd::fileSyncFails = true;
  EXPECT_FALSE(save(3));
  fakeSd::fileSyncFails = false;
  EXPECT_EQ(load(), 2);
}

TEST_F(StoreRecovery, DamagedOrEmptyMainFallsBackToAGoodBackup) {
  for (const char* broken : {"", "{", "not json"}) {
    SCOPED_TRACE(broken);
    card({{PATH, broken}, {BAK, OLD}});
    EXPECT_EQ(load(), 1);
    EXPECT_EQ(get(PATH), OLD);
  }
}

TEST_F(StoreRecovery, DamagedBackupReplacesNothing) {
  card({{PATH, "{"}, {BAK, "also not"}});
  EXPECT_EQ(load(), 0);
  EXPECT_EQ(get(PATH), "{");
  EXPECT_EQ(get(BAK), "also not");
}

TEST_F(StoreRecovery, AFileTooLargeToReadIsNotTakenForDamaged) {
  const std::string large(50001, ' ');
  card({{PATH, large}, {BAK, OLD}});
  EXPECT_EQ(load(), 0);
  EXPECT_EQ(get(PATH), large);
  EXPECT_TRUE(has(BAK));
}

TEST_F(StoreRecovery, ResetAndRemovedStoresStayThatWay) {
  card({{PATH, OLD}});
  ASSERT_TRUE(save(0));  // reset to the default
  EXPECT_EQ(load(), 0);
  card({{PATH, NEW}, {BAK, OLD}});
  EXPECT_EQ(load(), 2);
  Storage.remove(PATH);
  EXPECT_EQ(load(), 0);
  EXPECT_FALSE(has(PATH));
}
// A rename stopped halfway leaves two names on one chain. Loading must free neither.
TEST_F(StoreRecovery, LoadingAfterACutRenameFreesNothingTheStoreHolds) {
  struct Case {
    const char* name;
    const char* main;  // nullptr: missing
    const char* bak;
    unsigned step;  // of the save, or else of the recovery
    bool duringSave;
  };
  for (const Case& c :
       {Case{"save: file to backup", OLD, nullptr, 3, true}, Case{"recovery: backup to file", nullptr, OLD, 1, false},
        Case{"recovery over a damaged file", "{", OLD, 2, false}}) {
    SCOPED_TRACE(c.name);
    reboot();
    card({});
    if (c.main) put(PATH, c.main);
    if (c.bak) put(BAK, c.bak);
    fakeSd::cutInside = c.step;
    if (c.duringSave) {
      EXPECT_THROW(save(2), fakeSd::PowerCut);
    } else {
      EXPECT_THROW(load(), fakeSd::PowerCut);
    }
    reboot();
    ASSERT_TRUE(has(PATH) && has(BAK));
    EXPECT_EQ(load(), 1);
    writeOtherFiles();
    EXPECT_EQ(load(), 1);
  }
}

// Bookmarks follow their book: nothing may stay at the old path for a later book to find.
TEST_F(StoreRecovery, MovingAFileTakesItsBackupAlong) {
  constexpr char TO[] = "/.crosspoint/moved.json";
  constexpr char TO_BAK[] = "/.crosspoint/moved.json.bak";
  for (const bool withMain : {false, true}) {
    SCOPED_TRACE(withMain);
    card({{BAK, OLD}});
    if (withMain) put(PATH, OLD);
    bool moved = false;
    EXPECT_TRUE(PersistableStoreBase::moveDocFile(PATH, TO, moved));
    EXPECT_TRUE(moved);
    EXPECT_FALSE(has(PATH) || has(BAK));
    EXPECT_EQ(load(), 0);  // the next book at the old path starts empty
    EXPECT_EQ(get(TO), OLD);
    EXPECT_FALSE(has(TO_BAK));
  }
}

TEST_F(StoreRecovery, AMoveThatCannotFinishMovesNothing) {
  constexpr char TO[] = "/.crosspoint/moved.json";
  bool moved = true;
  card({});
  EXPECT_TRUE(PersistableStoreBase::moveDocFile(PATH, TO, moved));
  EXPECT_FALSE(moved);
  card({{PATH, NEW}, {BAK, OLD}, {TO, OLD}});
  EXPECT_FALSE(PersistableStoreBase::moveDocFile(PATH, TO, moved));
  card({{PATH, NEW}, {BAK, OLD}});
  fakeSd::fileSyncFails = true;
  EXPECT_FALSE(PersistableStoreBase::moveDocFile(PATH, TO, moved));
  EXPECT_FALSE(moved);
  EXPECT_EQ(get(PATH), NEW);
  EXPECT_FALSE(has(TO));
}

// A save of unchanged content cut before the backup goes: two real copies, and no .tmp.
TEST_F(StoreRecovery, AnIdenticalBackupOfAFinishedSaveDoesNotBringADeletedFileBack) {
  card({{PATH, OLD}, {BAK, OLD}});
  EXPECT_EQ(load(), 1);
  EXPECT_FALSE(has(BAK));
  Storage.remove(PATH);  // by hand, over USB
  EXPECT_EQ(load(), 0);
}

// A cut inside the recovery rename leaves two names on one chain even without a .tmp before it.
TEST_F(StoreRecovery, ARecoveryWithoutATemporaryIsStillSafeToCut) {
  card({{BAK, OLD}});
  fakeSd::cutInside = 1;
  EXPECT_THROW(load(), fakeSd::PowerCut);
  reboot();
  ASSERT_TRUE(has(PATH) && has(BAK));
  EXPECT_EQ(load(), 1);
  writeOtherFiles();
  EXPECT_EQ(load(), 1);
}

TEST_F(StoreRecovery, AFileThatCouldNotBeReadIsNotSavedOver) {
  for (const bool tooLarge : {false, true}) {
    SCOPED_TRACE(tooLarge);
    const std::string content = tooLarge ? std::string(50001, ' ') : OLD;
    card({{PATH, content}});
    if (!tooLarge) fakeSd::readFails = {PATH};
    EXPECT_EQ(load(), 0);
    fakeSd::readFails.clear();
    EXPECT_FALSE(save(3));  // the store holds defaults, not what the card holds
    EXPECT_EQ(get(PATH), content);
    put(PATH, OLD);
    EXPECT_EQ(load(), 1);
    EXPECT_TRUE(save(3));
  }
  // Deleted by hand: nothing left to protect.
  card({{PATH, OLD}});
  fakeSd::readFails = {PATH};
  load();
  fakeSd::readFails.clear();
  Storage.remove(PATH);
  EXPECT_TRUE(save(4));
}

// A caller whose load failed holds an empty list. It stays off the card even once the card reads again.
TEST_F(StoreRecovery, BookmarksThatCouldNotBeLoadedAreNotSavedOver) {
  const std::string book = "/book.epub";
  const std::string path = BookmarkUtil::getBookmarkPath(book);
  const std::string two = R"({"bookmarks":[{"xpath":"/a"},{"xpath":"/b"}]})";
  card({});
  put(path, two);
  fakeSd::readFails = {path};
  std::vector<BookmarkEntry> list;
  EXPECT_FALSE(BookmarkFile::load(book, list));
  fakeSd::readFails.clear();
  list.push_back({"/c", "", "", 0.5f});
  EXPECT_FALSE(BookmarkFile::save(book, list));
  EXPECT_FALSE(BookmarkFile::save(book, list));  // a refusal does not clear the way for the next try
  EXPECT_EQ(get(path), two);
  // Loaded again, the list holds the others and may be saved.
  ASSERT_TRUE(BookmarkFile::load(book, list));
  list.push_back({"/c", "", "", 0.5f});
  EXPECT_TRUE(BookmarkFile::save(book, list));
  ASSERT_TRUE(BookmarkFile::load(book, list));
  EXPECT_EQ(list.size(), 3u);
}

// The list was loaded; only the read inside one save fails. The next change saves it, the failed one included.
TEST_F(StoreRecovery, AReadErrorInsideABookmarkSaveDoesNotBlockLaterOnes) {
  const std::string book = "/book.epub";
  const std::string path = BookmarkUtil::getBookmarkPath(book);
  card({});
  put(path, R"({"acct":"me","bookmarks":[{"xpath":"/a"},{"xpath":"/b"}]})");
  std::vector<BookmarkEntry> list;
  ASSERT_TRUE(BookmarkFile::load(book, list));
  const std::string before = get(path);

  list.erase(list.begin());  // the user removes /a
  fakeSd::readFails = {path};
  EXPECT_FALSE(BookmarkFile::save(book, list));
  list.push_back({"/c", "", "", 0.5f});
  EXPECT_FALSE(BookmarkFile::save(book, list));  // still unreadable: the file stays
  fakeSd::readFails.clear();
  EXPECT_EQ(get(path), before);

  list.push_back({"/d", "", "", 0.5f});
  ASSERT_TRUE(BookmarkFile::save(book, list));
  BookmarkFile::SyncState state;
  ASSERT_TRUE(BookmarkFile::load(book, list, &state));
  ASSERT_EQ(list.size(), 3u);
  EXPECT_EQ(list[0].xpath, "/b");
  EXPECT_EQ(list[1].xpath, "/c");
  EXPECT_EQ(list[2].xpath, "/d");
  // The server still has to hear of the removal that was not saved at first.
  EXPECT_EQ(state.deleted, std::vector<uint64_t>{BookmarkUtil::syncId("/a")});
}

TEST_F(StoreRecovery, ABackupThatCannotBeComparedIsKept) {
  card({{PATH, NEW}, {BAK, OLD}});
  fakeSd::readFails = {BAK};
  EXPECT_EQ(load(), 2);
  EXPECT_TRUE(has(BAK));
  EXPECT_FALSE(save(3));  // it may be the file's second name
  EXPECT_EQ(get(PATH), NEW);
  fakeSd::readFails.clear();
  ASSERT_TRUE(save(3));
  EXPECT_EQ(load(), 3);
}

TEST_F(StoreRecovery, DifferencesPastTheFirstChunkAndInLengthCount) {
  const std::string padding(200, ' ');
  for (const std::string& stale : {"{" + padding + R"("v":1})", "{" + padding + R"("v":2}  )"}) {
    card({{PATH, "{" + padding + R"("v":2})"}, {BAK, stale}});
    EXPECT_EQ(load(), 2);
    EXPECT_FALSE(has(BAK));
  }
}
// Cut anywhere, then cut again anywhere: the file still holds the old or the new content, and stays usable.
constexpr char MOVED[] = "/.crosspoint/moved.json";

int readAt(const char* path) {
  JsonDocument doc;
  return PersistableStoreBase::readDocFromFile(path, doc) ? doc["v"] | 0 : 0;
}

bool saveAt(const char* path, const int v) {
  JsonDocument doc;
  doc["v"] = v;
  return PersistableStoreBase::writeDocToFile(path, doc);
}

enum class Op { Save, Load, Move };

struct Cut {
  unsigned step = 0;  // 0: runs to the end
  bool inside = false;
};

// Runs op on the card as it is. False once the step is past the last one.
bool run(const Op op, const Cut cut) {
  reboot();
  (cut.inside ? fakeSd::cutInside : fakeSd::cutAfter) = cut.step;
  bool wasCut = false;
  try {
    bool moved = false;
    if (op == Op::Save) save(2);
    if (op == Op::Load) load();
    if (op == Op::Move) PersistableStoreBase::moveDocFile(PATH, MOVED, moved);
  } catch (const fakeSd::PowerCut&) {
    wasCut = true;
  }
  reboot();
  return wasCut;
}

// What is there now must be v 1 or 2, survive other writes, and take a further save that survives them too.
// `both`: a cut move leaves a copy under each name, and saving one must not touch the other.
void check(const bool existed) {
  for (const char* path : {PATH, MOVED}) {
    SCOPED_TRACE(path);
    const bool there = has(path) || has((std::string(path) + ".bak").c_str());
    const int before = readAt(path);
    writeOtherFiles();
    EXPECT_EQ(readAt(path), before);
    if (there && existed) {
      EXPECT_TRUE(before == 1 || before == 2) << before;
    } else {
      EXPECT_TRUE(before == 0 || before == 1 || before == 2) << before;
    }
  }
  const int moved = readAt(MOVED);
  const char* first = moved != 0 ? MOVED : PATH;
  const char* second = moved != 0 ? PATH : MOVED;
  if (existed) EXPECT_NE(readAt(first), 0) << "the file is gone";
  const int untouched = readAt(second);
  ASSERT_TRUE(saveAt(first, 3));
  writeOtherFiles();
  EXPECT_EQ(readAt(first), 3);
  EXPECT_EQ(readAt(second), untouched);
  if (untouched != 0) {
    ASSERT_TRUE(saveAt(second, 4));
    writeOtherFiles();
    EXPECT_EQ(readAt(second), 4);
    EXPECT_EQ(readAt(first), 3);
  }
}

void everyCut(const std::initializer_list<std::pair<const char*, std::string>> files, const bool existed) {
  for (const Op first : {Op::Save, Op::Load, Op::Move}) {
    for (const bool firstInside : {false, true}) {
      for (unsigned i = 1;; ++i) {
        card(files);
        if (!run(first, {i, firstInside})) break;
        const auto names = fakeSd::names;
        const auto chains = fakeSd::chains;
        const auto used = fakeSd::used;
        const auto restore = [&] {
          fakeSd::names = names;
          fakeSd::chains = chains;
          fakeSd::used = used;
        };
        const std::string one = "op " + std::to_string(static_cast<int>(first)) + " cut " + std::to_string(i) +
                                (firstInside ? " inside" : " after");
        {
          SCOPED_TRACE(one);
          check(existed);
        }
        for (const Op next : {Op::Save, Op::Load, Op::Move}) {
          for (const bool nextInside : {false, true}) {
            for (unsigned j = 1;; ++j) {
              restore();
              if (!run(next, {j, nextInside})) break;
              SCOPED_TRACE(one + ", op " + std::to_string(static_cast<int>(next)) + " cut " + std::to_string(j) +
                           (nextInside ? " inside" : " after"));
              check(existed);
              if (::testing::Test::HasFailure()) return;
            }
          }
        }
        if (::testing::Test::HasFailure()) return;
      }
    }
  }
}

TEST_F(StoreRecovery, EveryCutOfASaveLoadOrMoveThenAnotherKeepsTheFile) { everyCut({{PATH, OLD}}, true); }

TEST_F(StoreRecovery, EveryCutFromABackupAloneKeepsTheFile) { everyCut({{BAK, OLD}}, true); }

TEST_F(StoreRecovery, EveryCutFromADamagedFileAndItsBackupKeepsTheFile) { everyCut({{PATH, "{"}, {BAK, OLD}}, true); }

TEST_F(StoreRecovery, EveryCutOfAFirstSaveLeavesTheNewContentOrNone) { everyCut({}, false); }

// The next save of a cut first rename, with nothing loaded in between.
TEST_F(StoreRecovery, ASaveRightAfterACutRenameKeepsTheFile) {
  for (const unsigned step : {3u, 4u}) {
    SCOPED_TRACE(step);
    reboot();
    card({{PATH, OLD}});
    fakeSd::cutInside = step;
    EXPECT_THROW(save(2), fakeSd::PowerCut);
    reboot();
    ASSERT_TRUE(save(3));
    writeOtherFiles();
    EXPECT_EQ(load(), 3);
  }
}

// A rename or a move to the Read folder, step by step as the two callers do it. The books and the cache folder
// are names on the card like any other.
constexpr char BOOK_A[] = "/A.epub";
constexpr char BOOK_B[] = "/B.epub";
constexpr char BOOK_C[] = "/C.epub";

std::string cacheOf(const std::string& book) {
  return "/.crosspoint/epub_" + std::to_string(std::hash<std::string>{}(book)) + "_6_0";
}
std::string marksOf(const std::string& book) { return BookmarkUtil::getBookmarkPath(book); }
std::string cached(const std::string& book) { return has(cacheOf(book)) ? get(cacheOf(book)) : "no cache"; }

void renameInBrowser(const std::string& from, const std::string& to) {
  if (Storage.exists(to.c_str())) return;
  const std::string oldCache = cacheOf(from), newCache = cacheOf(to);
  bookMove::plan(from, to, true, oldCache, newCache);
  bool cacheMoved = false;
  if (Storage.exists(oldCache.c_str())) {
    if (Storage.exists(newCache.c_str()) || !Storage.rename(oldCache.c_str(), newCache.c_str())) {
      bookMove::settle();
      return;
    }
    cacheMoved = true;
  }
  const std::string old = BookmarkFile::filePath(from);
  const std::string target = bookOwner::file(marksOf(to), to, from);
  if (old.empty() || target.empty()) {
    bookMove::settle();
    return;
  }
  const bool keep = PersistableStoreBase::docFileExists(target);
  bool moved = false;
  BookmarkFile::handOver(from, to, old, target, from);
  if (!PersistableStoreBase::moveDocFile(old, target, moved) || !ClippingStore::moveBook(from, to)) {
    if (moved) PersistableStoreBase::moveDocFile(target, old, moved, keep);
    if (cacheMoved) Storage.rename(newCache.c_str(), oldCache.c_str());
  }
  bookMove::settle();
}

void moveToReadFolder(const std::string& from, const std::string& to) {
  bookMove::plan(from, to, true, cacheOf(from), cacheOf(to));
  const std::string old = BookmarkFile::filePath(from);
  const std::string target = bookOwner::file(marksOf(to), to, from);
  if (ClippingStore::moveBook(from, to) && Storage.exists(cacheOf(from).c_str())) {
    Storage.rename(cacheOf(from).c_str(), cacheOf(to).c_str());
  }
  bool moved = false;
  if (has(to) && !old.empty() && !target.empty()) {
    BookmarkFile::handOver(from, to, old, target, to);
    PersistableStoreBase::moveDocFile(old, target, moved);
  }
  bookMove::settle();
}

using Flow = void (*)(const std::string&, const std::string&);

std::vector<BookmarkEntry> marks(const std::string& book) {
  std::vector<BookmarkEntry> list;
  BookmarkFile::load(book, list);
  return list;
}

std::string xpaths(const std::string& book) {
  std::string all;
  for (const auto& mark : marks(book)) all += mark.xpath;
  return all;
}

std::string clipsOf(const std::string& book) {
  return "/.crosspoint/clippings/epub_" + std::to_string(std::hash<std::string>{}(book)) + ".bin";
}

bool highlight(const std::string& book, const std::string& text) {
  ClippingStore store;
  return store.loadForBook(book, "Book", "Author", "epub") &&
         store.addClipping(0, 0, 0, 1, 0, 0, 1, "Chapter", 0, text, 1, 0, 3) == ClippingStore::AddResult::Added;
}

std::string highlights(const std::string& book) {
  ClippingStore store;
  if (!store.loadForBook(book, "Book", "Author", "epub")) return "unreadable";
  std::string all, text;
  for (size_t i = 0; i < store.clippingCount(); ++i) {
    all += store.readClippingText(i, text) ? text : "?";
  }
  return all;
}

// The book keeps its bookmarks, highlights and cache, takes a new one of each, and another file is untouched.
void expectBookWhole(const std::string& book, const std::string& expected) {
  SCOPED_TRACE(book);
  ASSERT_TRUE(has(book));
  EXPECT_EQ(xpaths(book), expected);
  EXPECT_EQ(cached(book), "cache A");
  EXPECT_EQ(highlights(book), "onetwo");
  const std::string clips = bookOwner::file(clipsOf(book), book);
  EXPECT_EQ(has(clips + ".deleted") ? get(clips + ".deleted") : "", "deletions");
  ASSERT_TRUE(highlight(book, "three"));
  auto list = marks(book);
  list.push_back({"/new", "", "", 0.5f});
  ASSERT_TRUE(BookmarkFile::save(book, list));
  writeOtherFiles();
  EXPECT_EQ(xpaths(book), expected + "/new");
  EXPECT_EQ(highlights(book), "onetwothree");
  for (const char* other : {BOOK_A, BOOK_B, BOOK_C}) {
    if (book != other) {
      EXPECT_EQ(xpaths(other), "") << other;
      // Not loaded: no book is there to say whose an owner file left under the name is.
      if (!has(clipsOf(other)) || get(clipsOf(other)) != "theirs") EXPECT_FALSE(has(clipsOf(other))) << other;
    }
  }
}

void bookCard() {
  card({});
  put(BOOK_A, "book A");
  put(cacheOf(BOOK_A), "cache A");
  put(marksOf(BOOK_A), R"({"bookmarks":[{"xpath":"/a"},{"xpath":"/b"}]})");
  ASSERT_TRUE(highlight(BOOK_A, "one"));
  ASSERT_TRUE(highlight(BOOK_A, "two"));
  // The other files a book's highlights may have: each is moved by its own rename.
  put(clipsOf(BOOK_A) + ".deleted", "deletions");
  put(clipsOf(BOOK_A) + ".migrate.bak", "migrated");
}

bool runFlow(const Flow flow, const Cut cut) {
  reboot();
  (cut.inside ? fakeSd::cutInside : fakeSd::cutAfter) = cut.step;
  bool wasCut = false;
  try {
    flow(BOOK_A, BOOK_B);
  } catch (const fakeSd::PowerCut&) {
    wasCut = true;
  }
  reboot();
  return wasCut;
}

// What a start does, itself cut at `cut`, then a whole one.
bool start(const Cut cut) {
  reboot();
  (cut.inside ? fakeSd::cutInside : fakeSd::cutAfter) = cut.step;
  bool wasCut = false;
  try {
    bookMove::settle();
  } catch (const fakeSd::PowerCut&) {
    wasCut = true;
  }
  reboot();
  if (wasCut) bookMove::settle();
  return wasCut;
}

// After the start: the book is whole under its name, and can be renamed to `next`.
void checkAfterStart(const std::string& next) {
  writeOtherFiles();
  // A cut inside the book's own rename leaves both names on one chain: nothing may be removed then.
  if (has(BOOK_A) && has(BOOK_B)) {
    EXPECT_EQ(xpaths(BOOK_A) + xpaths(BOOK_B), "/a/b");
    EXPECT_EQ(highlights(BOOK_A) + highlights(BOOK_B), "onetwo");
    return;
  }
  ASSERT_TRUE(has(BOOK_A) || has(BOOK_B));
  const std::string at = has(BOOK_A) ? BOOK_A : BOOK_B;
  EXPECT_EQ(xpaths(at), "/a/b");
  EXPECT_EQ(highlights(at), "onetwo");
  if (next != at) {
    // A cut inside the cache folder's rename leaves two names for it, which nothing here may remove.
    if (has(cacheOf(at)) && has(cacheOf(next))) return;
    renameInBrowser(at, next);
    EXPECT_FALSE(has(at));
  }
  expectBookWhole(next, "/a/b");
}

void everyCutOfAFlow(const Flow flow) {
  for (const bool inside : {false, true}) {
    for (unsigned i = 1;; ++i) {
      bookCard();
      if (!runFlow(flow, {i, inside})) break;
      const auto names = fakeSd::names;
      const auto chains = fakeSd::chains;
      const auto used = fakeSd::used;
      for (const bool startInside : {false, true}) {
        for (unsigned j = 0;; ++j) {
          bool startCut = false;
          for (const char* next : {BOOK_A, BOOK_B, BOOK_C}) {
            SCOPED_TRACE("cut " + std::to_string(i) + (inside ? " inside" : " after") + ", start cut " +
                         std::to_string(j) + (startInside ? " inside" : " after") + ", then " + next);
            fakeSd::names = names;
            fakeSd::chains = chains;
            fakeSd::used = used;
            startCut = start({j, startInside});
            checkAfterStart(next);
            if (::testing::Test::HasFailure()) return;
          }
          if (j > 0 && !startCut) break;
        }
      }
    }
  }
}

TEST_F(StoreRecovery, ABookRenameCutAtAnyStepKeepsItsBookmarksAndCanBeRenamed) { everyCutOfAFlow(renameInBrowser); }

TEST_F(StoreRecovery, AMoveToTheReadFolderCutAtAnyStepKeepsItsBookmarks) { everyCutOfAFlow(moveToReadFolder); }

// What an earlier firmware's cut left: the same bookmarks under both names, and nothing noted.
TEST_F(StoreRecovery, ACopyLeftByAnEarlierCutMoveDoesNotBlockTheNextOne) {
  for (const char* next : {BOOK_B, BOOK_C}) {
    SCOPED_TRACE(next);
    reboot();
    bookCard();
    put(marksOf(BOOK_B), get(marksOf(BOOK_A)));
    renameInBrowser(BOOK_A, next);
    ASSERT_TRUE(has(next));
    EXPECT_EQ(xpaths(next), "/a/b");
    EXPECT_FALSE(has(marksOf(BOOK_A)));
  }
}

TEST_F(StoreRecovery, BookmarksOfAnotherBookAtTheTargetStopTheRenameAndStay) {
  const std::string theirs = R"({"bookmarks":[{"xpath":"/z"}]})";
  for (const bool inside : {false, true}) {
    for (unsigned i = 0;; ++i) {
      SCOPED_TRACE(i);
      bookCard();
      put(marksOf(BOOK_B), theirs);
      const std::string mine = get(marksOf(BOOK_A));
      const bool wasCut = runFlow(renameInBrowser, {i, inside});
      bookMove::settle();
      EXPECT_TRUE(has(BOOK_A));
      EXPECT_EQ(get(marksOf(BOOK_A)), mine);
      EXPECT_EQ(get(marksOf(BOOK_B)), theirs);
      EXPECT_EQ(cached(BOOK_A) + (has(cacheOf(BOOK_B)) ? "+" : ""), "cache A");
      if (i > 0 && !wasCut) break;
      if (::testing::Test::HasFailure()) return;
    }
  }
}

TEST_F(StoreRecovery, HighlightsOfAnotherBookAtTheTargetStopTheRenameAndStay) {
  for (const bool inside : {false, true}) {
    for (unsigned i = 0;; ++i) {
      SCOPED_TRACE(i);
      bookCard();
      ASSERT_TRUE(highlight(BOOK_B, "theirs"));
      const std::string theirs = get(clipsOf(BOOK_B));
      const bool wasCut = runFlow(renameInBrowser, {i, inside});
      bookMove::settle();
      EXPECT_TRUE(has(BOOK_A));
      EXPECT_EQ(highlights(BOOK_A), "onetwo");
      EXPECT_EQ(get(clipsOf(BOOK_B)), theirs);
      EXPECT_FALSE(has(clipsOf(BOOK_B) + ".deleted"));
      if (i > 0 && !wasCut) break;
      if (::testing::Test::HasFailure()) return;
    }
  }
}

// Also a file this book has none of, which a move back could otherwise take along.
TEST_F(StoreRecovery, ALoneBackupOfAnotherBooksHighlightsStaysWhereItIs) {
  bookCard();
  put(clipsOf(BOOK_B) + ".bak", "theirs");
  renameInBrowser(BOOK_A, BOOK_B);
  EXPECT_TRUE(has(BOOK_A));
  EXPECT_EQ(get(clipsOf(BOOK_B) + ".bak"), "theirs");
  EXPECT_FALSE(has(clipsOf(BOOK_A) + ".bak"));
}

// Under two paths, only an equal file may be set aside. Nothing is removed.
TEST_F(StoreRecovery, HighlightsThatDifferUnderBothPathsBothStay) {
  card({});
  put(clipsOf(BOOK_A), "mine");
  put(clipsOf(BOOK_B), "other");
  EXPECT_FALSE(ClippingStore::moveStores(clipsOf(BOOK_B), clipsOf(BOOK_A)));
  EXPECT_EQ(get(clipsOf(BOOK_A)), "mine");
  EXPECT_EQ(get(clipsOf(BOOK_B)), "other");
  put(clipsOf(BOOK_B), "mine");
  EXPECT_TRUE(ClippingStore::moveStores(clipsOf(BOOK_B), clipsOf(BOOK_A)));
  EXPECT_EQ(get(clipsOf(BOOK_A)), "mine");
  EXPECT_EQ(get(clipsOf(BOOK_B) + ".cut0"), "mine");
  EXPECT_FALSE(has(clipsOf(BOOK_B)));
}

constexpr char NOTE[] = "/.crosspoint/bookmove.json";
constexpr char SAVED_MARKS[] = R"({"bookmarks":[{"xpath":"/a"},{"xpath":"/b"}]})";

void planMove(const std::string& from, const std::string& to) {
  bookMove::plan(from, to, true, cacheOf(from), cacheOf(to));
}

// As the card holds it after the rename itself.
void renameBook(const std::string& from, const std::string& to) {
  ASSERT_TRUE(Storage.rename(from.c_str(), to.c_str()));
}

// The target held an equal copy before: going back, at once or at a later start, leaves both.
TEST_F(StoreRecovery, ARenameThatFailsKeepsTheCopyThatWasAtTheTarget) {
  for (const std::string& failing : {cacheOf(BOOK_A), std::string(BOOK_A)}) {
    SCOPED_TRACE(failing);
    reboot();
    bookCard();
    put(marksOf(BOOK_B), get(marksOf(BOOK_A)));
    fakeSd::renameFails.insert(failing);
    renameInBrowser(BOOK_A, BOOK_B);
    fakeSd::renameFails.clear();
    EXPECT_TRUE(has(BOOK_A));
    EXPECT_EQ(xpaths(BOOK_A), "/a/b");
    // No book is at the target, so the file is read as it is.
    EXPECT_EQ(get(marksOf(BOOK_B)), get(marksOf(BOOK_A)));
  }
}

TEST_F(StoreRecovery, ACutRenameKeepsTheCopyThatWasAtTheTarget) {
  for (const bool inside : {false, true}) {
    for (unsigned i = 1;; ++i) {
      SCOPED_TRACE("cut " + std::to_string(i) + (inside ? " inside" : " after"));
      bookCard();
      put(marksOf(BOOK_B), get(marksOf(BOOK_A)));
      if (!runFlow(renameInBrowser, {i, inside})) break;
      bookMove::settle();
      // Both names: the cut was inside the book's own rename.
      if (!has(BOOK_A)) continue;
      EXPECT_EQ(xpaths(BOOK_A), "/a/b");
      if (!has(BOOK_B)) EXPECT_EQ(get(marksOf(BOOK_B)), get(marksOf(BOOK_A)));
      if (::testing::Test::HasFailure()) return;
    }
  }
}

// The copy at the target keeps a rollback from removing it, not a finished rename from leaving the old name.
TEST_F(StoreRecovery, AFinishedRenameLeavesNoBookmarksAtTheOldName) {
  bookCard();
  put(marksOf(BOOK_B), get(marksOf(BOOK_A)));
  planMove(BOOK_A, BOOK_B);
  renameBook(BOOK_A, BOOK_B);
  bookMove::settle();
  EXPECT_EQ(xpaths(BOOK_B), "/a/b");
  EXPECT_FALSE(has(marksOf(BOOK_A)));
}

// Cut after the bookmarks moved, then another book put at the old path: it gets none of them.
TEST_F(StoreRecovery, AKeptNoteGivesNothingToAnotherBookAtTheOldPath) {
  bookCard();
  planMove(BOOK_A, BOOK_B);
  bool moved = false;
  ASSERT_TRUE(PersistableStoreBase::moveDocFile(marksOf(BOOK_A), marksOf(BOOK_B), moved));
  ASSERT_TRUE(Storage.remove(BOOK_A));
  put(BOOK_A, "another book");
  bookMove::settle();
  EXPECT_FALSE(has(marksOf(BOOK_A)));
  EXPECT_EQ(xpaths(BOOK_B), "/a/b");
  EXPECT_FALSE(has(NOTE));
}

TEST_F(StoreRecovery, AKeptNoteDoesNotActOnAnotherBook) {
  bookCard();
  planMove(BOOK_A, BOOK_B);
  renameBook(BOOK_A, BOOK_B);
  fakeSd::renameFails.insert(cacheOf(BOOK_A));
  bookMove::settle();
  fakeSd::renameFails.clear();
  ASSERT_TRUE(Storage.remove(BOOK_B));
  Storage.remove(marksOf(BOOK_B).c_str());
  put(marksOf(BOOK_A), SAVED_MARKS);
  put(BOOK_B, "another book");
  bookMove::settle();
  EXPECT_EQ(xpaths(BOOK_A), "/a/b");
  EXPECT_FALSE(has(marksOf(BOOK_B)));
  EXPECT_FALSE(has(NOTE));
}

TEST_F(StoreRecovery, AStepThatFailsIsTriedAgain) {
  bookCard();
  planMove(BOOK_A, BOOK_B);
  renameBook(BOOK_A, BOOK_B);
  fakeSd::renameFails.insert(cacheOf(BOOK_A));
  bookMove::settle();
  fakeSd::renameFails.clear();
  ASSERT_TRUE(has(NOTE));
  bookMove::settle();
  EXPECT_EQ(cached(BOOK_B), "cache A");
  EXPECT_FALSE(has(NOTE));
}

TEST_F(StoreRecovery, AnOlderNoteIsFinishedBeforeTheNextOneIsWritten) {
  bookCard();
  planMove(BOOK_A, BOOK_B);
  renameBook(BOOK_A, BOOK_B);
  put(BOOK_C, "book C");
  put(marksOf(BOOK_C), SAVED_MARKS);
  planMove(BOOK_C, "/D.epub");
  EXPECT_EQ(xpaths(BOOK_B), "/a/b");
}

TEST_F(StoreRecovery, ANoteWithBothBooksOrNeitherMovesNothing) {
  for (const bool both : {true, false}) {
    SCOPED_TRACE(both);
    reboot();
    bookCard();
    planMove(BOOK_A, BOOK_B);
    if (both) {
      put(BOOK_B, get(BOOK_A));
    } else {
      ASSERT_TRUE(Storage.remove(BOOK_A));
    }
    bookMove::settle();
    EXPECT_EQ(cached(BOOK_A), "cache A");
    EXPECT_EQ(xpaths(BOOK_A), "/a/b");
    EXPECT_FALSE(has(marksOf(BOOK_B)));
    EXPECT_FALSE(has(NOTE));
  }
}

// Anyone who can write the card can write a note: it must not be a way to rename or remove other files.
TEST_F(StoreRecovery, ANoteNamingAnythingButBooksAndTheirCachesIsDropped) {
  const std::string wifi = "/.crosspoint/wifi.json";
  struct Hostile {
    std::string from, to, cacheFrom, cacheTo;
  };
  const Hostile notes[] = {
      {"/nothing.epub", BOOK_B, wifi, "/leak.json"},
      {"/nothing.epub", BOOK_B, "/leak.json", wifi},
      {"/nothing.epub", BOOK_B, wifi, "/.crosspoint/epub_2"},
      {"/nothing.epub", BOOK_B, "/.crosspoint/epub_1", "/leak.json"},
      {"/nothing.epub", BOOK_B, "/.crosspoint/epub_1/../wifi.json", "/.crosspoint/epub_2"},
      {"/nothing.epub", BOOK_B, "/.crosspoint/epub_", "/.crosspoint/epub_2"},
      {"/nothing.epub", BOOK_B, "/.crosspoint", "/.crosspoint/epub_2"},
      {"nothing.epub", BOOK_B, "/.crosspoint/epub_1", "/.crosspoint/epub_2"},
      {"/x/../nothing.epub", BOOK_B, "/.crosspoint/epub_1", "/.crosspoint/epub_2"},
      {"/nothing", BOOK_B, "/.crosspoint/epub_1", "/.crosspoint/epub_2"},
      {wifi, BOOK_B, "/.crosspoint/epub_1", "/.crosspoint/epub_2"},
      {"/CROSSP~1/x.epub", BOOK_B, "/.crosspoint/epub_1", "/.crosspoint/epub_2"},
  };
  for (const Hostile& note : notes) {
    SCOPED_TRACE(note.from + " " + note.cacheFrom + " " + note.cacheTo);
    reboot();
    card({{wifi.c_str(), "secret"}});
    put(BOOK_B, "book B");
    put("/.crosspoint", "folder");
    put("/.crosspoint/epub_1", "cache");
    put("/.crosspoint/epub_1/../wifi.json", "secret");
    put("/.crosspoint/epub_", "cache");
    JsonDocument doc;
    doc["from"] = note.from;
    doc["to"] = BOOK_B;
    doc["size"] = "6";
    doc["cacheFrom"] = note.cacheFrom;
    doc["cacheTo"] = note.cacheTo;
    String json;
    serializeJson(doc, json);
    put(NOTE, json.c_str());
    const auto before = fakeSd::names;
    bookMove::settle();
    auto expected = before;
    expected.erase(NOTE);
    EXPECT_EQ(fakeSd::names, expected);
  }
}

TEST_F(StoreRecovery, ANoteTooLargeToReadDoesNotBlockTheNextOne) {
  bookCard();
  put(NOTE, std::string(60000, ' '));
  // Left alone, the backup would be read as the note at the next start.
  put(std::string(NOTE) + ".bak", "{}");
  bookMove::settle();
  EXPECT_FALSE(has(NOTE));
  EXPECT_FALSE(has(std::string(NOTE) + ".bak"));
  planMove(BOOK_A, BOOK_B);
  EXPECT_TRUE(has(NOTE));
}

TEST_F(StoreRecovery, ANoteThatCannotBeReadForNowIsKept) {
  bookCard();
  planMove(BOOK_A, BOOK_B);
  renameBook(BOOK_A, BOOK_B);
  fakeSd::readFails.insert(NOTE);
  bookMove::settle();
  fakeSd::readFails.clear();
  ASSERT_TRUE(has(NOTE));
  bookMove::settle();
  EXPECT_EQ(xpaths(BOOK_B), "/a/b");
}

// Bookmark names drop the folders' slashes and the extension, and FAT drops case: two books' names may mean one
// file, which a move must not remove as a copy.
TEST_F(StoreRecovery, MovingAFileOntoItselfKeepsIt) {
  for (const char* to : {PATH, "/.crosspoint/SETTINGS.json"}) {
    card({{PATH, OLD}});
    bool moved = true;
    EXPECT_TRUE(PersistableStoreBase::moveDocFile(PATH, to, moved));
    EXPECT_FALSE(moved);
    EXPECT_EQ(get(PATH), OLD);
  }
}
// Two books under one name. What the reader does when a book is opened:
void openBook(const std::string& book, const std::string& title = "Title", const std::string& author = "Author") {
  bookOwner::claim(marksOf(book), book, title, author);
}

bool addMark(const std::string& book, const std::string& xpath) {
  auto list = marks(book);
  list.push_back({xpath, "", "", 0.5f});
  return BookmarkFile::save(book, list);
}

std::string ownerOf(const std::string& book) { return marksOf(book) + ".id"; }

// The book at `path` is another one from now on, as after an upload under the same name.
void replaceBook(const std::string& path, const std::string& content) {
  ASSERT_TRUE(Storage.remove(path.c_str()));
  put(path, content);
}

constexpr char FILED[] = R"({"bookmarks":[{"xpath":"/a"}],"acct":"me#doc","del":["0123456789abcdef"]})";

TEST_F(StoreRecovery, BookmarksFromBeforeOwnerFilesLoadAndStayAsTheyWere) {
  card({});
  put(BOOK_A, "book A");
  put(marksOf(BOOK_A), FILED);
  EXPECT_EQ(xpaths(BOOK_A), "/a");
  openBook(BOOK_A);
  EXPECT_EQ(xpaths(BOOK_A), "/a");
  EXPECT_EQ(get(marksOf(BOOK_A)), FILED);
  EXPECT_TRUE(has(ownerOf(BOOK_A)));
  const auto after = fakeSd::names;
  openBook(BOOK_A);
  EXPECT_EQ(fakeSd::names, after);
}

TEST_F(StoreRecovery, AnotherBookUnderTheSameNameGetsItsOwnBookmarks) {
  card({});
  put(BOOK_A, "book A");
  put(marksOf(BOOK_A), FILED);
  openBook(BOOK_A);
  replaceBook(BOOK_A, "book B");
  openBook(BOOK_A, "Other", "Author");
  EXPECT_EQ(xpaths(BOOK_A), "");
  ASSERT_TRUE(addMark(BOOK_A, "/b"));
  openBook(BOOK_A, "Other", "Author");
  EXPECT_EQ(xpaths(BOOK_A), "/b");
  EXPECT_EQ(get(marksOf(BOOK_A)), FILED);
  replaceBook(BOOK_A, "book A");
  openBook(BOOK_A);
  EXPECT_EQ(xpaths(BOOK_A), "/a");
  // And back: the second book still has its own, whatever the first one did meanwhile.
  replaceBook(BOOK_A, "book B");
  openBook(BOOK_A, "Other", "Author");
  EXPECT_EQ(xpaths(BOOK_A), "/b");
}

TEST_F(StoreRecovery, ASecondBookIsNotGivenTheNameItsBookmarksAreNotUnder) {
  card({});
  put(BOOK_A, "book A");
  openBook(BOOK_A);
  ASSERT_TRUE(addMark(BOOK_A, "/a"));
  replaceBook(BOOK_A, "book B");
  openBook(BOOK_A, "Other", "");
  ASSERT_TRUE(addMark(BOOK_A, "/b"));
  // The first book's file is gone (moved or cleared): the second keeps to its own.
  ASSERT_TRUE(Storage.remove(marksOf(BOOK_A).c_str()));
  openBook(BOOK_A, "Other", "");
  EXPECT_EQ(xpaths(BOOK_A), "/b");
}

TEST_F(StoreRecovery, ATextBesideAnEpubDoesNotTakeItsBookmarks) {
  for (const char* text : {"/A.txt", "/A.md"}) {
    SCOPED_TRACE(text);
    card({});
    put(BOOK_A, "book A");
    put(text, "a text");
    put(marksOf(BOOK_A), FILED);
    openBook(text, "", "");
    EXPECT_EQ(xpaths(text), "");
    ASSERT_TRUE(addMark(text, "/t"));
    EXPECT_EQ(xpaths(text), "/t");
    EXPECT_EQ(get(marksOf(BOOK_A)), FILED);
    openBook(BOOK_A);
    EXPECT_EQ(xpaths(BOOK_A), "/a");
  }
}

// The text has used its second file: it stays the text's once no EPUB is beside it to say so.
TEST_F(StoreRecovery, ATextKeepsItsBookmarksOnceTheEpubBesideItIsGone) {
  for (const char* text : {"/A.txt", "/A.md"}) {
    for (const int gone : {0, 1, 2}) {
      SCOPED_TRACE(std::string(text) + " " + std::to_string(gone));
      card({});
      put(BOOK_A, "book A");
      put(text, "a text");
      openBook(text, "", "");
      ASSERT_TRUE(addMark(text, "/t"));
      if (gone == 0) ASSERT_TRUE(removeBookFile(BOOK_A));
      if (gone == 1) ASSERT_TRUE(Storage.remove(BOOK_A));  // by a computer
      if (gone == 2) renameInBrowser(BOOK_A, BOOK_B);
      openBook(text, "", "");
      EXPECT_EQ(xpaths(text), "/t");
      ASSERT_TRUE(addMark(text, "/u"));
      EXPECT_EQ(xpaths(text), "/t/u");
      // Renamed, then moved into a folder.
      const std::string renamed = std::string("/C") + (text + 2), moved = "/Read" + renamed;
      renameInBrowser(text, renamed);
      openBook(renamed, "", "");
      EXPECT_EQ(xpaths(renamed), "/t/u");
      Storage.mkdir("/Read");
      renameInBrowser(renamed, moved);
      openBook(moved, "", "");
      EXPECT_EQ(xpaths(moved), "/t/u");
    }
  }
}

// A damaged owner file says nothing about the first name, and takes no book's second file from it.
TEST_F(StoreRecovery, ADamagedOwnerFileLeavesASecondBookItsOwn) {
  card({});
  put(BOOK_A, "book A");
  openBook(BOOK_A);
  ASSERT_TRUE(addMark(BOOK_A, "/a"));
  replaceBook(BOOK_A, "book B");
  openBook(BOOK_A, "Other");
  ASSERT_TRUE(addMark(BOOK_A, "/b"));
  put(ownerOf(BOOK_A), "not json");
  EXPECT_EQ(xpaths(BOOK_A), "/b");
  openBook(BOOK_A, "Other");
  EXPECT_EQ(xpaths(BOOK_A), "/b");
}

// Without an owner file, a text that cannot be read may have a second file: it is not given the first name.
TEST_F(StoreRecovery, AnUnreadableTextWithoutAnOwnerFileChangesNoBookmarks) {
  card({});
  put("/A.txt", "a text");
  put(marksOf("/A.txt"), FILED);
  fakeSd::readFails.insert("/A.txt");
  const auto before = fakeSd::names;
  std::vector<BookmarkEntry> list;
  EXPECT_FALSE(BookmarkFile::load("/A.txt", list));
  EXPECT_FALSE(BookmarkFile::save("/A.txt", {{"/x", "", "", 0.1f}}));
  EXPECT_EQ(fakeSd::names, before);
  fakeSd::readFails.clear();
  // Readable again, the file from before owner files is the text's, byte for byte.
  openBook("/A.txt", "", "");
  EXPECT_EQ(xpaths("/A.txt"), "/a");
  EXPECT_EQ(get(marksOf("/A.txt")), FILED);
}

TEST_F(StoreRecovery, TwoPathsWithOneBookmarkNameKeepTheirOwn) {
  card({});
  put("/a/b.epub", "one");
  put("/a_b.epub", "two");
  openBook("/a/b.epub");
  ASSERT_TRUE(addMark("/a/b.epub", "/1"));
  openBook("/a_b.epub", "Other");
  EXPECT_EQ(xpaths("/a_b.epub"), "");
  ASSERT_TRUE(addMark("/a_b.epub", "/2"));
  EXPECT_EQ(xpaths("/a/b.epub"), "/1");
  EXPECT_EQ(xpaths("/a_b.epub"), "/2");
}

TEST_F(StoreRecovery, ACorrectedEpubKeepsItsBookmarks) {
  struct Case {
    const char *path, *title, *author;
    bool kept;
  };
  for (const Case& c : {Case{BOOK_A, "Title", "Author", true}, Case{BOOK_A, "Title", "Someone", false},
                        Case{BOOK_A, "Another", "Author", false}, Case{"/A.txt", "Title", "Author", false}}) {
    SCOPED_TRACE(std::string(c.path) + " " + c.title + " " + c.author);
    card({});
    put(c.path, "first edition");
    openBook(c.path);
    ASSERT_TRUE(addMark(c.path, "/a"));
    replaceBook(c.path, "second edition");
    openBook(c.path, c.title, c.author);
    EXPECT_EQ(xpaths(c.path), c.kept ? "/a" : "");
  }
  // No title says nothing about two books.
  card({});
  put(BOOK_A, "first");
  openBook(BOOK_A, "", "");
  ASSERT_TRUE(addMark(BOOK_A, "/a"));
  replaceBook(BOOK_A, "second");
  openBook(BOOK_A, "", "");
  EXPECT_EQ(xpaths(BOOK_A), "");
}

TEST_F(StoreRecovery, ADeletedBooksBookmarksAreNotTheNextBooks) {
  card({});
  put(BOOK_A, "book A");
  put(marksOf(BOOK_A), FILED);
  ASSERT_TRUE(removeBookFile(BOOK_A));
  EXPECT_EQ(get(marksOf(BOOK_A)), FILED);
  put(BOOK_A, "book B");
  openBook(BOOK_A);
  EXPECT_EQ(xpaths(BOOK_A), "");
  replaceBook(BOOK_A, "book A");
  openBook(BOOK_A);
  EXPECT_EQ(xpaths(BOOK_A), "/a");
  // The title noted while it was there stays: a corrected edition put back later is known.
  ASSERT_TRUE(removeBookFile(BOOK_A));
  put(BOOK_A, "book A, corrected");
  openBook(BOOK_A);
  EXPECT_EQ(xpaths(BOOK_A), "/a");
}

TEST_F(StoreRecovery, ARenameOntoADeletedBooksNameTakesNothingOfItsAndIsNotRefused) {
  for (const bool mine : {false, true}) {
    SCOPED_TRACE(mine);
    card({});
    put(BOOK_B, "book B");
    openBook(BOOK_B, "Theirs");
    ASSERT_TRUE(addMark(BOOK_B, "/z"));
    const std::string theirs = get(marksOf(BOOK_B));
    ASSERT_TRUE(removeBookFile(BOOK_B));
    put(BOOK_A, "book A");
    openBook(BOOK_A);
    if (mine) ASSERT_TRUE(addMark(BOOK_A, "/a"));
    renameInBrowser(BOOK_A, BOOK_B);
    ASSERT_TRUE(has(BOOK_B));
    openBook(BOOK_B);
    EXPECT_EQ(xpaths(BOOK_B), mine ? "/a" : "");
    EXPECT_EQ(get(marksOf(BOOK_B)), theirs);
  }
}

// The title goes along, so a corrected edition is still known under the new name.
TEST_F(StoreRecovery, ARenamedBooksCorrectedEditionKeepsItsBookmarks) {
  card({});
  put(BOOK_A, "first edition");
  openBook(BOOK_A);
  ASSERT_TRUE(addMark(BOOK_A, "/a"));
  renameInBrowser(BOOK_A, BOOK_B);
  replaceBook(BOOK_B, "second edition");
  openBook(BOOK_B);
  EXPECT_EQ(xpaths(BOOK_B), "/a");
}

// Noted at the new name by the move itself: a book put there before the next open gets nothing.
TEST_F(StoreRecovery, ABookPutAtARenamedBooksPathBeforeItIsOpenedGetsNoBookmarks) {
  for (const bool atStart : {false, true}) {
    SCOPED_TRACE(atStart);
    card({});
    put(BOOK_A, "book A");
    put(marksOf(BOOK_A), FILED);
    if (atStart) {
      // Cut after the book was renamed, before its bookmarks were.
      planMove(BOOK_A, BOOK_B);
      renameBook(BOOK_A, BOOK_B);
      bookMove::settle();
    } else {
      renameInBrowser(BOOK_A, BOOK_B);
    }
    ASSERT_EQ(get(marksOf(BOOK_B)), FILED);
    replaceBook(BOOK_B, "another book");
    openBook(BOOK_B);
    EXPECT_EQ(xpaths(BOOK_B), "");
  }
}

// What is at the target without an owner file is not noted as the moving book's.
TEST_F(StoreRecovery, ARenameThatMovesNoBookmarksNotesNoOwnerAtTheTarget) {
  for (const bool mine : {false, true}) {
    SCOPED_TRACE(mine);
    card({});
    put(BOOK_A, "book A");
    if (mine) put(marksOf(BOOK_A), FILED);
    put(marksOf(BOOK_B), R"({"bookmarks":[{"xpath":"/z"}]})");
    renameInBrowser(BOOK_A, BOOK_B);
    EXPECT_EQ(has(BOOK_A), mine);
    EXPECT_FALSE(has(ownerOf(BOOK_B)));
  }
}

// A read that fails says nothing about which book this is: nothing is loaded, saved or removed.
TEST_F(StoreRecovery, ABookOrOwnerFileThatCannotBeReadChangesNoBookmarks) {
  for (const bool ownerFails : {true, false}) {
    for (const bool second : {false, true}) {
      SCOPED_TRACE(std::to_string(ownerFails) + std::to_string(second));
      reboot();
      card({});
      put(BOOK_A, "book A");
      openBook(BOOK_A);
      ASSERT_TRUE(addMark(BOOK_A, "/a"));
      if (second) {
        replaceBook(BOOK_A, "book B");
        openBook(BOOK_A, "Other", "");
        ASSERT_TRUE(addMark(BOOK_A, "/b"));
      }
      const auto before = fakeSd::names;
      fakeSd::readFails.insert(ownerFails ? ownerOf(BOOK_A) : std::string(BOOK_A));
      openBook(BOOK_A);
      std::vector<BookmarkEntry> list;
      EXPECT_FALSE(BookmarkFile::load(BOOK_A, list));
      EXPECT_FALSE(BookmarkFile::canSave(BOOK_A));
      EXPECT_FALSE(BookmarkFile::save(BOOK_A, {{"/x", "", "", 0.1f}}));
      EXPECT_FALSE(BookmarkFile::saveSynced(BOOK_A, {}, "me#doc"));
      EXPECT_EQ(fakeSd::names, before);
      fakeSd::readFails.clear();
      EXPECT_EQ(xpaths(BOOK_A), second ? "/b" : "/a");
    }
  }
}

// A rename cannot tell whose bookmarks move: nothing does.
TEST_F(StoreRecovery, ARenameIsRefusedWhileTheBookCannotBeRead) {
  card({});
  put(BOOK_A, "book A");
  openBook(BOOK_A);
  ASSERT_TRUE(addMark(BOOK_A, "/a"));
  const auto before = fakeSd::names;
  fakeSd::readFails.insert(BOOK_A);
  renameInBrowser(BOOK_A, BOOK_B);
  fakeSd::readFails.clear();
  EXPECT_EQ(fakeSd::names, before);
}

// Cut while the owner file is written, at a first open or for a corrected edition: a later open finishes it.
TEST_F(StoreRecovery, ACutWhileTheOwnerIsNotedLosesNothing) {
  for (const bool edition : {false, true}) {
    for (const bool inside : {false, true}) {
      for (unsigned i = 1;; ++i) {
        SCOPED_TRACE(std::to_string(edition) + " cut " + std::to_string(i) + (inside ? " inside" : " after"));
        reboot();
        card({});
        put(BOOK_A, "book A");
        put(marksOf(BOOK_A), FILED);
        if (edition) {
          openBook(BOOK_A);
          replaceBook(BOOK_A, "second edition");
        }
        (inside ? fakeSd::cutInside : fakeSd::cutAfter) = fakeSd::mutation + i;
        bool wasCut = false;
        try {
          openBook(BOOK_A);
        } catch (const fakeSd::PowerCut&) {
          wasCut = true;
        }
        reboot();
        writeOtherFiles();
        openBook(BOOK_A);
        EXPECT_EQ(xpaths(BOOK_A), "/a");
        EXPECT_EQ(get(marksOf(BOOK_A)), FILED);
        replaceBook(BOOK_A, "book C");
        openBook(BOOK_A, "Other", "");
        EXPECT_EQ(xpaths(BOOK_A), "");
        if (!wasCut || ::testing::Test::HasFailure()) break;
      }
    }
  }
}
// Cuts of a move where one side uses its second name. What another book left under a first name never changes.
void everyCutBesideAnotherBook(const Flow flow, const bool sourceIsSecond) {
  const std::string theirs = R"({"bookmarks":[{"xpath":"/z"}]})";
  const std::string shared = sourceIsSecond ? BOOK_A : BOOK_B;
  const auto setUp = [&] {
    bookCard();
    const std::string own = get(marksOf(BOOK_A));
    put(ownerOf(shared), R"({"h":"another","epub":true,"title":"Theirs"})");
    put(marksOf(shared), theirs);
    if (sourceIsSecond) {
      put(bookOwner::secondFile(marksOf(BOOK_A), BOOK_A), own);
      const std::string second = bookOwner::secondFile(clipsOf(BOOK_A), BOOK_A);
      for (const char* suffix : {"", ".deleted", ".migrate.bak"}) {
        ASSERT_TRUE(Storage.rename((clipsOf(BOOK_A) + suffix).c_str(), (second + suffix).c_str()));
      }
    }
    put(clipsOf(shared) + ".id", R"({"h":"another","epub":true,"title":"Theirs"})");
    put(clipsOf(shared), "theirs");
    openBook(BOOK_A);
    ASSERT_EQ(xpaths(BOOK_A), "/a/b");
  };
  for (const bool inside : {false, true}) {
    for (unsigned i = 1;; ++i) {
      reboot();
      setUp();
      if (!runFlow(flow, {i, inside})) break;
      const auto names = fakeSd::names;
      const auto chains = fakeSd::chains;
      const auto used = fakeSd::used;
      for (const bool startInside : {false, true}) {
        for (unsigned j = 0;; ++j) {
          bool startCut = false;
          for (const char* next : {BOOK_A, BOOK_B, BOOK_C}) {
            SCOPED_TRACE("cut " + std::to_string(i) + (inside ? " inside" : " after") + ", start cut " +
                         std::to_string(j) + (startInside ? " inside" : " after") + ", then " + next);
            fakeSd::names = names;
            fakeSd::chains = chains;
            fakeSd::used = used;
            startCut = start({j, startInside});
            checkAfterStart(next);
            EXPECT_EQ(get(marksOf(shared)), theirs);
            EXPECT_EQ(get(clipsOf(shared)), "theirs");
            EXPECT_FALSE(has(clipsOf(shared) + ".deleted"));
            if (::testing::Test::HasFailure()) return;
          }
          if (j > 0 && !startCut) break;
        }
      }
    }
  }
}

TEST_F(StoreRecovery, ASecondBooksRenameCutAtAnyStepKeepsItsBookmarks) {
  everyCutBesideAnotherBook(renameInBrowser, true);
}

TEST_F(StoreRecovery, ASecondBooksMoveToTheReadFolderCutAtAnyStepKeepsItsBookmarks) {
  everyCutBesideAnotherBook(moveToReadFolder, true);
}

TEST_F(StoreRecovery, ARenameOntoAnotherBooksNameCutAtAnyStepKeepsBoth) {
  everyCutBesideAnotherBook(renameInBrowser, false);
}

TEST_F(StoreRecovery, AMoveOntoAnotherBooksNameCutAtAnyStepKeepsBoth) {
  everyCutBesideAnotherBook(moveToReadFolder, false);
}

// The names a note picks are worked out from the book: it can reach no other book's second file.
TEST_F(StoreRecovery, ANoteCannotNameAnotherBooksSecondFile) {
  card({});
  put(BOOK_B, "book B");
  const std::string other = bookOwner::secondFile(marksOf(BOOK_A), BOOK_B) + "x";
  put(marksOf(BOOK_A), FILED);
  put(other, "other");
  JsonDocument doc;
  doc["from"] = BOOK_A;
  doc["to"] = BOOK_B;
  doc["size"] = "6";
  doc["bookmarks"] = true;
  doc["secondFrom"] = true;
  String json;
  serializeJson(doc, json);
  put(NOTE, json.c_str());
  bookMove::settle();
  EXPECT_EQ(get(marksOf(BOOK_A)), FILED);
  EXPECT_EQ(get(other), "other");
}

// The book is read to work the names out. While that fails, the note waits.
TEST_F(StoreRecovery, ANoteForASecondBookWaitsForTheBookToBeRead) {
  card({});
  put(BOOK_A, "book A");
  put(cacheOf(BOOK_A), "cache A");
  put(ownerOf(BOOK_A), R"({"h":"another"})");
  put(marksOf(BOOK_A), FILED);
  openBook(BOOK_A);
  ASSERT_TRUE(addMark(BOOK_A, "/mine"));
  planMove(BOOK_A, BOOK_B);
  renameBook(BOOK_A, BOOK_B);
  fakeSd::readFails.insert(BOOK_B);
  bookMove::settle();
  fakeSd::readFails.clear();
  ASSERT_TRUE(has(NOTE));
  bookMove::settle();
  EXPECT_FALSE(has(NOTE));
  openBook(BOOK_B);
  EXPECT_EQ(xpaths(BOOK_B), "/mine");
  EXPECT_EQ(get(marksOf(BOOK_A)), FILED);
}
// The highlights' owner is noted like the bookmarks'.
void openWithClips(const std::string& book, const std::string& title = "Title") {
  bookOwner::claim(ClippingStore::storePath(book), book, title, "Author");
}

TEST_F(StoreRecovery, HighlightsFromBeforeOwnerFilesLoadAndStayAsTheyWere) {
  card({});
  put(BOOK_A, "book A");
  ASSERT_TRUE(highlight(BOOK_A, "one"));
  const std::string before = get(clipsOf(BOOK_A));
  openWithClips(BOOK_A);
  EXPECT_EQ(highlights(BOOK_A), "one");
  EXPECT_EQ(get(clipsOf(BOOK_A)), before);
}

TEST_F(StoreRecovery, AnotherBookUnderTheSameNameGetsItsOwnHighlights) {
  card({});
  put(BOOK_A, "book A");
  openWithClips(BOOK_A);
  ASSERT_TRUE(highlight(BOOK_A, "one"));
  const std::string first = get(clipsOf(BOOK_A));
  replaceBook(BOOK_A, "book B");
  openWithClips(BOOK_A, "Other");
  EXPECT_EQ(highlights(BOOK_A), "");
  ASSERT_TRUE(highlight(BOOK_A, "two"));
  EXPECT_EQ(highlights(BOOK_A), "two");
  EXPECT_EQ(get(clipsOf(BOOK_A)), first);
  replaceBook(BOOK_A, "book A");
  openWithClips(BOOK_A);
  EXPECT_EQ(highlights(BOOK_A), "one");
}

TEST_F(StoreRecovery, ATextKeepsItsHighlightsBesideAnEpub) {
  card({});
  put("/A.txt", "a text");
  ASSERT_TRUE(highlight("/A.txt", "one"));
  put(BOOK_A, "book A");
  EXPECT_EQ(highlights("/A.txt"), "one");
}

TEST_F(StoreRecovery, DeletingABookRemovesOnlyItsOwnHighlights) {
  for (const bool second : {false, true}) {
    SCOPED_TRACE(second);
    card({});
    put(BOOK_A, "book A");
    openWithClips(BOOK_A);
    ASSERT_TRUE(highlight(BOOK_A, "one"));
    const std::string first = get(clipsOf(BOOK_A));
    // Another book under the name, deleted before or after it was opened.
    replaceBook(BOOK_A, "book B");
    std::string own;
    if (second) {
      openWithClips(BOOK_A, "Other");
      ASSERT_TRUE(highlight(BOOK_A, "two"));
      own = bookOwner::secondFile(clipsOf(BOOK_A), BOOK_A);
      ASSERT_TRUE(has(own));
    }
    ASSERT_TRUE(removeBookFile(BOOK_A));
    EXPECT_EQ(get(clipsOf(BOOK_A)), first);
    if (second) EXPECT_FALSE(has(own));
    put(BOOK_A, "book A");
    ASSERT_TRUE(removeBookFile(BOOK_A));
    EXPECT_FALSE(has(clipsOf(BOOK_A)));
  }
}

TEST_F(StoreRecovery, ABookOrOwnerFileThatCannotBeReadChangesNoHighlights) {
  for (const bool ownerFails : {true, false}) {
    SCOPED_TRACE(ownerFails);
    reboot();
    card({});
    put(BOOK_A, "book A");
    openWithClips(BOOK_A);
    ASSERT_TRUE(highlight(BOOK_A, "one"));
    // Not a store's file: what an empty store name would be taken to own.
    put(".deleted", "other");
    const auto before = fakeSd::names;
    fakeSd::readFails.insert(ownerFails ? clipsOf(BOOK_A) + ".id" : std::string(BOOK_A));
    openWithClips(BOOK_A, "New");
    EXPECT_EQ(highlights(BOOK_A), "unreadable");
    EXPECT_FALSE(highlight(BOOK_A, "two"));
    EXPECT_FALSE(ClippingStore::moveBook(BOOK_A, BOOK_B));
    EXPECT_EQ(fakeSd::names, before);
    // The book itself can still be deleted; its highlights stay.
    ASSERT_TRUE(removeBookFile(BOOK_A));
    fakeSd::readFails.clear();
    EXPECT_TRUE(has(clipsOf(BOOK_A)));
    EXPECT_TRUE(has(".deleted"));
  }
}

TEST_F(StoreRecovery, ARenameOntoADeletedBooksNameLeavesItsHighlightsBehind) {
  card({});
  put(BOOK_B, "book B");
  openWithClips(BOOK_B, "Theirs");
  ASSERT_TRUE(highlight(BOOK_B, "theirs"));
  put(BOOK_A, "book A");
  openWithClips(BOOK_A);
  const std::string theirs = get(clipsOf(BOOK_B));
  // Only the book goes, as over USB.
  ASSERT_TRUE(Storage.remove(BOOK_B));
  ASSERT_TRUE(highlight(BOOK_A, "one"));
  ASSERT_TRUE(ClippingStore::moveBook(BOOK_A, BOOK_B));
  EXPECT_EQ(highlights(BOOK_B), "one");
  EXPECT_EQ(get(clipsOf(BOOK_B)), theirs);
  // And on to a third name, from its second file.
  ASSERT_TRUE(ClippingStore::moveBook(BOOK_B, BOOK_C));
  openWithClips(BOOK_C);
  EXPECT_EQ(highlights(BOOK_C), "one");
  EXPECT_EQ(get(clipsOf(BOOK_B)), theirs);
}

// An owner file that names no book counts as none.
TEST_F(StoreRecovery, AnOwnerFileWithoutAnIdSaysNothing) {
  card({});
  put(BOOK_A, "book A");
  put(marksOf(BOOK_A), FILED);
  put(ownerOf(BOOK_A), "{}");
  EXPECT_EQ(xpaths(BOOK_A), "/a");
}

// A cut save can leave only the backup, which is the book's data all the same.
TEST_F(StoreRecovery, ABackupAloneIsNotTakenByAnotherBook) {
  card({});
  put(BOOK_A, "book A");
  openBook(BOOK_A);
  put(marksOf(BOOK_A) + ".bak", FILED);
  replaceBook(BOOK_A, "book B");
  openBook(BOOK_A, "Other");
  EXPECT_EQ(xpaths(BOOK_A), "");
}

TEST_F(StoreRecovery, ANameWithNothingUnderItGoesToTheBookThatIsOpened) {
  card({});
  put(BOOK_A, "book A");
  openBook(BOOK_A);
  replaceBook(BOOK_A, "book B");
  openBook(BOOK_A, "Other");
  ASSERT_TRUE(addMark(BOOK_A, "/b"));
  EXPECT_TRUE(has(marksOf(BOOK_A)));
}

// X.epub and X.txt share a name: the same title does not make one an edition of the other.
TEST_F(StoreRecovery, ATextIsNotAnEditionOfAnEpubNorTheReverse) {
  for (const bool epubFirst : {true, false}) {
    SCOPED_TRACE(epubFirst);
    const char* first = epubFirst ? BOOK_A : "/A.txt";
    const char* second = epubFirst ? "/A.txt" : BOOK_A;
    card({});
    put(first, "first");
    openBook(first);
    ASSERT_TRUE(addMark(first, "/a"));
    ASSERT_TRUE(Storage.remove(first));
    put(second, "second");
    openBook(second);
    EXPECT_EQ(xpaths(second), "");
  }
}

// An owner file left without data is another book's until a book is opened there.
TEST_F(StoreRecovery, AnOwnerFileWithNothingUnderItIsHandedOverByAnOpenOnly) {
  card({});
  put(BOOK_A, "book A");
  openBook(BOOK_A, "Theirs");
  const std::string owner = get(ownerOf(BOOK_A));
  replaceBook(BOOK_A, "book B");
  // Nothing was noted for this book, as when the write at its open failed.
  ASSERT_TRUE(addMark(BOOK_A, "/b"));
  EXPECT_FALSE(has(marksOf(BOOK_A)));
  EXPECT_EQ(get(ownerOf(BOOK_A)), owner);
  openBook(BOOK_A);
  EXPECT_EQ(xpaths(BOOK_A), "/b");
}

// The list and whether it may be saved back come from one answer about whose it is.
TEST_F(StoreRecovery, ALoadThatCannotTellTheOwnerSaysNotToSaveBack) {
  card({});
  put(BOOK_A, "book A");
  openBook(BOOK_A);
  ASSERT_TRUE(addMark(BOOK_A, "/a"));
  std::vector<BookmarkEntry> list;
  bool canSaveAfter = true;
  fakeSd::readFails.insert(BOOK_A);
  EXPECT_FALSE(BookmarkFile::load(BOOK_A, list, nullptr, &canSaveAfter));
  EXPECT_FALSE(canSaveAfter);
  fakeSd::readFails.clear();
  EXPECT_TRUE(BookmarkFile::load(BOOK_A, list, nullptr, &canSaveAfter));
  EXPECT_TRUE(canSaveAfter);
}
TEST_F(StoreRecovery, ABookPutAtARenamedBooksPathBeforeItIsOpenedGetsNoHighlights) {
  card({});
  put(BOOK_A, "book A");
  ASSERT_TRUE(highlight(BOOK_A, "one"));
  ASSERT_TRUE(ClippingStore::moveBook(BOOK_A, BOOK_B));
  replaceBook(BOOK_B, "another book");
  openWithClips(BOOK_B);
  EXPECT_EQ(highlights(BOOK_B), "");
}

TEST_F(StoreRecovery, ANoteForASecondBooksHighlightsWaitsForTheBookToBeRead) {
  card({});
  put(BOOK_A, "book A");
  put(clipsOf(BOOK_A) + ".id", R"({"h":"another"})");
  put(clipsOf(BOOK_A), "theirs");
  openWithClips(BOOK_A);
  ASSERT_TRUE(highlight(BOOK_A, "mine"));
  planMove(BOOK_A, BOOK_B);
  ASSERT_TRUE(ClippingStore::moveBook(BOOK_A, BOOK_B));
  // The book's own rename done, one highlight file still to be brought over at the start.
  const std::string from = bookOwner::secondFile(clipsOf(BOOK_A), BOOK_B);
  ASSERT_TRUE(Storage.rename(clipsOf(BOOK_B).c_str(), from.c_str()));
  fakeSd::readFails.insert(BOOK_B);
  bookMove::settle();
  fakeSd::readFails.clear();
  ASSERT_TRUE(has(NOTE));
  bookMove::settle();
  EXPECT_FALSE(has(NOTE));
  EXPECT_EQ(highlights(BOOK_B), "mine");
  EXPECT_EQ(get(clipsOf(BOOK_A)), "theirs");
}
// Cut anywhere in a delete: the other book's files are as they were, and a book put at the path afterwards gets
// neither the other's nor the deleted one's.
TEST_F(StoreRecovery, ADeleteCutAtAnyStepGivesNothingToTheNextBook) {
  for (const bool second : {false, true}) {
    for (const bool inside : {false, true}) {
      for (unsigned i = 1;; ++i) {
        SCOPED_TRACE(std::to_string(second) + " cut " + std::to_string(i) + (inside ? " inside" : " after"));
        reboot();
        card({});
        put(BOOK_A, "book A");
        put(marksOf(BOOK_A), FILED);
        openWithClips(BOOK_A);
        ASSERT_TRUE(highlight(BOOK_A, "first"));
        std::string marksBefore = get(marksOf(BOOK_A)), clipsBefore = get(clipsOf(BOOK_A));
        if (second) {
          openBook(BOOK_A);
          replaceBook(BOOK_A, "book B");
          openBook(BOOK_A, "Other");
          openWithClips(BOOK_A, "Other");
          ASSERT_TRUE(addMark(BOOK_A, "/b"));
          ASSERT_TRUE(highlight(BOOK_A, "second"));
        }
        (inside ? fakeSd::cutInside : fakeSd::cutAfter) = fakeSd::mutation + i;
        bool wasCut = false;
        try {
          removeBookFile(BOOK_A);
        } catch (const fakeSd::PowerCut&) {
          wasCut = true;
        }
        reboot();
        writeOtherFiles();
        if (second) {
          EXPECT_EQ(get(clipsOf(BOOK_A)), clipsBefore);
        }
        EXPECT_EQ(get(marksOf(BOOK_A)), marksBefore);
        // A cut inside the removal of the book may leave it: then it is as it was.
        if (!has(BOOK_A)) {
          put(BOOK_A, "book C");
          openBook(BOOK_A, "Third");
          openWithClips(BOOK_A, "Third");
          EXPECT_EQ(xpaths(BOOK_A), "");
          EXPECT_EQ(highlights(BOOK_A), "");
        }
        if (!wasCut || ::testing::Test::HasFailure()) break;
      }
    }
  }
}
}  // namespace
