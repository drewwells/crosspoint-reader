#include "PersistableStore.h"

#include <HalStorage.h>
#include <Logging.h>
#include <ObfuscationUtils.h>

#include <cstring>
#include <limits>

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
    // The main file wins. A backup left beside it would replace it during the next save.
    if (Storage.exists(path) && Storage.exists(backup.c_str())) Storage.remove(backup.c_str());
    return true;
  }
  LOG_ERR("PERSIST", "Failed to load %s: %s", path, error.c_str());
  if (!Storage.exists(backup.c_str()) || !isDamaged(path, json.length(), error)) return false;
  // Only a backup that parses may take the damaged file's place.
  if (deserializeJson(doc, Storage.readFile(backup.c_str()))) return false;
  if (!Storage.remove(path) || !Storage.rename(backup.c_str(), path)) LOG_ERR("PERSIST", "Failed to restore %s", path);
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
