#include <gtest/gtest.h>

#include "PlaceSync.h"
#include "activities/reader/QueuedTurns.h"
#include "activities/reader/SyncQuestionTurns.h"

namespace {

enum class Key { None, Next, Back, Go };

constexpr unsigned long DRAW_MS = 600;
constexpr unsigned long TURN_GAP_MS = 200;  // as in the reader's loop
constexpr unsigned long INTERVAL_MS = 10000;
constexpr int SYNCED_PAGE = 40;

// The parts of EpubReaderActivity::loop() that turn pages and answer the question, in its order, over the
// same helpers. A turn draws for DRAW_MS.
struct Reader {
  bool autoTurn = true;
  bool question = false;
  int page = 1;
  unsigned long now = 100000;
  unsigned long lastTurn = 100000;
  unsigned long drawnAt = 100000;
  int8_t pending = 0;
  bool shown = false;  // the question has been painted, and stays so while later pages are drawn
  placesync::PromptGate gate;

  bool drawing() const { return now < drawnAt; }
  void draw() { drawnAt = now + DRAW_MS; }

  void turn(const int by) {
    page += by;
    lastTurn = now;
    draw();
  }

  void ask() {
    question = true;
    shown = false;
    gate.reset();
    draw();
  }

  void close(const bool accept) {
    question = false;
    gate.reset();
    turnsAfterQuestion(accept, now, lastTurn, pending);
    if (accept) page = SYNCED_PAGE;
    draw();
  }

  void loop(const Key key) {
    if (question) {
      shown = shown || !drawing();
      if (gate.poll(now, shown, key == Key::None && pending == 0) && (key == Key::Back || key == Key::Go)) {
        close(key == Key::Go);
        return;
      }
    }
    if (autoTurn) {
      if (key == Key::Back || key == Key::Go) {
        autoTurn = false;
        return;
      }
      switch (autoTurnPass(question, drawing(), now - lastTurn, INTERVAL_MS)) {
        case AutoTurnPass::Restart:
          lastTurn = now;
          return;
        case AutoTurnPass::Turn:
          turn(1);
          return;
        case AutoTurnPass::ReadInput:
          break;
      }
    }
    const bool guard = drawing() || now - lastTurn < TURN_GAP_MS;
    if (pending != 0 && !guard) {
      turn(pending);
      pending = 0;
      return;
    }
    if (key != Key::Next) return;
    if (guard) {
      pending = queueTurn(pending, true);
    } else {
      turn(1);
    }
  }

  void wait(const unsigned long ms) {
    for (const unsigned long end = now + ms; now < end; now += 10) loop(Key::None);
  }
  void press(const Key key) {
    loop(key);
    now += 10;
  }
};

TEST(SyncQuestionTurns, NothingTurnsByItselfWhileTheQuestionIsOpen) {
  for (const unsigned long since : {0UL, INTERVAL_MS, 100 * INTERVAL_MS}) {
    EXPECT_EQ(autoTurnPass(true, false, since, INTERVAL_MS), AutoTurnPass::ReadInput);
    EXPECT_EQ(autoTurnPass(true, true, since, INTERVAL_MS), AutoTurnPass::ReadInput);
  }
  Reader reader;
  reader.ask();
  reader.wait(10 * INTERVAL_MS);
  EXPECT_EQ(reader.page, 1);
}

TEST(SyncQuestionTurns, WithNoQuestionTheIntervalIsAsBefore) {
  EXPECT_EQ(autoTurnPass(false, true, INTERVAL_MS, INTERVAL_MS), AutoTurnPass::Restart);
  EXPECT_EQ(autoTurnPass(false, true, 0, INTERVAL_MS), AutoTurnPass::Restart);
  EXPECT_EQ(autoTurnPass(false, false, INTERVAL_MS - 1, INTERVAL_MS), AutoTurnPass::ReadInput);
  EXPECT_EQ(autoTurnPass(false, false, INTERVAL_MS, INTERVAL_MS), AutoTurnPass::Turn);
}

TEST(SyncQuestionTurns, HandTurnsApplyWithTheQuestionOpen) {
  Reader reader;
  reader.ask();
  reader.wait(2000);
  reader.press(Key::Next);
  EXPECT_EQ(reader.page, 2);
  // One made while that page draws follows it.
  reader.press(Key::Next);
  reader.wait(DRAW_MS);
  EXPECT_EQ(reader.page, 3);
  EXPECT_EQ(reader.pending, 0);
  EXPECT_TRUE(reader.question);
}

TEST(SyncQuestionTurns, WithTheAutomaticTurnOnAHandPressTurnsOnePageAtOnceAndLeavesNothingQueued) {
  Reader reader;
  ASSERT_TRUE(reader.autoTurn);
  reader.ask();
  reader.wait(2000);
  reader.press(Key::Next);
  EXPECT_EQ(reader.page, 2);  // on the press's own pass
  EXPECT_EQ(reader.pending, 0);
  reader.wait(2000);
  EXPECT_EQ(reader.page, 2);
  reader.press(Key::Back);
  EXPECT_FALSE(reader.question);
  EXPECT_EQ(reader.pending, 0);
  reader.wait(INTERVAL_MS / 2);
  EXPECT_EQ(reader.page, 2);
}

TEST(SyncQuestionTurns, BackStaysRightAfterAHandTurnAndNothingJumpsAfterwards) {
  Reader reader;
  reader.ask();
  reader.wait(2000);
  reader.press(Key::Next);
  reader.wait(DRAW_MS);
  EXPECT_EQ(reader.page, 2);
  reader.press(Key::Back);
  EXPECT_FALSE(reader.question);
  EXPECT_TRUE(reader.autoTurn);
  reader.wait(INTERVAL_MS / 2);
  EXPECT_EQ(reader.page, 2);
}

TEST(SyncQuestionTurns, GoingToTheSyncedPlaceDropsTurnsStillQueued) {
  Reader reader;
  reader.ask();
  reader.wait(2000);
  reader.press(Key::Next);
  reader.press(Key::Next);  // queued: the first is still drawing
  ASSERT_NE(reader.pending, 0);
  reader.press(Key::Go);
  EXPECT_FALSE(reader.question);
  reader.wait(INTERVAL_MS / 2);
  EXPECT_EQ(reader.page, SYNCED_PAGE);
}

TEST(SyncQuestionTurns, AfterEitherAnswerTheAutomaticTurnWaitsAFullInterval) {
  for (const Key answer : {Key::Back, Key::Go}) {
    Reader reader;
    reader.ask();
    reader.wait(3 * INTERVAL_MS);
    reader.press(answer);
    ASSERT_FALSE(reader.question);
    const int page = reader.page;
    // Until the render task has taken its lock, only the restart at the answer holds the automatic turn.
    reader.drawnAt = reader.now;
    reader.press(Key::None);
    EXPECT_EQ(reader.page, page);
    reader.wait(INTERVAL_MS - 100);
    EXPECT_EQ(reader.page, page);
    reader.wait(DRAW_MS + 200);
    EXPECT_EQ(reader.page, page + 1);
  }
}

TEST(SyncQuestionTurns, APressAsTheQuestionAppearsLeavesItAnswerable) {
  Reader reader;
  reader.ask();
  reader.press(Key::Next);  // the question is still being drawn
  ASSERT_NE(reader.pending, 0);
  reader.wait(2000);
  EXPECT_EQ(reader.pending, 0);
  EXPECT_TRUE(reader.gate.armed());
  reader.press(Key::Back);
  EXPECT_FALSE(reader.question);
}

}  // namespace
