"""A bookmark list that could not be read when the book opened is read again before it is changed.

The reader activity has no host harness: this checks the source. BookmarkFile's own refusal to save is
tested in store_recovery.
Run: python3 test/test_bookmark_reload.py
"""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
reader = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()


def body(name: str) -> str:
    start = reader.index(f"EpubReaderActivity::{name}(")
    return reader[start : reader.index("\n}\n", start)]


assert "cachedBookmarks, nullptr, &bookmarksRead);" in body("loadCachedBookmarks")
add = body("addBookmark")
change = add.index("cachedBookmarks.erase(")
assert "if (!bookmarksRead) {" in add[:change], "no second try before the list is changed"
assert add.index("loadCachedBookmarks();") < change
assert "if (!bookmarksRead || currentPageBookmarked) {" in add[:change], "the late list is changed anyway"
print("bookmarks: a failed load is tried again before a change")
