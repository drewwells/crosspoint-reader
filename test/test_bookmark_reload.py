"""A bookmark list that could not be read when the book opened is read again before it is changed.

The reader activity has no host harness: this checks the source. BookmarkFile's own refusal to save is
tested in store_recovery.
A change that could not be saved leaves the lists as the card has them.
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
failed = add[add.index("if (!BookmarkFile::save(") :]
assert "loadCachedBookmarks();" in failed, "a change that was not saved stays in the list"

screen = (ROOT / "src/activities/reader/EpubReaderBookmarksActivity.cpp").read_text()
delete = screen[screen.index("EpubReaderBookmarksActivity::deleteSelectedBookmark(") :]
delete = delete[: delete.index("\n}\n")]
kept = delete.index("BookmarkEntry removed = std::move(bookmarks[nav.selected]);")
assert kept < delete.index("bookmarks.erase(")
failed = delete[delete.index("if (!BookmarkFile::save(") :]
failed = failed[: failed.index("return;")]
back = failed.index("bookmarks.insert(bookmarks.begin() + nav.selected, std::move(removed));")
assert back < failed.index("rebuildBookmarkRowItems();"), "the row is not shown again"
assert "confirmPopup.show(tr(STR_SAVE_PROGRESS_FAILED)" in failed, "the failed delete is silent"
print("bookmarks: a failed load is tried again, and a failed change is not kept")
