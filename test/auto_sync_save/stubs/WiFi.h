#pragma once
constexpr int WL_CONNECTED = 3;
struct FakeWiFi {
  int current = 0;
  int status() const { return current; }
};
inline FakeWiFi WiFi;
