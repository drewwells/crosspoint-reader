#include <gtest/gtest.h>

#include "WifiPolicy.h"

using namespace wifipolicy;

namespace {

struct Rig {
  Policy policy;
  Inputs in;
  std::vector<Seen> seen;
  uint32_t now = 1000;

  explicit Rig(const std::vector<Network>& saved = {{"home", "p1"}, {"work", "p2"}, {"cafe", "p3"}},
               const std::string& last = "home") {
    policy.setSaved(saved, last);
    in.mayStart = true;
  }
  void ask() {
    in.user = true;
    in.userRequests++;
  }
  Action step(const uint32_t after = 100) {
    now += after;
    return policy.step(in, now);
  }
  Action scanned(const std::vector<Seen>& found) {
    seen = found;
    in.scan = Scan::Done;
    in.seen = &seen;
    const Action action = step();
    in.scan = Scan::Running;
    in.seen = nullptr;
    return action;
  }
  Action fails() {
    in.link = Link::Failed;
    const Action action = step();
    in.link = Link::Pending;
    return action;
  }
  Action connects() {
    in.link = Link::Up;
    return step();
  }
};

void expectJoin(const Action& action, const char* ssid) {
  ASSERT_EQ(action.op, Op::Join);
  EXPECT_EQ(action.network.ssid, ssid);
}

}  // namespace

TEST(WifiPolicy, StaysOffUntilAsked) {
  Rig rig;
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Off);
}

TEST(WifiPolicy, JoinsLastUsedWithoutScanning) {
  Rig rig;
  rig.ask();
  expectJoin(rig.step(), "home");
  rig.connects();
  EXPECT_EQ(rig.policy.state(), State::Connected);
  EXPECT_EQ(rig.policy.ssid(), "home");
}

TEST(WifiPolicy, ThenVisibleSavedNetworksBySignal) {
  Rig rig;
  rig.ask();
  rig.step();
  EXPECT_EQ(rig.fails().op, Op::Scan);
  expectJoin(rig.scanned({{"cafe", -80}, {"neighbour", -30}, {"work", -60}, {"home", -40}, {"cafe", -50}}), "cafe");
  expectJoin(rig.fails(), "work");
  EXPECT_EQ(rig.fails().op, Op::RadioOff);
  EXPECT_EQ(rig.policy.state(), State::Failed);
}

TEST(WifiPolicy, FirstJoinGetsLongerTimeout) {
  Rig rig;
  rig.ask();
  rig.step();
  EXPECT_EQ(rig.step(FIRST_JOIN_TIMEOUT_MS - 200).op, Op::None);
  EXPECT_EQ(rig.step(200).op, Op::Scan);
  rig.scanned({{"work", -60}, {"cafe", -70}});
  expectJoin(rig.step(NEXT_JOIN_TIMEOUT_MS), "cafe");
}

TEST(WifiPolicy, RetriesWithGrowingWaits) {
  Rig rig({{"home", "p1"}});
  rig.ask();
  rig.step();
  for (const uint32_t wait : {5000u, 15000u, 30000u, 60000u, 120000u, 300000u, 300000u}) {
    EXPECT_EQ(rig.fails().op, Op::Scan);
    EXPECT_EQ(rig.scanned({}).op, Op::RadioOff);
    EXPECT_EQ(rig.step(wait - 200).op, Op::None);
    EXPECT_EQ(rig.policy.state(), State::Failed);
    expectJoin(rig.step(200), "home");
  }
}

TEST(WifiPolicy, NewUserRequestRetriesAtOnce) {
  Rig rig({{"home", "p1"}});
  rig.ask();
  rig.step();
  rig.fails();
  rig.scanned({});
  rig.ask();
  expectJoin(rig.step(), "home");
}

TEST(WifiPolicy, RetriesRefusedScanBeforeGivingUp) {
  Rig rig({{"home", "p1"}, {"work", "p2"}}, "");
  rig.ask();
  EXPECT_EQ(rig.step().op, Op::Scan);
  for (int i = 1; i < SCAN_TRIES; i++) {
    rig.in.scan = Scan::Failed;
    EXPECT_EQ(rig.step().op, Op::None);
    EXPECT_EQ(rig.step(SCAN_RETRY_MS).op, Op::Scan);
  }
  EXPECT_EQ(rig.step().op, Op::RadioOff);
  EXPECT_EQ(rig.policy.state(), State::Failed);
}

TEST(WifiPolicy, ReleaseCancelsJoin) {
  Rig rig;
  rig.ask();
  rig.step();
  rig.in.user = false;
  EXPECT_EQ(rig.step().op, Op::RadioOff);
  EXPECT_EQ(rig.policy.state(), State::Off);
}

TEST(WifiPolicy, TurnsOffAfterIdleTime) {
  Rig rig;
  rig.ask();
  rig.step();
  rig.connects();
  rig.in.user = false;
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.step(IDLE_OFF_MS - 100).op, Op::None);
  EXPECT_EQ(rig.step(100).op, Op::RadioOff);
}

TEST(WifiPolicy, ARequestRestartsTheIdleTime) {
  Rig rig;
  rig.ask();
  rig.step();
  rig.connects();
  rig.in.user = false;
  rig.step();
  rig.step(IDLE_OFF_MS - 1000);
  rig.ask();
  rig.step();
  rig.in.user = false;
  rig.step();
  EXPECT_EQ(rig.step(IDLE_OFF_MS - 100).op, Op::None);
}

TEST(WifiPolicy, GivesAnUnusedLinkToBluetoothAtOnce) {
  Rig rig;
  rig.ask();
  rig.step();
  rig.connects();
  rig.in.preferOff = true;
  EXPECT_EQ(rig.step().op, Op::None);  // still held
  rig.in.user = false;
  EXPECT_EQ(rig.step().op, Op::RadioOff);
}

TEST(WifiPolicy, WaitsWhileTheRadioIsTaken) {
  Rig rig;
  rig.in.blocked = true;
  rig.in.background = true;
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Blocked);
  rig.in.blocked = false;
  rig.in.mayStart = false;
  EXPECT_EQ(rig.step().op, Op::None);
  rig.in.mayStart = true;
  expectJoin(rig.step(), "home");
}

TEST(WifiPolicy, NoBackgroundJoinOnLowBattery) {
  Rig rig;
  rig.in.batteryLow = true;
  rig.in.background = true;
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Blocked);
  rig.ask();
  expectJoin(rig.step(), "home");
}

TEST(WifiPolicy, RejoinsALostLinkAfterAGrace) {
  Rig rig;
  rig.ask();
  rig.step();
  rig.connects();
  rig.in.link = Link::Pending;
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Connecting);
  EXPECT_EQ(rig.step(LINK_LOST_MS).op, Op::Drop);
  expectJoin(rig.step(), "home");
}

TEST(WifiPolicy, PasswordEditedMidJoinStartsOver) {
  Rig rig({{"home", "old"}});
  rig.ask();
  rig.step();
  rig.policy.setSaved({{"home", "new"}}, "home");
  EXPECT_EQ(rig.step().op, Op::Drop);
  const Action action = rig.step();
  expectJoin(action, "home");
  EXPECT_EQ(action.network.password, "new");
}

TEST(WifiPolicy, NetworkForgottenMidJoinIsDropped) {
  Rig rig;
  rig.ask();
  rig.step();
  rig.policy.setSaved({{"work", "p2"}}, "");
  EXPECT_EQ(rig.step().op, Op::Drop);
  expectJoin(rig.step(), "work");
}

TEST(WifiPolicy, ForgettingKeepsAnEstablishedLink) {
  Rig rig;
  rig.ask();
  rig.step();
  rig.connects();
  rig.policy.setSaved({}, "");
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Connected);
}

TEST(WifiPolicy, NothingSavedFails) {
  Rig rig({}, "");
  rig.ask();
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Failed);
}

TEST(WifiPolicy, AdoptsALinkMadeElsewhereAndTurnsAnUnusedRadioOff) {
  Rig rig;
  rig.policy.adopt("typed", rig.now);
  rig.in.link = Link::Up;
  rig.ask();
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Connected);

  Rig cancelled;
  cancelled.policy.adopt("", cancelled.now);
  EXPECT_EQ(cancelled.step().op, Op::RadioOff);
}

TEST(WifiPolicy, SleepScansFirstAndTriesTwoNetworksOnce) {
  Rig rig;
  rig.in.sleeping = true;
  rig.in.sleep = true;
  EXPECT_EQ(rig.step().op, Op::Scan);
  expectJoin(rig.scanned({{"cafe", -40}, {"work", -50}, {"home", -90}}), "home");
  expectJoin(rig.step(SLEEP_JOIN_TIMEOUT_MS), "cafe");
  EXPECT_EQ(rig.step(SLEEP_JOIN_TIMEOUT_MS).op, Op::RadioOff);
  EXPECT_EQ(rig.step(10 * 60 * 1000).op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Failed);
}

TEST(WifiPolicy, SleepTriesAgainAfterAnEarlierFailure) {
  Rig rig({{"home", "p1"}});
  rig.ask();
  rig.step();
  rig.fails();
  rig.scanned({});
  rig.in.sleeping = true;
  rig.in.sleep = true;
  expectJoin(rig.step(), "home");
}

TEST(WifiPolicy, SleepIgnoresOtherRequestsAndKeepsTheLink) {
  Rig off;
  off.in.sleeping = true;
  off.ask();
  EXPECT_EQ(off.step().op, Op::None);

  Rig linked;
  linked.ask();
  linked.step();
  linked.connects();
  linked.in.user = false;
  linked.in.sleeping = true;
  linked.in.preferOff = true;
  EXPECT_EQ(linked.step(IDLE_OFF_MS * 2).op, Op::None);
  EXPECT_EQ(linked.policy.state(), State::Connected);
}

TEST(WifiPolicy, SleepStartingMidJoinLetsItFinish) {
  Rig rig;
  rig.ask();
  rig.step();
  rig.in.sleeping = true;
  EXPECT_EQ(rig.step().op, Op::None);
  rig.in.sleep = true;
  rig.connects();
  EXPECT_EQ(rig.policy.state(), State::Connected);
}

TEST(WifiPolicy, RetryWaitSurvivesADroppedBackgroundRequest) {
  Rig rig({{"home", "p1"}});
  rig.in.background = true;
  uint32_t wait = 0;
  for (const uint32_t next : {5000u, 15000u, 30000u}) {
    if (wait)
      expectJoin(rig.step(wait), "home");
    else
      expectJoin(rig.step(), "home");
    rig.fails();
    EXPECT_EQ(rig.scanned({}).op, Op::RadioOff);
    wait = next;
    rig.in.background = false;
    EXPECT_EQ(rig.step().op, Op::None);
    EXPECT_EQ(rig.policy.state(), State::Off);
    rig.in.background = true;
    EXPECT_EQ(rig.step().op, Op::None);
    EXPECT_EQ(rig.policy.state(), State::Failed);
    EXPECT_FALSE(rig.policy.needsRadio(rig.in, rig.now));
  }
  EXPECT_TRUE(rig.policy.needsRadio(rig.in, rig.now + wait));
  rig.ask();
  EXPECT_TRUE(rig.policy.needsRadio(rig.in, rig.now));
  expectJoin(rig.step(), "home");
}

TEST(WifiPolicy, NeedsNoRadioForWhatCannotStart) {
  Rig rig;
  EXPECT_FALSE(rig.policy.needsRadio(rig.in, rig.now));
  rig.in.background = true;
  EXPECT_TRUE(rig.policy.needsRadio(rig.in, rig.now));
  rig.in.batteryLow = true;
  EXPECT_FALSE(rig.policy.needsRadio(rig.in, rig.now));
  Rig empty({}, "");
  empty.ask();
  EXPECT_FALSE(empty.policy.needsRadio(empty.in, empty.now));
}

TEST(WifiPolicy, ANetworkJoinedElsewhereBecomesLastUsed) {
  Rig rig;
  rig.policy.adopt("work", rig.now);
  EXPECT_EQ(rig.step().op, Op::RadioOff);
  rig.ask();
  expectJoin(rig.step(), "work");
}

TEST(WifiRequests, CountsEachReason) {
  Requests requests;
  Inputs in;
  requests.hold(Reason::User);
  requests.hold(Reason::User);
  requests.hold(Reason::Background);
  requests.drop(Reason::User);
  requests.fill(in);
  EXPECT_TRUE(in.user);
  EXPECT_TRUE(in.background);
  EXPECT_FALSE(in.sleep);
  EXPECT_EQ(in.userRequests, 2u);
  requests.drop(Reason::User);
  requests.drop(Reason::User);  // one too many is harmless
  requests.drop(Reason::Background);
  EXPECT_FALSE(requests.any());
  requests.hold(Reason::Sleep);
  EXPECT_TRUE(requests.anyAutomatic());
}

TEST(WifiRequests, BorrowedRadioComesBackWithTheLastBorrower) {
  Requests requests;
  requests.borrow();
  requests.borrow();
  EXPECT_FALSE(requests.serviceMayDrive(false));
  EXPECT_TRUE(requests.serviceMayDrive(true));
  EXPECT_FALSE(requests.giveBack());
  EXPECT_TRUE(requests.giveBack());
  EXPECT_TRUE(requests.serviceMayDrive(false));
}

TEST(WifiRequests, AYieldKeepsTheRadioOffExceptAtSleep) {
  Requests requests;
  requests.yield();
  EXPECT_TRUE(requests.mustBeOff(false));
  EXPECT_FALSE(requests.mustBeOff(true));
  requests.unyield();
  EXPECT_FALSE(requests.mustBeOff(false));
}

TEST(WifiPolicyOpen, OffSkipsOpenNetworksEverywhere) {
  Rig rig({{"cafe", ""}, {"home", "p1"}}, "cafe");  // the last used one is open
  rig.ask();
  expectJoin(rig.step(), "home");
  EXPECT_EQ(rig.fails().op, Op::Scan);
  EXPECT_EQ(rig.scanned({{"cafe", -30}, {"home", -80}}).op, Op::RadioOff);

  Rig scan({{"cafe", ""}, {"home", "p1"}, {"work", "p2"}}, "cafe");
  scan.in.background = true;
  EXPECT_EQ(scan.step().op, Op::Scan);
  expectJoin(scan.scanned({{"cafe", -30}, {"work", -80}}), "work");

  Rig asleep({{"cafe", ""}, {"home", "p1"}, {"work", "p2"}}, "cafe");
  asleep.in.sleeping = true;
  asleep.in.sleep = true;
  EXPECT_EQ(asleep.step().op, Op::Scan);
  expectJoin(asleep.scanned({{"cafe", -30}, {"work", -80}}), "work");
}

TEST(WifiPolicyOpen, OffFailsWithoutScanningWhenOnlyOpenOnesAreSaved) {
  Rig rig({{"cafe", ""}}, "cafe");
  rig.ask();
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Failed);
}

TEST(WifiPolicyOpen, OnJoinsSavedOpenNetworksLikeTheOthers) {
  Rig rig({{"cafe", ""}, {"home", "p1"}}, "cafe");
  rig.policy.setAutoJoinOpen(true);
  rig.ask();
  expectJoin(rig.step(), "cafe");
  rig.connects();
  EXPECT_TRUE(rig.policy.mayRejoin());

  Rig best({{"cafe", ""}, {"home", "p1"}, {"work", "p2"}}, "");
  best.policy.setAutoJoinOpen(true);
  best.ask();
  best.step();
  expectJoin(best.scanned({{"home", -80}, {"cafe", -30}, {"stranger", -20}}), "cafe");
}

TEST(WifiPolicyOpen, AHandPickedOpenLinkStaysUpAndIsNotRejoined) {
  Rig rig({{"cafe", ""}, {"home", "p1"}}, "home");
  rig.policy.adopt("cafe", rig.now);
  rig.in.link = Link::Up;
  rig.ask();
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Connected);
  // The screen that picked it is done with it.
  rig.in.user = false;
  rig.step();
  rig.step(PICK_GRACE_MS);
  EXPECT_FALSE(rig.policy.mayRejoin());
  rig.in.link = Link::Pending;
  EXPECT_EQ(rig.step().op, Op::Drop);  // no grace for the driver to come back
  rig.ask();
  expectJoin(rig.step(), "home");
}

TEST(WifiPolicyOpen, TurnedOffWhileConnectedKeepsTheLink) {
  Rig rig({{"cafe", ""}}, "cafe");
  rig.policy.setAutoJoinOpen(true);
  rig.ask();
  rig.step();
  rig.connects();
  rig.policy.setAutoJoinOpen(false);
  EXPECT_EQ(rig.step().op, Op::None);
  EXPECT_EQ(rig.policy.state(), State::Connected);
  EXPECT_FALSE(rig.policy.mayRejoin());
  rig.in.link = Link::Pending;
  EXPECT_EQ(rig.step().op, Op::Drop);
  EXPECT_EQ(rig.step().op, Op::RadioOff);
}

TEST(WifiPolicyOpen, TurnedOffMidJoinAbandonsTheOpenNetwork) {
  Rig rig({{"cafe", ""}, {"home", "p1"}}, "cafe");
  rig.policy.setAutoJoinOpen(true);
  rig.ask();
  expectJoin(rig.step(), "cafe");
  rig.policy.setAutoJoinOpen(false);
  EXPECT_EQ(rig.step().op, Op::Drop);
  expectJoin(rig.step(), "home");
}

namespace {
// A network picked by hand on a screen that then keeps its request.
void pickAndHold(Rig& rig, const char* ssid, const char* password) {
  rig.policy.adopt(ssid, rig.now, password);
  rig.ask();
  rig.in.link = Link::Up;
  rig.step();
}

Action dropLink(Rig& rig) {
  rig.in.link = Link::Pending;
  rig.step();
  EXPECT_TRUE(rig.policy.mayRejoin());
  return rig.step(LINK_LOST_MS);
}
}  // namespace

TEST(WifiPolicyPick, UnsavedNetworkIsRejoinedAfterADrop) {
  Rig rig;
  pickAndHold(rig, "guest", "secret");
  EXPECT_EQ(dropLink(rig).op, Op::Drop);
  const Action again = rig.step();
  expectJoin(again, "guest");
  EXPECT_EQ(again.network.password, "secret");
}

TEST(WifiPolicyPick, NeverMovesToAnotherSavedNetworkWhileHeld) {
  Rig rig;
  pickAndHold(rig, "guest", "");
  dropLink(rig);
  expectJoin(rig.step(), "guest");
  EXPECT_EQ(rig.fails().op, Op::RadioOff);
  expectJoin(rig.step(RETRY_MS[0]), "guest");
}

TEST(WifiPolicyPick, WorksWithNoSavedNetworkAtAll) {
  Rig rig({}, "");
  pickAndHold(rig, "guest", "secret");
  dropLink(rig);
  EXPECT_TRUE(rig.policy.needsRadio(rig.in, rig.now));
  expectJoin(rig.step(), "guest");
}

TEST(WifiPolicyPick, SurvivesTheHandOverBetweenScreens) {
  Rig rig;
  pickAndHold(rig, "guest", "secret");
  rig.in.user = false;
  rig.step();
  rig.ask();
  rig.step(PICK_GRACE_MS);
  dropLink(rig);
  expectJoin(rig.step(), "guest");
}

TEST(WifiPolicyPick, EndsWithTheRequest) {
  Rig rig;
  pickAndHold(rig, "guest", "secret");
  rig.in.user = false;
  rig.step();
  rig.step(PICK_GRACE_MS);
  rig.in.link = Link::Pending;
  EXPECT_EQ(rig.step().op, Op::Drop);
  rig.ask();
  EXPECT_EQ(rig.step().op, Op::Scan);  // saved networks only again
}
