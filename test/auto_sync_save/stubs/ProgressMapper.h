#pragma once
#include <CrossPointPosition.h>

#include <functional>
#include <memory>
#include <string>

class Epub;

struct SavedProgressPosition {
  std::string xpath;
  float percentage;
};

struct ProgressMapper {
  static CrossPointPosition toContentPosition(const std::shared_ptr<Epub>&, const SavedProgressPosition&) { return {}; }
  static inline std::function<void()> duringMapping;
  static SavedProgressPosition toSavedProgress(const std::shared_ptr<Epub>&, const CrossPointPosition&) {
    if (duringMapping) duringMapping();
    return {};
  }
};
