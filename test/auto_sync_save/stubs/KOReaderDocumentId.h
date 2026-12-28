#pragma once
#include <string>

// The content of the file at every path.
namespace fakeCard {
inline std::string content = "first book";
}  // namespace fakeCard

struct KOReaderDocumentId {
  static std::string calculate(const std::string&) { return fakeCard::content; }
};
