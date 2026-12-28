#include <HalStorage.h>
#include <PersistableStore.h>
#include <gtest/gtest.h>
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
       {Case{"save: file to backup", OLD, nullptr, 3, true}, Case{"recovery: backup to file", nullptr, OLD, 2, false},
        Case{"recovery over a damaged file", "{", OLD, 3, false}}) {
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

// Cut in its second rename, a save leaves the file and .tmp on one chain. The next save truncates .tmp, and
// only the backup's own removal by the SDK's recovery keeps the new content off the chain it then frees.
TEST_F(StoreRecovery, ASaveAfterACutSecondRenameKeepsTheFile) {
  card({{"/filler", "x"}, {"/filler2", "x"}});
  put(PATH, OLD);
  Storage.remove("/filler");
  Storage.remove("/filler2");
  reboot();
  fakeSd::cutInside = 4;
  EXPECT_THROW(save(2), fakeSd::PowerCut);
  reboot();
  ASSERT_EQ(load(), 2);
  ASSERT_TRUE(save(3));
  writeOtherFiles();
  EXPECT_EQ(load(), 3);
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
    EXPECT_EQ(get(withMain ? TO : TO_BAK), OLD);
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
  fakeSd::renameFails = {BAK};
  EXPECT_FALSE(PersistableStoreBase::moveDocFile(PATH, TO, moved));
  EXPECT_FALSE(moved);
  EXPECT_EQ(get(PATH), NEW);
  EXPECT_EQ(get(BAK), OLD);
  EXPECT_FALSE(has(TO));
}

// A save cut in its first rename leaves the file and .bak on one chain, and a move takes both along. Nothing
// may free it at the new path, a second cut during the move included.
TEST_F(StoreRecovery, MovingAFileAfterACutRenameFreesNothing) {
  constexpr char TO[] = "/.crosspoint/moved.json";
  const auto cutSave = [] {
    reboot();
    card({{PATH, OLD}});
    fakeSd::cutInside = 3;
    EXPECT_THROW(save(2), fakeSd::PowerCut);
    reboot();
  };
  const auto readAt = [](const char* path) {
    JsonDocument doc;
    return PersistableStoreBase::readDocFromFile(path, doc) ? doc["v"] | 0 : 0;
  };
  bool moved = false;
  cutSave();
  ASSERT_TRUE(PersistableStoreBase::moveDocFile(PATH, TO, moved));
  const unsigned steps = fakeSd::mutation;
  EXPECT_EQ(readAt(TO), 1);
  writeOtherFiles();
  EXPECT_EQ(readAt(TO), 1);

  for (const bool inside : {false, true}) {
    for (unsigned cut = 1; cut <= steps; ++cut) {
      SCOPED_TRACE(std::to_string(cut) + (inside ? " inside" : " after"));
      cutSave();
      (inside ? fakeSd::cutInside : fakeSd::cutAfter) = cut;
      try {
        PersistableStoreBase::moveDocFile(PATH, TO, moved);
      } catch (const fakeSd::PowerCut&) {
      }
      reboot();
      // Wherever the file is now, loading it must not free it.
      const char* at = has(TO) ? TO : PATH;
      EXPECT_EQ(readAt(at), 1);
      writeOtherFiles();
      EXPECT_EQ(readAt(at), 1);
    }
  }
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
  fakeSd::cutInside = 2;  // the mark is made first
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
  EXPECT_EQ(get(path), two);
  // Loaded again, the list holds the others and may be saved.
  ASSERT_TRUE(BookmarkFile::load(book, list));
  list.push_back({"/c", "", "", 0.5f});
  EXPECT_TRUE(BookmarkFile::save(book, list));
  ASSERT_TRUE(BookmarkFile::load(book, list));
  EXPECT_EQ(list.size(), 3u);
}

TEST_F(StoreRecovery, ABackupThatCannotBeComparedIsKept) {
  card({{PATH, NEW}, {BAK, OLD}});
  fakeSd::readFails = {BAK};
  EXPECT_EQ(load(), 2);
  EXPECT_TRUE(has(BAK));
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
}  // namespace
