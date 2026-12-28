#pragma once

#include <PlaceSync.h>

#include <cstddef>
#include <cstdint>
#include <string>

// The reading place syncs itself, on boards with PSRAM. Decisions are in lib/PlaceSync; this
// keeps the records, holds the Wi-Fi request and runs each sync on a task of its own, so that
// neither page turns nor drawing wait for the network. Other boards: everything does nothing.
namespace autosync {

// The server's place for the open book, for the reader to go to or offer.
struct ServerPlace {
  std::string path;
  placesync::Remote remote;
  bool ask = false;  // both sides moved: offer it even before the first page turn
};

#ifdef BOARD_HAS_PSRAM

void begin();  // once, from setup()
// Once per main-loop pass. `bluetoothFirst`: the page turner gets the radio, sync waits.
void tick(bool bluetoothFirst);
// Switched on, with a sync account.
bool active();

// The open book. Only bookOpened reads the card; none of these wait for the network.
// True: the book has no saved place, but `unsent` never reached the server: go back there.
bool bookOpened(const std::string& path, bool hasSavedPlace, placesync::Place& unsent);
void pageShown(const std::string& path, const placesync::Place& place, uint16_t page, uint16_t pages, bool userMoved,
               bool hadPlace);
void bookClosed(const std::string& path);
void bookMoved(const std::string& from, const std::string& to);
bool takeServerPlace(const std::string& path, ServerPlace& out);
void followed(const ServerPlace& place);
void dismissed(const ServerPlace& place);
// The server's place is on the page shown: record it, nothing to ask.
void agreed(const ServerPlace& place);
// With a sync account: a book nobody has read yet must not be saved as read at its start.
bool keepsPlaces();

// Manual sync and Sync On Sleep share the record. These may write the card.
void recordSynced(const std::string& path, const std::string& document, const placesync::Place& local,
                  const placesync::Remote& remote);
// False: an upload at sleep could undo a place only the server has.
bool sleepMayUpload(const std::string& path, const std::string& document, const placesync::Place& local,
                    const placesync::Remote* remote, size_t bookBytes);

// Before sleep or a card handover: waits for the card step in progress, then no more of them.
void stop();

// Held while a screen syncs or edits the account itself.
class Suspend {
 public:
  Suspend();
  ~Suspend();
  Suspend(const Suspend&) = delete;
  Suspend& operator=(const Suspend&) = delete;
};

#else

inline void begin() {}
inline void tick(bool) {}
inline bool active() { return false; }
inline bool bookOpened(const std::string&, bool, placesync::Place&) { return false; }
inline void pageShown(const std::string&, const placesync::Place&, uint16_t, uint16_t, bool, bool) {}
inline void bookClosed(const std::string&) {}
inline void bookMoved(const std::string&, const std::string&) {}
inline bool takeServerPlace(const std::string&, ServerPlace&) { return false; }
inline void followed(const ServerPlace&) {}
inline void dismissed(const ServerPlace&) {}
inline void agreed(const ServerPlace&) {}
inline bool keepsPlaces() { return false; }
inline void recordSynced(const std::string&, const std::string&, const placesync::Place&, const placesync::Remote&) {}
inline bool sleepMayUpload(const std::string&, const std::string&, const placesync::Place&, const placesync::Remote*,
                           size_t) {
  return true;
}
inline void stop() {}
class Suspend {};

#endif

}  // namespace autosync
