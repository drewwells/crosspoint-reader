#pragma once
#include <string>

struct KOReaderProgress {
  std::string progress;
  float percentage = 0;
};

// What the server holds for the one book; nothing until a test says so.
namespace fakeServer {
inline std::string xpath;
inline float percentage = 0;
inline unsigned sends = 0;
}  // namespace fakeServer

struct KOReaderSyncClient {
  enum Error { OK = 0, NO_CREDENTIALS, AUTH_FAILED, NOT_FOUND };
  static Error getProgress(const std::string&, KOReaderProgress& out) {
    if (fakeServer::xpath.empty()) return NOT_FOUND;
    out = {fakeServer::xpath, fakeServer::percentage};
    return OK;
  }
  static Error updateProgress(const KOReaderProgress& progress) {
    ++fakeServer::sends;
    fakeServer::xpath = progress.progress;
    fakeServer::percentage = progress.percentage;
    return OK;
  }
};
