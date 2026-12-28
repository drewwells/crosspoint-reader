#include "PlaceSync.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace placesync {

Tolerance toleranceFor(const size_t bookBytes) {
  Tolerance tolerance;
  if (bookBytes == 0) return tolerance;
  const float bytes = static_cast<float>(bookBytes);
  tolerance.behindPct = std::min(0.02f, std::max(0.0002f, 4000.0f / bytes));
  tolerance.aheadPct = std::min(0.005f, std::max(0.0001f, 800.0f / bytes));
  return tolerance;
}

bool samePage(const Place& a, const Place& b) {
  if (a.hasOffset && b.hasOffset) return a.spine == b.spine && a.offset == b.offset;
  return a.spine == b.spine && std::fabs(a.pct - b.pct) < 0.00001f;
}

bool matches(const Place& place, const Place& ref, const Tolerance& tolerance) {
  if (place.hasOffset && ref.hasOffset && place.spine == ref.spine) {
    return place.offset >= ref.offset ? place.offset - ref.offset <= tolerance.aheadChars
                                      : ref.offset - place.offset <= tolerance.behindChars;
  }
  const float delta = place.pct - ref.pct;
  return delta >= -tolerance.behindPct && delta <= tolerance.aheadPct;
}

namespace {
// Either way round: a page starts at or before the place it was opened for.
bool near(const Place& a, const Place& b, const Tolerance& tolerance) {
  return matches(a, b, tolerance) || matches(b, a, tolerance);
}

// The place is inside the page the reader shows.
bool onPage(const Place& place, const Place& page) {
  return place.hasOffset && page.hasOffset && place.spine == page.spine && place.offset >= page.offset &&
         place.offset < page.end;
}

bool readerMoved(const Entry& entry, const Tolerance& tolerance) {
  if (!entry.hasPlace || samePage(entry.current, entry.local)) return false;
  // Without a turn, only a large difference counts: it was read without this sync running.
  return entry.moved || !near(entry.current, entry.local, tolerance);
}
}  // namespace

Verdict decide(const Entry& entry, const Remote* remote, const Tolerance& tolerance) {
  if (!remote) {
    if (!entry.hasPlace) return Verdict::Nothing;
    return !entry.synced || readerMoved(entry, tolerance) ? Verdict::Send : Verdict::Nothing;
  }
  const bool agrees =
      entry.hasPlace && (matches(remote->place, entry.current, tolerance) || onPage(remote->place, entry.current));
  if (!entry.synced) {
    if (!entry.hasPlace) return Verdict::Follow;
    return agrees ? Verdict::Adopt : Verdict::Ask;
  }
  const bool server = remote->xpath != entry.remoteXPath && !matches(remote->place, entry.remote, tolerance);
  const bool reader = readerMoved(entry, tolerance);
  if (server) {
    if (agrees) return Verdict::Adopt;
    return reader ? Verdict::Ask : Verdict::Follow;
  }
  return reader ? Verdict::Send : Verdict::Nothing;
}

bool replaced(Entry& entry, const std::string& content) {
  if (content.empty() || entry.content == content) return false;
  if (entry.content.empty()) {
    entry.content = content;
    return false;
  }
  Entry next;
  next.path = entry.path;
  next.account = entry.account;
  next.content = content;
  next.used = entry.used;
  next.syncs = entry.syncs + 1;
  next.document = entry.document;
  next.synced = entry.synced;
  next.remote = entry.remote;
  // An offset into the earlier book says nothing about this one.
  next.remote.hasOffset = false;
  next.remoteXPath = entry.remoteXPath;
  next.sentXPath = entry.sentXPath;
  next.sent = entry.sent;
  next.sent.hasOffset = false;
  entry = std::move(next);
  return true;
}

bool openedBlank(Entry& entry) {
  // It never held a place: there is nothing to forget.
  if (!entry.hasPlace) return false;
  if (entry.moved || !entry.synced || !samePage(entry.current, entry.local)) return true;
  entry.hasPlace = false;
  entry.synced = false;
  entry.moved = false;
  entry.held = false;
  entry.sentXPath.clear();
  entry.syncs++;
  return false;
}

PageCheck checkShownPage(const Place& server, const Place& shown, const bool stillBuilding) {
  if (!server.hasOffset || server.spine != shown.spine) return PageCheck::Elsewhere;
  if (shown.hasOffset) {
    if (server.offset < shown.offset) return PageCheck::Elsewhere;
    if (shown.end != 0) return server.offset < shown.end ? PageCheck::OnPage : PageCheck::Elsewhere;
  }
  return stillBuilding ? PageCheck::Wait : PageCheck::Elsewhere;
}

void shown(Entry& entry, const Place& place, const uint16_t page, const uint16_t pages, const bool userMoved,
           const bool hadPlace) {
  // The page a reader without a place of its own happens to show never replaces a known one.
  if (entry.hasPlace && !hadPlace && !userMoved) return;
  entry.current = place;
  entry.page = page;
  entry.pages = pages;
  if (hadPlace || userMoved) entry.hasPlace = true;
  if (userMoved) {
    entry.moved = true;
    entry.held = false;
    entry.moves++;
  }
}

void sending(Entry& entry, const std::string& document, const std::string& xpath, const Place& place) {
  if (entry.document != document) {
    entry.document = document;
    entry.synced = false;
  }
  entry.sentXPath = xpath;
  entry.sent = place;
}

bool confirmSent(Entry& entry, const Remote& remote) {
  if (entry.sentXPath.empty() || remote.xpath != entry.sentXPath) return false;
  entry.synced = true;
  entry.local = entry.sent;
  entry.remote = remote.place;
  entry.remoteXPath = remote.xpath;
  entry.sentXPath.clear();
  return true;
}

void recordSync(Entry& entry, const Place& local, const Remote& remote) {
  entry.synced = true;
  entry.local = local;
  entry.remote = remote.place;
  entry.remoteXPath = remote.xpath;
  entry.sentXPath.clear();
  entry.moved = false;
  entry.held = false;
  entry.syncs++;
}

void followed(Entry& entry, const Remote& remote) {
  recordSync(entry, remote.place, remote);
  entry.current = remote.place;
  entry.hasPlace = true;
}

void dismissed(Entry& entry, const Remote& remote) {
  recordSync(entry, remote.place, remote);
  entry.moved = true;
}

bool mayUploadAtSleep(const Entry* entry, const Place& local, const Remote* remote, const Tolerance& tolerance) {
  if (!remote) return true;
  if (!entry) return near(remote->place, local, tolerance);
  Entry now = *entry;
  confirmSent(now, *remote);
  now.current = local;
  now.hasPlace = true;
  return decide(now, remote, tolerance) == Verdict::Send;
}

Outcome sync(const Entry& snapshot, const bool open, Io& io) {
  Outcome out;
  out.entry = snapshot;
  const auto fail = [&out](const Reply reply) {
    out.kind = reply == Reply::Refused      ? Outcome::Kind::Refused
               : reply == Reply::Unreadable ? Outcome::Kind::Unreadable
               : reply == Reply::Cancelled  ? Outcome::Kind::Cancelled
                                            : Outcome::Kind::Retry;
    return out;
  };
  std::string document;
  Tolerance tolerance;
  Reply reply = io.open(snapshot, document, tolerance);
  if (reply != Reply::Ok) return fail(reply);
  if (document != out.entry.document) {
    out.entry.document = document;
    out.entry.synced = false;
    out.entry.sentXPath.clear();
  }
  if (io.cancelled()) return fail(Reply::Cancelled);
  reply = io.fetch(document, out.remote);
  if (reply != Reply::Ok && reply != Reply::None) return fail(reply);
  if (io.cancelled()) return fail(Reply::Cancelled);

  const Remote* remote = reply == Reply::Ok ? &out.remote : nullptr;
  if (remote && confirmSent(out.entry, *remote)) io.confirmed(*remote);
  switch (decide(out.entry, remote, tolerance)) {
    case Verdict::Nothing:
      // Back where it was: no longer pending.
      out.entry.moved = false;
      out.kind = Outcome::Kind::Unchanged;
      break;
    case Verdict::Adopt:
      recordSync(out.entry, out.entry.current, out.remote);
      out.kind = Outcome::Kind::Recorded;
      break;
    case Verdict::Send: {
      Remote sent;
      reply = io.send(out.entry, sent);
      if (reply != Reply::Ok) return fail(reply);
      out.remote = sent;
      recordSync(out.entry, out.entry.current, sent);
      out.kind = Outcome::Kind::Recorded;
      break;
    }
    case Verdict::Follow:
      if (open) {
        out.kind = Outcome::Kind::Follow;
      } else {
        out.entry.moved = false;
        out.kind = Outcome::Kind::Unchanged;
      }
      break;
    case Verdict::Ask:
      out.kind = open ? Outcome::Kind::Ask : Outcome::Kind::Held;
      break;
  }
  return out;
}

bool apply(Entry& live, const Entry& snapshot, const Outcome& outcome) {
  if (live.syncs != snapshot.syncs || live.account != snapshot.account) return false;
  const bool movedSince = live.moves != snapshot.moves;
  const Entry& done = outcome.entry;
  switch (outcome.kind) {
    case Outcome::Kind::Recorded:
      live.document = done.document;
      live.synced = true;
      live.local = done.local;
      live.remote = done.remote;
      live.remoteXPath = done.remoteXPath;
      live.moved = movedSince && !samePage(live.current, done.local);
      live.held = false;
      live.sentXPath.clear();
      return true;
    case Outcome::Kind::Unchanged:
    case Outcome::Kind::Follow:
    case Outcome::Kind::Ask:
    case Outcome::Kind::Held:
      if (live.document != done.document) {
        live.document = done.document;
        live.synced = false;
      }
      if (outcome.kind == Outcome::Kind::Unchanged && !movedSince) live.moved = false;
      if (outcome.kind == Outcome::Kind::Held) live.held = !movedSince;
      return true;
    default:
      return true;
  }
}

Entry* Store::find(const std::string& path) {
  const auto it =
      std::find_if(entries_.begin(), entries_.end(), [&path](const Entry& entry) { return entry.path == path; });
  return it == entries_.end() ? nullptr : &*it;
}

Entry* Store::use(const std::string& path, const std::string& account) {
  if (path.empty() || path.size() > MAX_PATH || account.size() > MAX_TEXT) return nullptr;
  Entry* entry = find(path);
  if (!entry) {
    if (entries_.size() >= MAX_ENTRIES) {
      const auto oldest = std::min_element(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
        return a.moved != b.moved ? b.moved : a.used < b.used;
      });
      entries_.erase(oldest);
    }
    entries_.emplace_back();
    entry = &entries_.back();
    entry->path = path;
    entry->account = account;
  } else if (entry->account != account) {
    // Nothing carries over to another account.
    const uint32_t syncs = entry->syncs + 1;
    *entry = Entry{};
    entry->path = path;
    entry->account = account;
    entry->syncs = syncs;
  }
  entry->used = ++sequence_;
  return entry;
}

void Store::remove(const std::string& path) {
  entries_.erase(
      std::remove_if(entries_.begin(), entries_.end(), [&path](const Entry& entry) { return entry.path == path; }),
      entries_.end());
}

bool Store::rename(const std::string& from, const std::string& to) {
  if (from.empty() || to.empty() || from == to) return false;
  const std::string folder = from + "/";
  std::vector<std::string> under;
  for (const Entry& entry : entries_) {
    if (entry.path == from || entry.path.compare(0, folder.size(), folder) == 0) under.push_back(entry.path);
  }
  bool renamed = false;
  for (const std::string& path : under) {
    const std::string next = to + path.substr(from.size());
    if (next.size() > MAX_PATH) continue;
    remove(next);
    Entry* entry = find(path);
    if (!entry) continue;
    entry->path = next;
    entry->syncs++;
    renamed = true;
  }
  return renamed;
}

void unreadable(Store& store, OpenBook& open, const std::string& path, const bool fileExists) {
  if (!fileExists) {
    store.remove(path);
    return;
  }
  if (open.path == path) {
    open.loadFailed = true;
    open.fetchDue = false;
  } else if (Entry* entry = store.find(path)) {
    entry->held = true;
  }
}

bool PromptGate::poll(const uint32_t nowMs, const bool visible, const bool quiet) {
  if (!visible) {
    reset();
    return false;
  }
  if (!seen_) {
    seen_ = true;
    seenAt_ = nowMs;
  }
  if (armed_) return true;
  armed_ = quiet && nowMs - seenAt_ >= PROMPT_SETTLE_MS;
  return false;
}

// File: magic, entry count, entries, FNV-1a of everything before it. Little endian.
namespace {
constexpr char MAGIC[4] = {'P', 'S', 'Y', '3'};

uint32_t checksum(const char* data, const size_t size) {
  uint32_t hash = 2166136261u;
  for (size_t i = 0; i < size; i++) hash = (hash ^ static_cast<uint8_t>(data[i])) * 16777619u;
  return hash;
}

void put(std::string& out, const uint32_t value, const int bytes) {
  for (int i = 0; i < bytes; i++) out.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
}
void putText(std::string& out, const std::string& text, const size_t max) {
  const size_t size = text.size() <= max ? text.size() : 0;
  put(out, static_cast<uint32_t>(size), 2);
  out.append(text, 0, size);
}
void putPlace(std::string& out, const Place& place) {
  put(out, place.spine, 2);
  put(out, place.offset, 4);
  put(out, place.hasOffset ? 1 : 0, 1);
  uint32_t bits;
  std::memcpy(&bits, &place.pct, sizeof(bits));
  put(out, bits, 4);
  put(out, place.end, 4);
}

struct Reader {
  const std::string& data;
  size_t end;
  size_t at = 0;
  bool ok = true;

  uint32_t get(const int bytes) {
    if (!ok || end - at < static_cast<size_t>(bytes)) {
      ok = false;
      return 0;
    }
    uint32_t value = 0;
    for (int i = 0; i < bytes; i++) value |= static_cast<uint32_t>(static_cast<uint8_t>(data[at++])) << (8 * i);
    return value;
  }
  std::string text(const size_t max) {
    const size_t size = get(2);
    if (!ok || size > max || end - at < size) {
      ok = false;
      return {};
    }
    at += size;
    return data.substr(at - size, size);
  }
  Place place() {
    Place place;
    place.spine = static_cast<uint16_t>(get(2));
    place.offset = get(4);
    place.hasOffset = get(1) != 0;
    const uint32_t bits = get(4);
    std::memcpy(&place.pct, &bits, sizeof(bits));
    place.end = get(4);
    if (!(place.pct >= 0.0f && place.pct <= 1.0f)) ok = false;
    return place;
  }
};
}  // namespace

std::string Store::encode() const {
  std::string out(MAGIC, sizeof(MAGIC));
  put(out, static_cast<uint32_t>(entries_.size()), 1);
  for (const Entry& e : entries_) {
    putText(out, e.path, MAX_PATH);
    putText(out, e.account, MAX_TEXT);
    putText(out, e.document, MAX_TEXT);
    putText(out, e.content, MAX_TEXT);
    putText(out, e.remoteXPath, MAX_TEXT);
    put(out, (e.synced ? 1 : 0) | (e.hasPlace ? 2 : 0) | (e.moved ? 4 : 0) | (e.held ? 8 : 0), 1);
    putPlace(out, e.local);
    putPlace(out, e.remote);
    putPlace(out, e.current);
    putText(out, e.sentXPath, MAX_TEXT);
    putPlace(out, e.sent);
    put(out, e.page, 2);
    put(out, e.pages, 2);
    put(out, e.used, 4);
  }
  put(out, checksum(out.data(), out.size()), 4);
  return out;
}

bool Store::decode(const std::string& data) {
  entries_.clear();
  sequence_ = 0;
  if (data.size() < sizeof(MAGIC) + 5 || data.compare(0, sizeof(MAGIC), MAGIC, sizeof(MAGIC)) != 0) return false;
  Reader in{data, data.size()};
  in.at = data.size() - 4;
  if (in.get(4) != checksum(data.data(), data.size() - 4)) return false;
  in.at = sizeof(MAGIC);
  in.end = data.size() - 4;
  const uint32_t count = in.get(1);
  if (count > MAX_ENTRIES) return false;
  std::vector<Entry> entries(count);
  for (Entry& e : entries) {
    e.path = in.text(MAX_PATH);
    e.account = in.text(MAX_TEXT);
    e.document = in.text(MAX_TEXT);
    e.content = in.text(MAX_TEXT);
    e.remoteXPath = in.text(MAX_TEXT);
    const uint32_t flags = in.get(1);
    e.synced = (flags & 1) != 0;
    e.hasPlace = (flags & 2) != 0;
    e.moved = (flags & 4) != 0;
    e.held = (flags & 8) != 0;
    e.local = in.place();
    e.remote = in.place();
    e.current = in.place();
    e.sentXPath = in.text(MAX_TEXT);
    e.sent = in.place();
    e.page = static_cast<uint16_t>(in.get(2));
    e.pages = static_cast<uint16_t>(in.get(2));
    e.used = in.get(4);
    if (!in.ok || e.path.empty()) return false;
  }
  if (in.at != in.end) return false;
  for (const Entry& e : entries) sequence_ = std::max(sequence_, e.used);
  entries_ = std::move(entries);
  return true;
}

bool Gate::allows(const uint32_t nowMs, const std::string& settings) const {
  if (!refusedSettings_.empty() && refusedSettings_ == settings) return false;
  if (failures_ == 0) return true;
  constexpr size_t STEPS = sizeof(BACKOFF_MS) / sizeof(BACKOFF_MS[0]);
  return nowMs - failedAt_ >= BACKOFF_MS[std::min<size_t>(failures_ - 1, STEPS - 1)];
}

void Gate::succeeded() {
  failures_ = 0;
  refusedSettings_.clear();
}

void Gate::failed(const uint32_t nowMs) {
  failures_++;
  failedAt_ = nowMs;
}

void Gate::refused(const std::string& settings) { refusedSettings_ = settings; }

std::string nextDue(const Store& store, const std::string& account, const OpenBook& open, const uint32_t nowMs) {
  for (const Entry& entry : store.entries()) {
    if (entry.path != open.path || entry.account != account) continue;
    if (!open.shown || open.offering || open.loadFailed) break;
    if (open.fetchDue || (entry.moved && nowMs - open.movedAt >= PAUSE_MS)) return entry.path;
  }
  for (const Entry& entry : store.entries()) {
    if (entry.path != open.path && entry.account == account && entry.moved && !entry.held) return entry.path;
  }
  return {};
}

}  // namespace placesync
