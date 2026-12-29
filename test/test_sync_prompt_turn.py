"""Only an answer closes the reading-place question: turning the page leaves it up.

A turn that answered "stay" let the reader's place replace the server's, with no way back to it.
Run: python3 test/test_sync_prompt_turn.py
"""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
reader = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()


def body(name: str) -> str:
    start = reader.index(f"EpubReaderActivity::{name}(")
    return reader[start : reader.index("\n}\n", start)]


assert "closeSyncOffer" not in body("noteUserMove"), "a page turn answers the question"
# The answers: Back stays, Confirm or a tap on the question goes. Nothing else closes it.
assert reader.count("closeSyncOffer(false);") == 1
assert "Button::Back" in reader[reader.index("closeSyncOffer(false);") - 250 : reader.index("closeSyncOffer(false);")]
# The open question holds the automatic turn through autoTurnPass (test/sync_question_turns), not by
# restarting the interval, which also holds hand turns back.
assert "autoTurnPass(syncOffer.has_value()," in body("loop")
assert "if (syncOffer) lastPageTurnTime" not in reader
assert "turnsAfterQuestion(accept," in body("closeSyncOffer")
assert "turnsAfterQuestion(false," in body("handleSyncPlace")
# Answerable only while on screen: a pass that did not draw it (end of book, an error) disarms it.
render = body("render")
assert render.index("syncPromptDrawn = false;") < render.index("ReaderActivity::render(std::move")
assert render.rstrip().endswith("syncPromptShown = syncPromptDrawn;"), "a pass can leave it armed unseen"
assert "return;" not in render, "a pass can leave it armed unseen"
assert reader.count("syncPromptShown = true") == 0
assert "syncPromptDrawn = true;" in body("renderBook")
print("sync prompt: a page turn is no answer, and it is answered only on screen")
