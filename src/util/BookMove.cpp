#include "BookMove.h"

#include <ArduinoJson.h>
#include <CutRename.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <PersistableStore.h>

#include <cstring>

#include "../ClippingStore.h"
#include "../network/ProtectedPaths.h"
#include "BookOwner.h"
#include "BookmarkFile.h"
#include "BookmarkUtil.h"

namespace {
constexpr char NOTE[] = "/.crosspoint/bookmove.json";
constexpr char NOTE_BACKUP[] = "/.crosspoint/bookmove.json.bak";

// SDCardManager::readFile() reads no larger file.
constexpr uint64_t READ_LIMIT = 50000;

// The note is a file on the card, which something else may have written: settle() renames and removes only what
// these accept.
bool isBookPath(const std::string& path) {
  if (path.empty() || path.front() != '/') return false;
  const std::string closed = path + '/';
  for (const char* part : {"//", "/./", "/../"}) {
    if (closed.find(part) != std::string::npos) return false;
  }
  return (FsHelpers::hasReflowableBookExtension(path) || FsHelpers::hasXtcExtension(path)) &&
         !protectedpaths::isSensitivePath(path.c_str());
}

// A book's cache folder as Epub and Xtc name it: nothing but digits and '_' after the prefix.
bool isCacheFolder(const std::string& path) {
  for (const char* prefix : {"/.crosspoint/epub_", "/.crosspoint/xtc_", "/.crosspoint/txt_"}) {
    const size_t length = strlen(prefix);
    if (path.compare(0, length, prefix) == 0) {
      return path.size() > length && path.find_first_not_of("0123456789_", length) == std::string::npos;
    }
  }
  return false;
}

// Tells the noted book from another one put at its path later. Not the modification time: on exFAT a rename
// changes it. Empty: the book could not be opened.
std::string bookSize(const std::string& path) {
  HalFile book = Storage.open(path.c_str());
  if (!book) return "";
  return std::to_string(book.fileSize64());
}

void forget() {
  if (!cutRename::park(NOTE)) return;
  // The backup first: left alone, it would be read as the note.
  if (Storage.exists(NOTE_BACKUP)) Storage.remove(NOTE_BACKUP);
  if (Storage.exists(NOTE)) Storage.remove(NOTE);
}
}  // namespace

void bookMove::plan(const std::string& from, const std::string& to, const bool hasBookmarks,
                    const std::string& cacheFrom, const std::string& cacheTo) {
  settle();
  // Noted only if the new place is free for it: settle() moves things back too, and must never take what was
  // already there.
  std::string old, target;
  if (hasBookmarks) {
    old = BookmarkFile::filePath(from);
    target = bookOwner::file(BookmarkUtil::getBookmarkPath(to), to, from);
  }
  const bool bookmarks = !old.empty() && !target.empty() && PersistableStoreBase::docFileExists(old) &&
                         PersistableStoreBase::canMoveDocFile(old, target);
  // The target already holds a copy: moving back must leave that one.
  const bool keep = bookmarks && PersistableStoreBase::docFileExists(target);
  const bool cache = !cacheFrom.empty() && Storage.exists(cacheFrom.c_str()) && !Storage.exists(cacheTo.c_str());
  const std::string clips = bookOwner::file(ClippingStore::storePath(from), from);
  const std::string clipsTarget = bookOwner::file(ClippingStore::storePath(to), to, from);
  const bool highlights = !clips.empty() && !clipsTarget.empty() && ClippingStore::canMoveStores(clips, clipsTarget);
  if (!bookmarks && !cache && !highlights) return;

  JsonDocument doc;
  doc["from"] = from;
  doc["to"] = to;
  doc["size"] = bookSize(from);
  doc["keep"] = keep;
  doc["bookmarks"] = bookmarks;
  // Which of its two names each side uses. No name is noted: settle() works it out from the book it finds.
  doc["secondFrom"] = bookmarks && old != BookmarkUtil::getBookmarkPath(from);
  doc["secondTo"] = bookmarks && target != BookmarkUtil::getBookmarkPath(to);
  doc["highlights"] = highlights;
  doc["secondClipsFrom"] = highlights && clips != ClippingStore::storePath(from);
  doc["secondClipsTo"] = highlights && clipsTarget != ClippingStore::storePath(to);
  if (cache) {
    doc["cacheFrom"] = cacheFrom;
    doc["cacheTo"] = cacheTo;
  }
  // The rename goes on without the note: it is only needed if the power is cut.
  if (!PersistableStoreBase::writeDocToFile(NOTE, doc)) LOG_ERR("MOVE", "Could not note the move of %s", from.c_str());
}

void bookMove::settle() {
  if (!Storage.exists(NOTE) && !Storage.exists(NOTE_BACKUP)) return;
  JsonDocument doc;
  if (!PersistableStoreBase::readDocFromFile(NOTE, doc)) {
    // A note too large to read could never be replaced either. Any other failed read may work later.
    HalFile note = Storage.open(NOTE);
    if (!note || note.fileSize64() <= READ_LIMIT) return;
    note.close();
    forget();
    return;
  }
  const std::string from = doc["from"] | "";
  const std::string to = doc["to"] | "";
  const std::string cacheFrom = doc["cacheFrom"] | "";
  const std::string cacheTo = doc["cacheTo"] | "";
  if (!isBookPath(from) || !isBookPath(to) ||
      ((!cacheFrom.empty() || !cacheTo.empty()) && (!isCacheFolder(cacheFrom) || !isCacheFolder(cacheTo)))) {
    LOG_ERR("MOVE", "Dropping a note that names something else than a book");
    forget();
    return;
  }
  const bool atTo = Storage.exists(to.c_str());
  // Both or neither: nothing says where things belong, so they stay.
  if (atTo != Storage.exists(from.c_str())) {
    const std::string found = bookSize(atTo ? to : from);
    if (found.empty()) return;
    if (found != (doc["size"] | "")) {
      LOG_ERR("MOVE", "Another book is there now, dropping the note about %s", from.c_str());
      forget();
      return;
    }
    const std::string& cache = atTo ? cacheFrom : cacheTo;
    const std::string& cacheTarget = atTo ? cacheTo : cacheFrom;
    const std::string& book = atTo ? to : from;
    // The file a side uses: its first name, or the one worked out from the book found.
    const auto name = [&book](const std::string& primary, const bool second) {
      return second ? bookOwner::secondFile(primary, book) : primary;
    };
    bool done = true;
    if (!cache.empty() && Storage.exists(cache.c_str()) && !Storage.exists(cacheTarget.c_str())) {
      done = Storage.rename(cache.c_str(), cacheTarget.c_str());
    }
    if (doc["bookmarks"] | false) {
      const std::string source =
          name(BookmarkUtil::getBookmarkPath(atTo ? from : to), doc[atTo ? "secondFrom" : "secondTo"] | false);
      const std::string target =
          name(BookmarkUtil::getBookmarkPath(atTo ? to : from), doc[atTo ? "secondTo" : "secondFrom"] | false);
      bool moved = false;
      const bool named = !source.empty() && !target.empty();
      if (named && atTo) BookmarkFile::handOver(from, to, source, target, book);
      done = named && PersistableStoreBase::moveDocFile(source, target, moved, !atTo && (doc["keep"] | false)) && done;
    }
    if (doc["highlights"] | false) {
      // Their owner is noted before they are moved, so there is nothing to hand over here.
      const std::string source =
          name(ClippingStore::storePath(atTo ? from : to), doc[atTo ? "secondClipsFrom" : "secondClipsTo"] | false);
      const std::string target =
          name(ClippingStore::storePath(atTo ? to : from), doc[atTo ? "secondClipsTo" : "secondClipsFrom"] | false);
      done = !source.empty() && !target.empty() && ClippingStore::moveStores(source, target) && done;
    }
    if (!done) {
      LOG_ERR("MOVE", "Could not finish the move of %s, trying again at the next start", from.c_str());
      return;
    }
  }
  forget();
}
