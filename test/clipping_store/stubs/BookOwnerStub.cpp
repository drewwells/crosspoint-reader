// Every book keeps its data under its own name here. store_recovery tests the real owner files.
#include <util/BookOwner.h>

// Set by a test: whose a book's data is cannot be told.
bool bookOwnerUnknown = false;

std::string bookOwner::file(const std::string& primary, const std::string&, const std::string&) {
  return bookOwnerUnknown ? "" : primary;
}

void bookOwner::handOver(const std::string&, const std::string&, const std::string&, const std::string&) {}
