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
        self.assertLess(rename.index("bookMove::plan("), rename.index("const std::string oldBookmarkPath = "))
        self.assertLess(
            rename.index("BookmarkFile::handOver(oldPath, newPath, oldBookmarkPath, newBookmarkPath, oldPath)"),
            rename.index("moveDocFile(oldBookmarkPath"),
        )
        self.assertIn("rollBackBookmarks(oldBookmarkPath, newBookmarkPath, bookmarksMoved, targetHadBookmarks);", rename)
        back = body("activities/home/FileBrowserActivity.cpp", "void rollBackBookmarks(")
        self.assertIn("moveDocFile(newPath, oldPath, restored, keep)", back)

    def test_rename_moves_no_bookmarks_it_cannot_name(self):
        rename = body("activities/home/FileBrowserActivity.cpp", "void FileBrowserActivity::renameSelectedFile(")
        self.assertIn(
            "hasBookmarks ? bookOwner::file(BookmarkUtil::getBookmarkPath(newPath), newPath, oldPath)", rename
        )
        check = rename.index("if (hasBookmarks && (oldBookmarkPath.empty() || newBookmarkPath.empty())) {")
        self.assertLess(check, rename.index("moveStatePath("))

    def test_move_to_read_folder_does_the_same(self):
        move = body("activities/reader/EpubReaderActivity.cpp", "void moveFinishedBookToReadFolder(")
        key = move.index('newCachePath = Epub::makeCachePath(dstPath, "/.crosspoint", srcPath);')
        first = move.index("bookMove::plan(srcPath, dstPath, true, oldCachePath, newCachePath);")
        self.assertLess(key, first)
        self.assertLess(first, move.index("ClippingStore::moveBook("))
        # The names are asked for while the book is still where it was.
        self.assertLess(move.index('bookOwner::file(BookmarkUtil::getBookmarkPath(dstPath), dstPath, srcPath)'), move.index("ClippingStore::moveBook("))
        after = move[first:]
        self.assertEqual(after.count("return;") + 1, after.count("bookMove::settle();"))
        self.assertLess(move.index("moveDocFile(oldBookmarkPath"), move.rindex("bookMove::settle();"))
        # The book is at dstPath by now, and that is where it is read from.
        self.assertIn("BookmarkFile::handOver(srcPath, dstPath, oldBookmarkPath, newBookmarkPath, dstPath);", move)
        self.assertIn("if (bool moved; oldBookmarkPath.empty() || newBookmarkPath.empty() ||", move)
        self.assertLess(move.index("BookmarkFile::handOver(srcPath, dstPath,"), move.index("moveDocFile(oldBookmarkPath"))

    def test_a_book_is_noted_as_owner_before_its_bookmarks_and_highlights_are_read(self):
        text = (SRC / "activities/reader/EpubReaderActivity.cpp").read_text()
        claim = text.index("bookOwner::claim(kept, epub->getPath()")
        self.assertIn(
            "{BookmarkUtil::getBookmarkPath(epub->getPath()), ClippingStore::storePath(epub->getPath())}",
            " ".join(text.split()),
        )
        self.assertLess(claim, text.index("loadCachedBookmarks();\n  if (!CLIPPINGS.loadForBook("))

    def test_a_book_is_claimed_with_its_title_then_its_author(self):
        text = " ".join((SRC / "activities/reader/EpubReaderActivity.cpp").read_text().split())
        self.assertIn("epub->getPath(), epub->getTitle(), epub->getAuthor());", text[text.index("bookOwner::claim(") :])


if __name__ == "__main__":
    unittest.main()
