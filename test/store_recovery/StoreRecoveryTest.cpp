#include <HalStorage.h>
#include <PersistableStore.h>
#include <gtest/gtest.h>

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

bool otherFilesIntact() {
  for (const auto& entry : fakeSd::names) {
    if (entry.first.rfind("/other", 0) == 0 && get(entry.first) != "other") return false;
  }
  return true;
}

// After whatever happened: the store holds `expected`, saves stick, and no other file is touched.
void expectHealthy(const int expected) {
  EXPECT_EQ(load(), expected);
  writeOtherFiles();
  EXPECT_EQ(load(), expected);
  for (const int next : {3, 4, 4}) {
    ASSERT_TRUE(save(next));
    writeOtherFiles();
    EXPECT_EQ(load(), next);
    EXPECT_TRUE(otherFilesIntact());
  }
}

class StoreRecovery : public ::testing::Test {
 protected:
  void SetUp() override {
    static const bool mounted = Storage.card.begin();
    ASSERT_TRUE(mounted);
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
// The renames of a save are its third and fourth steps, after the temporary is opened and written.
TEST_F(StoreRecovery, PowerCutInsideARenameOfASaveDamagesNothing) {
  for (const unsigned step : {3u, 4u}) {
    for (const bool loadFirst : {true, false}) {
      SCOPED_TRACE(std::to_string(step) + (loadFirst ? " loaded" : " saved unloaded"));
      reboot();
      card({{PATH, OLD}});
      fakeSd::cutInside = step;
      EXPECT_THROW(save(2), fakeSd::PowerCut);
      reboot();
      const int expected = step == 3 ? 1 : 2;
      if (loadFirst) {
        expectHealthy(expected);
      } else {
        writeOtherFiles();
        ASSERT_TRUE(save(3));
        writeOtherFiles();
        EXPECT_EQ(load(), 3);
        EXPECT_TRUE(otherFilesIntact());
      }
    }
  }
}

TEST_F(StoreRecovery, PowerCutInsideTheRecoveryRenameDamagesNothing) {
  for (const bool damagedMain : {false, true}) {
    SCOPED_TRACE(damagedMain);
    reboot();
    card({{BAK, OLD}});
    if (damagedMain) put(PATH, "{");
    fakeSd::cutInside = damagedMain ? 2 : 1;  // the damaged file is removed first
    EXPECT_THROW(load(), fakeSd::PowerCut);
    reboot();
    ASSERT_TRUE(has(PATH) && has(BAK));
    expectHealthy(1);
  }
}

// Every step of the save that follows, the setting aside included, can be cut too.
TEST_F(StoreRecovery, PowerCutInTheSaveAfterACutRenameDamagesNothing) {
  for (const unsigned first : {3u, 4u}) {
    for (unsigned second = 1; second <= 8; ++second) {
      for (const bool inside : {false, true}) {
        SCOPED_TRACE(std::to_string(first) + "/" + std::to_string(second) + (inside ? " inside" : " after"));
        reboot();
        card({{PATH, OLD}});
        fakeSd::cutInside = first;
        EXPECT_THROW(save(2), fakeSd::PowerCut);
        reboot();
        const int before = load();
        (inside ? fakeSd::cutInside : fakeSd::cutAfter) = second;
        bool cut = false;
        try {
          save(3);
        } catch (const fakeSd::PowerCut&) {
          cut = true;
        }
        reboot();
        writeOtherFiles();
        const int loaded = load();
        EXPECT_TRUE(loaded == 3 || (cut && loaded == before)) << loaded;
        expectHealthy(loaded);
      }
    }
  }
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
