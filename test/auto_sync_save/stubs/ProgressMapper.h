#pragma once
#include <CrossPointPosition.h>

#include <memory>
#include <string>

class Epub;

struct SavedProgressPosition {
  std::string xpath;
  float percentage;
};

struct ProgressMapper {
  static CrossPointPosition toContentPosition(const std::shared_ptr<Epub>&, const SavedProgressPosition&) { return {}; }
  static SavedProgressPosition toSavedProgress(const std::shared_ptr<Epub>&, const CrossPointPosition&) { return {}; }
};
