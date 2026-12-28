#pragma once
constexpr int WL_CONNECTED = 3;
struct FakeWiFi {
  int status() const { return 0; }
};
inline FakeWiFi WiFi;
