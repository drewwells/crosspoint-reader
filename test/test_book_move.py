#!/usr/bin/env python3
"""Source checks: the callers of bookMove have no host harness. Run: python3 test/test_book_move.py"""

import unittest
from pathlib import Path

SRC = Path(__file__).resolve().parent.parent / "src"


def body(file, start):
    """The function from `start` to its closing brace, on one line so that wrapping does not matter."""
    text = (SRC / file).read_text()
    begin = text.index(start)
    return " ".join(text[begin : text.index("\n}\n", begin)].split())


class BookMoveCallers(unittest.TestCase):
    def test_boot_settles_after_the_card_is_up_and_before_anything_opens_a_book(self):
        setup = body("main.cpp", "void setup() {")
        settle = setup.index("bookMove::settle();")
        self.assertLess(setup.index("Storage.begin()"), settle)
        self.assertLess(settle, setup.index("APP_STATE.loadFromFile();"))

    def test_rename_notes_the_move_first_and_settles_on_every_way_out(self):
        rename = body("activities/home/FileBrowserActivity.cpp", "void FileBrowserActivity::renameSelectedFile(")
        first = rename.index("bookMove::plan(oldPath, newPath, hasBookmarks, oldCachePath, newCachePath);")
        self.assertLess(first, rename.index("moveStatePath("))
        after = rename[first:]
        self.assertEqual(after.count("return;") + 1, after.count("bookMove::settle();"))

    def test_rename_rolled_back_keeps_bookmarks_the_target_had(self):
        rename = body("activities/home/FileBrowserActivity.cpp", "void FileBrowserActivity::renameSelectedFile(")
        had = rename.index("targetHadBookmarks = hasBookmarks && PersistableStoreBase::docFileExists(newBookmarkPath);")
        self.assertLess(had, rename.index("moveDocFile(oldBookmarkPath, newBookmarkPath"))
        self.assertIn("rollBackBookmarks(oldBookmarkPath, newBookmarkPath, bookmarksMoved, targetHadBookmarks);", rename)
        back = body("activities/home/FileBrowserActivity.cpp", "void rollBackBookmarks(")
        self.assertIn("moveDocFile(newPath, oldPath, restored, keep)", back)

    def test_move_to_read_folder_does_the_same(self):
        move = body("activities/reader/EpubReaderActivity.cpp", "void moveFinishedBookToReadFolder(")
        key = move.index('newCachePath = Epub::makeCachePath(dstPath, "/.crosspoint", srcPath);')
        first = move.index("bookMove::plan(srcPath, dstPath, true, oldCachePath, newCachePath);")
        self.assertLess(key, first)
        self.assertLess(first, move.index("ClippingStore::moveBook("))
        after = move[first:]
        self.assertEqual(after.count("return;") + 1, after.count("bookMove::settle();"))
        self.assertLess(move.index("moveDocFile(oldBookmarkPath"), move.rindex("bookMove::settle();"))


if __name__ == "__main__":
    unittest.main()
