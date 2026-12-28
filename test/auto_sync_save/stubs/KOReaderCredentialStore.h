#pragma once
#include <functional>
#include <string>
#include <utility>

// Runs once inside the next look at the account.
inline std::function<void()> duringAccountCheck;

struct FakeCredentials {
  bool hasCredentials() const {
    if (duringAccountCheck) std::exchange(duringAccountCheck, nullptr)();
    return true;
  }
  bool getAutoSync() const { return true; }
  std::string getMd5Password() const { return "key"; }
  int getMatchMethod() const { return 0; }
  int getServerType() const { return 0; }
};
inline FakeCredentials KOREADER_STORE;
