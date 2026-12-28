#pragma once
#include <string>

struct KOReaderProgress {
  std::string progress;
  float percentage = 0;
};

struct KOReaderSyncClient {
  enum Error { OK = 0, NO_CREDENTIALS, AUTH_FAILED, NOT_FOUND };
  static Error getProgress(const std::string&, KOReaderProgress&) { return NOT_FOUND; }
  static Error updateProgress(const KOReaderProgress&) { return OK; }
};
