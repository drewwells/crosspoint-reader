#pragma once

// A power cut inside a rename can leave two names on one cluster chain. Removing or truncating either frees
// it, and the next write takes it over: the other name then holds another file.
namespace cutRename {

// Call before anything that may remove, truncate or replace `path`, its .bak or its .tmp. A .bak or .tmp that
// may be a second name of `path` is renamed to <path>.cut<N>, which frees nothing; those are never opened or
// removed. False: that could not be told or done, and nothing of `path` may be removed or written.
bool park(const char* path);

}  // namespace cutRename
