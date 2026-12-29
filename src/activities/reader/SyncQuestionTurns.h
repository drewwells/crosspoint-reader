#pragma once

#include <cstdint>

// What the automatic page turn does on one pass of the reader's loop.
enum class AutoTurnPass {
  ReadInput,  // nothing is due
  Restart,    // the page is being drawn: start the interval over and end the pass
  Turn,
};

// While the reading-place question is open nothing turns by itself. The time of the last turn is left
// alone then: it also spaces hand turns, which go on working.
constexpr AutoTurnPass autoTurnPass(const bool questionOpen, const bool rendering, const unsigned long msSinceTurn,
                                    const unsigned long interval) {
  if (questionOpen) return AutoTurnPass::ReadInput;
  if (rendering) return AutoTurnPass::Restart;
  return msSinceTurn >= interval ? AutoTurnPass::Turn : AutoTurnPass::ReadInput;
}

// Once the question is gone the automatic turn waits a full interval again. Turns still queued at a jump
// to the synced place were meant for the page left behind.
constexpr void turnsAfterQuestion(const bool jumped, const unsigned long nowMs, unsigned long& lastTurnMs,
                                  int8_t& pendingTurns) {
  lastTurnMs = nowMs;
  if (jumped) pendingTurns = 0;
}
