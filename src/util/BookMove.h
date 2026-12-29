#pragma once
#include <string>

// What a book keeps under its path (bookmarks, highlights, reading cache) is moved apart from the book. The move is
// noted on the card first, so that a power cut between the steps cannot leave the two in different places.
namespace bookMove {

// Call before a book is renamed or moved. The cache paths are the folder it has and the one it will get.
void plan(const std::string& from, const std::string& to, bool hasBookmarks, const std::string& cacheFrom,
          const std::string& cacheTo);

// Brings what plan() noted to wherever the book is now. Call after the rename, done or not, and at boot.
void settle();

}  // namespace bookMove
