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
  fakeSd::mutation = fakeSd::cutAfter = fakeSd::failMutation = fakeSd::openWriters = 0;
  fakeSd::renameFailures.clear();
  fakeSd::removeFailures.clear();
}

bool has(const char* path) { return fakeSd::files.count(path) != 0; }

class StoreRecovery : public ::testing::Test {
 protected:
  void SetUp() override {
    static const bool mounted = Storage.card.begin();
    ASSERT_TRUE(mounted);
    reboot();
    fakeSd::filesMode = true;
    fakeSd::files.clear();
  }
};

TEST_F(StoreRecovery, BackupAloneIsLoadedAndSurvivesTheNextSave) {
  fakeSd::files = {{BAK, OLD}, {TMP, NEW}};
  EXPECT_EQ(load(), 1);
  EXPECT_EQ(fakeSd::files.at(PATH), OLD);
  ASSERT_TRUE(Store::getInstance().saveToFile());
  EXPECT_EQ(load(), 1);
}

TEST_F(StoreRecovery, PowerCutAtEveryStepOfASaveKeepsOldOrNew) {
  fakeSd::files = {{PATH, OLD}};
  ASSERT_TRUE(save(2));
  const unsigned steps = fakeSd::mutation;
  for (unsigned cut = 1; cut <= steps; ++cut) {
    SCOPED_TRACE(cut);
    reboot();
    fakeSd::files = {{PATH, OLD}};
    fakeSd::cutAfter = cut;
    EXPECT_THROW(save(2), unsigned);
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
    fakeSd::files = {{BAK, OLD}};
    if (damagedMain) fakeSd::files[PATH] = "{";
    reboot();
    EXPECT_EQ(load(), 1);
    const unsigned steps = fakeSd::mutation;
    for (unsigned cut = 1; cut <= steps; ++cut) {
      SCOPED_TRACE(cut);
      fakeSd::files = {{BAK, OLD}};
      if (damagedMain) fakeSd::files[PATH] = "{";
      reboot();
      fakeSd::cutAfter = cut;
      EXPECT_THROW(load(), unsigned);
      reboot();
      EXPECT_EQ(load(), 1);
    }
  }
}

TEST_F(StoreRecovery, BackupIsReadWhenItCannotBeRenamed) {
  fakeSd::files = {{BAK, OLD}};
  fakeSd::renameFailures = {{BAK, PATH}};
  EXPECT_EQ(load(), 1);
  EXPECT_EQ(fakeSd::files.at(BAK), OLD);
}

TEST_F(StoreRecovery, GoodMainWinsOverStaleBackupAndTemporary) {
  fakeSd::files = {{PATH, NEW}, {BAK, OLD}, {TMP, "{"}};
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
    fakeSd::files = {{PATH, broken}, {BAK, OLD}};
    EXPECT_EQ(load(), 1);
    EXPECT_EQ(fakeSd::files.at(PATH), OLD);
  }
}

TEST_F(StoreRecovery, DamagedBackupReplacesNothing) {
  fakeSd::files = {{PATH, "{"}, {BAK, "also not"}};
  EXPECT_EQ(load(), 0);
  EXPECT_EQ(fakeSd::files.at(PATH), "{");
  EXPECT_EQ(fakeSd::files.at(BAK), "also not");
}

TEST_F(StoreRecovery, AFileTooLargeToReadIsNotTakenForDamaged) {
  const std::string large(50001, ' ');
  fakeSd::files = {{PATH, large}, {BAK, OLD}};
  EXPECT_EQ(load(), 0);
  EXPECT_EQ(fakeSd::files.at(PATH), large);
  EXPECT_TRUE(has(BAK));
}

TEST_F(StoreRecovery, ResetAndRemovedStoresStayThatWay) {
  fakeSd::files = {{PATH, OLD}};
  ASSERT_TRUE(save(0));  // reset to the default
  EXPECT_EQ(load(), 0);
  fakeSd::files = {{PATH, NEW}, {BAK, OLD}};
  EXPECT_EQ(load(), 2);
  fakeSd::files.erase(PATH);
  EXPECT_EQ(load(), 0);
  EXPECT_FALSE(has(PATH));
}
}  // namespace
