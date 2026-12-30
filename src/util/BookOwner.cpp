#include "BookOwner.h"

#include <ArduinoJson.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <KOReaderDocumentId.h>
#include <Logging.h>
#include <PersistableStore.h>

#include <cstring>

namespace {
enum class Owner { None, Known, Unreadable };

std::string ownerPath(const std::string& primary) { return primary + ".id"; }

Owner readOwner(const std::string& primary, JsonDocument& doc) {
  const std::string path = ownerPath(primary);
  if (!PersistableStoreBase::docFileExists(path)) return Owner::None;
  if (PersistableStoreBase::readDocFromFile(path.c_str(), doc)) {
    return (doc["h"] | "")[0] ? Owner::Known : Owner::None;
  }
  // A damaged owner file says nothing. An unreadable one may name another book.
  return PersistableStoreBase::canReplace(path.c_str()) ? Owner::None : Owner::Unreadable;
}

std::string secondName(std::string primary, const std::string& id) {
  return primary.insert(primary.rfind('.'), "@" + id.substr(0, 8));
}

// Anything kept under this name: a bookmark file, or one of a highlight store's files.
bool holdsData(const std::string& path) {
  for (const char* suffix : {"", ".bak", ".tmp", ".deleted", ".migrate.bak"}) {
    if (Storage.exists((path + suffix).c_str())) return true;
  }
  return false;
}

bool isText(const std::string& bookPath) {
  return FsHelpers::hasTxtExtension(std::string_view{bookPath}) ||
         FsHelpers::hasMarkdownExtension(std::string_view{bookPath});
}

// X.epub and X.txt have one bookmark name. Without an owner file, what is under it is taken to be the EPUB's.
bool isTextBesideEpub(const std::string& primary, const std::string& bookPath) {
  if (!FsHelpers::checkFileExtension(std::string_view{primary}, ".json")) return false;
  if (!isText(bookPath)) return false;
  return Storage.exists((bookPath.substr(0, bookPath.rfind('.')) + ".epub").c_str());
}

bool writeOwner(const std::string& primary, const std::string& id, const std::string& bookPath, const char* title,
                const char* author) {
  JsonDocument doc;
  doc["h"] = id;
  doc["epub"] = FsHelpers::hasEpubExtension(std::string_view{bookPath});
  doc["title"] = title;
  doc["author"] = author;
  // The bookmarks folder may not be there yet.
  Storage.mkdir("/.crosspoint");
  Storage.mkdir(primary.substr(0, primary.rfind('/')).c_str());
  return PersistableStoreBase::writeDocToFile(ownerPath(primary).c_str(), doc);
}
}  // namespace

std::string bookOwner::file(const std::string& primary, const std::string& bookPath, const std::string& contentPath) {
  JsonDocument owner;
  const Owner state = readOwner(primary, owner);
  if (state == Owner::Unreadable) return "";
  const std::string id = KOReaderDocumentId::calculate(contentPath);
  // Unread, a book is taken to be the one a missing owner file is about. A text may have a second file instead.
  if (id.empty()) return state == Owner::None && !isText(bookPath) ? primary : "";
  const std::string second = secondName(primary, id);
  if (state == Owner::None) {
    // A second file in use stays in use, also once the EPUB beside a text is gone.
    return holdsData(second) || isTextBesideEpub(primary, bookPath) ? second : primary;
  }
  // Another book's primary is left alone, also while nothing is under it: claim() is what hands it over.
  return id == (owner["h"] | "") ? primary : second;
}

std::string bookOwner::secondFile(const std::string& primary, const std::string& contentPath) {
  const std::string id = KOReaderDocumentId::calculate(contentPath);
  return id.empty() ? "" : secondName(primary, id);
}

void bookOwner::claim(const std::string& primary, const std::string& bookPath, const std::string& title,
                      const std::string& author) {
  JsonDocument owner;
  const Owner state = readOwner(primary, owner);
  // An unreadable owner file is not written over: writeDocToFile() refuses.
  if (state == Owner::None && isTextBesideEpub(primary, bookPath)) return;
  const std::string id = KOReaderDocumentId::calculate(bookPath);
  if (id.empty() || holdsData(secondName(primary, id))) return;
  if (state == Owner::Known) {
    const bool sameName = title == (owner["title"] | "") && author == (owner["author"] | "");
    if (id == (owner["h"] | "")) {
      if (sameName || title.empty()) return;
    } else if (holdsData(primary)) {
      // A corrected edition of the same EPUB keeps what the old one had.
      const bool edition = sameName && !title.empty() && FsHelpers::hasEpubExtension(std::string_view{bookPath}) &&
                           (owner["epub"] | false);
      if (!edition) return;
    }
  }
  if (!writeOwner(primary, id, bookPath, title.c_str(), author.c_str())) {
    LOG_ERR("OWNER", "Could not note the owner of %s", primary.c_str());
  }
}

void bookOwner::handOver(const std::string& toFile, const std::string& toPrimary, const std::string& fromPrimary,
                         const std::string& contentPath) {
  if (toFile != toPrimary) return;
  const std::string id = KOReaderDocumentId::calculate(contentPath);
  if (id.empty()) return;
  JsonDocument from;
  const bool named = readOwner(fromPrimary, from) == Owner::Known && id == (from["h"] | "");
  if (!writeOwner(toPrimary, id, contentPath, named ? from["title"] | "" : "", named ? from["author"] | "" : "")) {
    LOG_ERR("OWNER", "Could not note the owner of %s", toPrimary.c_str());
  }
}
