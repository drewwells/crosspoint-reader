#pragma once
#include <string>

struct FakeCredentials {
  bool hasCredentials() const { return true; }
  bool getAutoSync() const { return true; }
  std::string getMd5Password() const { return "key"; }
  int getMatchMethod() const { return 0; }
  int getServerType() const { return 0; }
};
inline FakeCredentials KOREADER_STORE;
