#pragma once
#include <string>

// Bookmarks and highlights are kept under a book's path, which another book can take later. A small owner file
// beside each (<file>.id) names the book they belong to; another book uses a second file, <name>@<id>.<ext>.
namespace bookOwner {

// The file that holds what the book at `bookPath` keeps under `primary`: `primary` itself, or the second file.
// Empty: it cannot be told now, so nothing may be read or written. contentPath: where the book is now, when that
// is not yet, or no longer, `bookPath`.
std::string file(const std::string& primary, const std::string& bookPath, const std::string& contentPath);
inline std::string file(const std::string& primary, const std::string& bookPath) {
  return file(primary, bookPath, bookPath);
}

// The second file of the book at `contentPath`. Empty: the book could not be read.
std::string secondFile(const std::string& primary, const std::string& contentPath);

// Call when a book is opened: notes that `primary` is its own, unless it holds another book's data.
void claim(const std::string& primary, const std::string& bookPath, const std::string& title,
           const std::string& author);

// Call before the book's data is moved to `toFile`, a file() answer: notes the owner, unless that is a second
// file. fromPrimary: the name the data has been under.
void handOver(const std::string& toFile, const std::string& toPrimary, const std::string& fromPrimary,
              const std::string& contentPath);

}  // namespace bookOwner
