#include "PersistableStore.h"

#include <HalStorage.h>
#include <Logging.h>
#include <ObfuscationUtils.h>
#include <strings.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

#include "CutRename.h"

namespace {
// Files whose last load could not read them. What is in memory is not theirs, so nothing is saved over them
// until a load works or the file is gone.
std::mutex unreadMutex;
std::vector<std::string> unread;

void setUnread(const char* path, const bool value) {
  std::lock_guard<std::mutex> lock(unreadMutex);
  const auto found = std::find(unread.begin(), unread.end(), path);
  if (value && found == unread.end()) unread.emplace_back(path);
  if (!value && found != unread.end()) unread.erase(found);
}

bool isUnread(const char* path) {
  std::lock_guard<std::mutex> lock(unreadMutex);
  return std::find(unread.begin(), unread.end(), path) != unread.end();
}
}  // namespace

bool PersistableStoreBase::canReplace(const char* path) {
  return !isUnread(path) || (!Storage.exists(path) && !Storage.exists((std::string(path) + ".bak").c_str()));
}

void PersistableStoreBase::forgetFailedRead(const char* path) { setUnread(path, false); }

bool PersistableStoreBase::writeDocToFile(const char* path, const JsonDocument& doc) {
  if (!canReplace(path)) {
    LOG_ERR("PERSIST", "Not saving over %s: it could not be read", path);
    return false;
  }
  // writeFile() removes and truncates the .bak and .tmp, which a cut rename may have left on the file's clusters.
  if (!cutRename::park(path)) {
    LOG_ERR("PERSIST", "Not saving %s: a copy of it could not be checked", path);
    return false;
  }
  Storage.mkdir("/.crosspoint");
  String json;
  serializeJson(doc, json);
  // String drops text it cannot allocate; a short result must not replace the file.
  if (json.length() != measureJson(doc)) {
    LOG_ERR("PERSIST", "Out of memory writing %s", path);
    return false;
  }
  if (!Storage.writeFile(path, json)) {
    LOG_ERR("PERSIST", "Failed to write %s", path);
    return false;
  }
  return true;
}

namespace {
// A file that was read in full and is still no JSON. A failed or short read proves nothing.
bool isDamaged(const char* path, const size_t bytesRead, const DeserializationError error) {
  HalFile file;
  if (!Storage.openFileForRead("PERSIST", path, file)) return false;
  const size_t size = file.fileSize();
  return size == 0 || (size == bytesRead && error != DeserializationError::NoMemory);
}
}  // namespace

bool PersistableStoreBase::readDocFromFile(const char* path, JsonDocument& doc) {
  // writeFile() replaces a file through two renames and keeps the previous one as .bak until both are done.
  const std::string backup = std::string(path) + ".bak";
  const bool alone = cutRename::park(path);
  if (!Storage.exists(path)) {
    if (!Storage.exists(backup.c_str())) return false;  // Expected on first boot — not an error.
    // If the rename fails, readFile() below still reads the backup.
    if (!Storage.rename(backup.c_str(), path)) LOG_ERR("PERSIST", "Failed to restore %s", path);
  }
  String json = Storage.readFile(path);
  auto error = deserializeJson(doc, json);
  if (!error) {
    setUnread(path, false);
    // The main file wins. A backup left beside it would replace it during the next save, or bring back a file
    // that was deleted over USB.
    if (alone && Storage.exists(path) && Storage.exists(backup.c_str())) Storage.remove(backup.c_str());
    return true;
  }
  LOG_ERR("PERSIST", "Failed to load %s: %s", path, error.c_str());
  // A damaged file, read in full, may be saved over.
  const bool damaged = isDamaged(path, json.length(), error);
  setUnread(path, !damaged);
  if (!damaged || !Storage.exists(backup.c_str())) return false;
  // Only a backup that parses may take the damaged file's place.
  if (!alone || deserializeJson(doc, Storage.readFile(backup.c_str()))) return false;
  if (!Storage.remove(path) || !Storage.rename(backup.c_str(), path)) LOG_ERR("PERSIST", "Failed to restore %s", path);
  return true;
}

bool PersistableStoreBase::docFileExists(const std::string& path) {
  return Storage.exists(path.c_str()) || Storage.exists((path + ".bak").c_str());
}

bool PersistableStoreBase::canMoveDocFile(const std::string& from, const std::string& to) {
  // FAT ignores case: these are one file.
  if (strcasecmp(from.c_str(), to.c_str()) == 0) return true;
  if (!docFileExists(to)) return true;
  // A move the power cut leaves two equal copies. Anything else at the target belongs to someone else.
  JsonDocument doc, there;
  return readDocFromFile(from.c_str(), doc) && readDocFromFile(to.c_str(), there) &&
         doc.as<JsonVariantConst>() == there.as<JsonVariantConst>();
}

bool PersistableStoreBase::moveDocFile(const std::string& from, const std::string& to, bool& moved,
                                       const bool keepFrom) {
  moved = false;
  const std::string backup = from + ".bak";
  if (!docFileExists(from)) return true;
  if (strcasecmp(from.c_str(), to.c_str()) == 0) return true;
  if (!canMoveDocFile(from, to)) return false;
  const bool copied = docFileExists(to);
  // Copied, not renamed: a rename the power cuts leaves one chain under both paths, and a later save at
  // either takes it from the other.
  JsonDocument doc;
  // A damaged file holds nothing to take along and stays. An unreadable one may, so nothing moves.
  if (!readDocFromFile(from.c_str(), doc)) return canReplace(from.c_str());
  if (!copied && !writeDocToFile(to.c_str(), doc)) return false;
  if (keepFrom) {
    moved = true;
    return true;
  }
  // The old path must keep nothing a later book would load.
  if (!cutRename::park(from.c_str()) || (Storage.exists(backup.c_str()) && !Storage.remove(backup.c_str())) ||
      (Storage.exists(from.c_str()) && !Storage.remove(from.c_str()))) {
    if (!copied) Storage.remove(to.c_str());
    return false;
  }
  moved = true;
  return true;
}

std::string PersistableStoreBase::extractPassword(JsonVariantConst doc, bool& needsResave) {
  bool valid = false;
  return extractPassword(doc, needsResave, std::numeric_limits<size_t>::max(), valid);
}

std::string PersistableStoreBase::extractPassword(JsonVariantConst doc, bool& needsResave, const size_t maxLength,
                                                  bool& valid) {
  valid = true;
  bool ok = false;
  bool tooLong = false;
  std::string pass = obfuscation::deobfuscateFromBase64(doc["password_obf"] | "", maxLength, &ok, &tooLong);
  if (tooLong) {
    valid = false;
    return "";
  }
  if (!ok) {
    // Deobfuscation failed — fall back to legacy plaintext password.
    const char* legacyPassword = doc["password"] | "";
    const size_t legacyLength = strlen(legacyPassword);
    if (legacyLength > maxLength) {
      valid = false;
      return "";
    }
    pass.assign(legacyPassword, legacyLength);
    if (!pass.empty()) needsResave = true;
  }
  // A successfully decoded empty string is a legitimate value; preserve as-is.
  return pass;
}
