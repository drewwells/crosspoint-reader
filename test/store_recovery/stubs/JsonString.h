#pragma once
// Force-included: the fake card's String is a std::string subclass, which ArduinoJson cannot write into.
#include <ArduinoJson.h>
#include <WString.h>

#include <string>

inline size_t serializeJson(const JsonDocument& doc, String& out) {
  std::string text;
  const size_t written = ArduinoJson::serializeJson(doc, text);
  out = String(text);
  return written;
}
