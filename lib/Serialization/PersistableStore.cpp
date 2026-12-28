#include "PersistableStore.h"

#include <HalStorage.h>
#include <Logging.h>
#include <ObfuscationUtils.h>

#include <cstring>
#include <limits>

namespace {
// A power cut inside a rename can leave both names on the same clusters. Removing one of them then frees
// what the other holds, so that is only safe once their contents are known to differ.
bool knownToDiffer(const char* path, const char* other) {
  HalFile a;
  HalFile b;
  if (!Storage.openFileForRead("PERSIST", path, a) || !Storage.openFileForRead("PERSIST", other, b)) return false;
  const size_t sizeA = a.fileSize();
  const size_t sizeB = b.fileSize();
  uint8_t chunkA[64];
  uint8_t chunkB[64];
  for (size_t left = sizeA < sizeB ? sizeA : sizeB; left > 0;) {
    const size_t want = left < sizeof(chunkA) ? left : sizeof(chunkA);
    if (a.read(chunkA, want) != static_cast<int>(want) || b.read(chunkB, want) != static_cast<int>(want)) return false;
    if (memcmp(chunkA, chunkB, want) != 0) return true;
    left -= want;
  }
  return sizeA != sizeB;
}
}  // namespace

bool PersistableStoreBase::writeDocToFile(const char* path, const JsonDocument& doc) {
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
  if (!Storage.exists(path)) {
    if (!Storage.exists(backup.c_str())) return false;  // Expected on first boot — not an error.
    // If the rename fails, readFile() below still reads the backup.
    if (!Storage.rename(backup.c_str(), path)) LOG_ERR("PERSIST", "Failed to restore %s", path);
  }
  String json = Storage.readFile(path);
  auto error = deserializeJson(doc, json);
  if (!error) {
    // The main file wins. A stale backup left beside it would replace it during the next save.
    // One that may be on the same clusters stays.
    if (Storage.exists(path) && Storage.exists(backup.c_str()) && knownToDiffer(path, backup.c_str())) {
      Storage.remove(backup.c_str());
    }
    return true;
  }
  LOG_ERR("PERSIST", "Failed to load %s: %s", path, error.c_str());
  if (!Storage.exists(backup.c_str()) || !isDamaged(path, json.length(), error)) return false;
  // Only a backup that parses may take the damaged file's place. It differs from the damaged file, so
  // removing that one cannot take the backup's clusters with it.
  if (deserializeJson(doc, Storage.readFile(backup.c_str()))) return false;
  if (!Storage.remove(path) || !Storage.rename(backup.c_str(), path)) LOG_ERR("PERSIST", "Failed to restore %s", path);
  return true;
}

bool PersistableStoreBase::moveDocFile(const std::string& from, const std::string& to, bool& moved) {
  moved = false;
  const std::string backup = from + ".bak";
  const std::string newBackup = to + ".bak";
  const bool main = Storage.exists(from.c_str());
  const bool bak = Storage.exists(backup.c_str());
  if (!main && !bak) return true;
  if (Storage.exists(to.c_str()) || (bak && Storage.exists(newBackup.c_str()))) return false;
  if (main && !Storage.rename(from.c_str(), to.c_str())) return false;
  if (bak && !Storage.rename(backup.c_str(), newBackup.c_str())) {
    if (main && !Storage.rename(to.c_str(), from.c_str())) LOG_ERR("PERSIST", "Failed to move %s back", to.c_str());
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
