#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Decides what the automatic reading-place sync does. No hardware, network or card access:
// src/sync/AutoSync feeds it and carries out the answer. No server or device time is used.
namespace placesync {

struct Place {
  uint16_t spine = 0;
  uint32_t offset = 0;  // visible characters into the spine item, when hasOffset
  bool hasOffset = false;
  float pct = 0.0f;  // of the book, 0..1
  // For a page on screen: the offset the next page starts at. 0: not known.
  uint32_t end = 0;
};

// How far apart two places may be and still be the same one. A server that keeps places by
// paragraph answers with the paragraph's start, so it may be well behind but hardly ahead.
struct Tolerance {
  uint32_t behindChars = 2000;
  uint32_t aheadChars = 400;
  float behindPct = 0.004f;
  float aheadPct = 0.001f;
};
// For places compared by percentage, which depends on the book's length.
Tolerance toleranceFor(size_t bookBytes);

bool samePage(const Place& a, const Place& b);
// `place` is `ref`, allowing for the other side's coarser places.
bool matches(const Place& place, const Place& ref, const Tolerance& tolerance);

struct Remote {
  std::string xpath;
  Place place;
};

// One book. The record is what both sides held at the last sync.
struct Entry {
  std::string path;
  std::string account;
  std::string document;
  std::string content;  // the file's contents, however the server names the document

  bool synced = false;  // the record is valid
  Place local;          // the reader's place at the last sync
  Place remote;         // the server's place at the last sync
  std::string remoteXPath;

  bool hasPlace = false;  // the reader holds a place of its own
  bool moved = false;     // the user navigated since the last sync: this is the pending place
  bool held = false;      // both sides moved on a closed book: waits until it is opened
  // New content at the path: if the server holds a place, the user is asked before either
  // side's place is used. Cleared by the next record.
  bool ask = false;
  Place current;
  uint16_t page = 0;
  uint16_t pages = 0;

  // The last upload, noted before it leaves: the server may take it and the answer be lost
  // (sleep, power cut). Cleared by the next record.
  std::string sentXPath;
  Place sent;

  uint32_t used = 0;  // order of use, for eviction

  // Not stored: tell a finishing sync what happened while it ran.
  uint32_t moves = 0;
  uint32_t syncs = 0;
};

enum class Verdict : uint8_t {
  Nothing,
  Adopt,   // both sides agree: record it
  Send,    // only the reader moved
  Follow,  // only the server moved
  Ask,     // both moved, or a first sync with two different places
};
// `remote` is null when the server has no place for the book.
Verdict decide(const Entry& entry, const Remote* remote, const Tolerance& tolerance);

// `content` identifies the file now at the path; empty: not known. True: the file changed, so the
// record is dropped. A server keeping places by file name may still hold the earlier one's, which
// could be this book's or another's: the user is asked.
bool replaced(Entry& entry, const std::string& content);
// The book was opened with no saved place (cache cleared, file replaced or unreadable).
// True: the record holds a place the server never got, and the reader should go back to it.
// False: the record is reset, so the server's place is followed.
bool openedBlank(Entry& entry);
// Where the server's place is, against the page on screen. `stillBuilding`: the chapter's
// later pages are still being laid out.
enum class PageCheck : uint8_t { OnPage, Elsewhere, Wait };
PageCheck checkShownPage(const Place& server, const Place& shown, bool stillBuilding);
// The reader shows a page.
void shown(Entry& entry, const Place& place, uint16_t page, uint16_t pages, bool userMoved, bool hadPlace);
// The reader is about to upload `place`.
void sending(Entry& entry, const std::string& document, const std::string& xpath, const Place& place);
// The server holds the noted upload: make that the record. False: it holds something else.
bool confirmSent(Entry& entry, const Remote& remote);
// Both sides now hold these places.
void recordSync(Entry& entry, const Place& local, const Remote& remote);
// The reader went to the server's place.
void followed(Entry& entry, const Remote& remote);
// The user was offered the server's place and stayed: theirs wins from here.
void dismissed(Entry& entry, const Remote& remote);
// Sync On Sleep only uploads. False when that could undo a place only the server has.
bool mayUploadAtSleep(const Entry* entry, const Place& local, const Remote* remote, const Tolerance& tolerance);

enum class Reply : uint8_t {
  Ok,
  None,        // the server has no place
  Retry,       // network or server trouble
  Refused,     // wrong sign-in
  Unreadable,  // the book is gone or cannot be read
  Cancelled,
};

// What a sync needs from the device.
class Io {
 public:
  virtual ~Io() = default;
  // Loads the book. Sets its document id and the tolerance for its length.
  virtual Reply open(const Entry& entry, std::string& document, Tolerance& tolerance) = 0;
  virtual Reply fetch(const std::string& document, Remote& remote) = 0;
  // Uploads entry.current. `sent` is what the server now holds.
  virtual Reply send(const Entry& entry, Remote& sent) = 0;
  // The server holds an upload whose answer never came: record it in the live entry.
  virtual void confirmed(const Remote& remote) = 0;
  // The record was changed elsewhere, or everything is stopping.
  virtual bool cancelled() = 0;
};

struct Outcome {
  enum class Kind : uint8_t {
    Recorded,   // `entry` holds the new record
    Unchanged,  // nothing to do
    Follow,     // open book only: go to `remote`, or offer it
    Ask,        // open book only: offer `remote`
    Held,       // closed book: both moved
    Retry,
    Refused,
    Unreadable,
    Cancelled,
  };
  Kind kind = Kind::Unchanged;
  Entry entry;
  Remote remote;
};
// One book, always fetching before sending.
Outcome sync(const Entry& snapshot, bool open, Io& io);
// Puts a finished sync into the live entry. False: it is out of date and was dropped.
bool apply(Entry& live, const Entry& snapshot, const Outcome& outcome);

// Books kept on the card. Bounded; the oldest without a pending place goes first.
class Store {
 public:
  static constexpr size_t MAX_ENTRIES = 24;
  static constexpr size_t MAX_PATH = 500;
  static constexpr size_t MAX_TEXT = 400;

  Entry* find(const std::string& path);
  // The entry for this book and account, made or reset as needed; null for an unusable path.
  Entry* use(const std::string& path, const std::string& account);
  void remove(const std::string& path);
  // A book, or a folder with books in it. False: no record was under `from`.
  bool rename(const std::string& from, const std::string& to);
  const std::vector<Entry>& entries() const { return entries_; }

  std::string encode() const;
  // False, leaving the store empty, for anything damaged.
  bool decode(const std::string& data);

 private:
  std::vector<Entry> entries_;
  uint32_t sequence_ = 0;
};

// When the server may be tried again.
class Gate {
 public:
  // `settings` stands for the sync account and server: a change lifts a refusal.
  bool allows(uint32_t nowMs, const std::string& settings) const;
  void succeeded();
  void failed(uint32_t nowMs);
  void refused(const std::string& settings);

 private:
  uint32_t failures_ = 0;
  uint32_t failedAt_ = 0;
  std::string refusedSettings_;
};

constexpr uint32_t PAUSE_MS = 20000;  // without a page turn before the place is sent
constexpr uint32_t BACKOFF_MS[] = {30000, 60000, 120000, 300000, 600000, 1800000};
// Longer than a tap takes to be recognized after its key is let go.
constexpr uint32_t PROMPT_SETTLE_MS = 750;

// Whether input may answer the sync prompt: only input that began with the prompt on screen.
class PromptGate {
 public:
  // Once per input pass. `quiet`: nothing is held and this pass brings no input or queued turn.
  // True from the pass after the first quiet one, once the prompt has settled.
  bool poll(uint32_t nowMs, bool visible, bool quiet);
  bool armed() const { return armed_; }
  void reset() { seen_ = armed_ = false; }

 private:
  bool seen_ = false;
  bool armed_ = false;
  uint32_t seenAt_ = 0;
};

struct OpenBook {
  std::string path;  // empty without one
  std::string content;
  bool shown = false;  // a page has been shown, so its place is known
  bool fetchDue = false;
  bool offering = false;  // the user has not answered yet
  uint32_t movedAt = 0;
  bool loadFailed = false;  // the sync could not load it: wait for the next turn
};
// The sync could not load a book. A record goes only with its file.
void unreadable(Store& store, OpenBook& open, const std::string& path, bool fileExists);
// The book to sync now: the open one first, then pending closed ones. Empty: none.
std::string nextDue(const Store& store, const std::string& account, const OpenBook& open, uint32_t nowMs);

}  // namespace placesync
