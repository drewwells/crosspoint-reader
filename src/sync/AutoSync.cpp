#include "AutoSync.h"

#ifdef BOARD_HAS_PSRAM

#include <Arduino.h>
#include <BuildScratch.h>
#include <CrossPointPosition.h>
#include <CutRename.h>
#include <Epub.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <KOReaderCredentialStore.h>
#include <KOReaderDocumentId.h>
#include <KOReaderSyncClient.h>
#include <Logging.h>
#include <ProgressMapper.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>

#include "SyncEngine.h"
#include "SyncRequest.h"
#include "network/WifiService.h"

namespace autosync {
namespace {

constexpr char STORE_PATH[] = "/.crosspoint/placesync.bin";
constexpr char STORE_TMP_PATH[] = "/.crosspoint/placesync.bin.tmp";
constexpr char STORE_BACKUP_PATH[] = "/.crosspoint/placesync.bin.bak";
constexpr size_t STORE_CAP = 64 * 1024;
// The task runs the mapper and one TLS request; it exists only while there is work.
constexpr uint32_t TASK_STACK = 16384;
// Free internal memory needed to start a sync: its stack and TLS session held 45 to 55 KB, a
// chapter build beside it 15 to 25 KB, and calm levels with Wi-Fi on were 99 to 112 KB. 80 KB was
// chosen when the radio also took 80 KB of internal memory in bursts, which now go to PSRAM; to
// be looked at again after a measured run.
constexpr size_t MIN_INTERNAL_FREE = 80 * 1024;
// A shortage lasting this long is backed off like a failure, which lets the radio go.
constexpr uint32_t MEMORY_WAIT_MS = 10000;
constexpr uint32_t ACCOUNT_CHECK_MS = 500;
constexpr uint32_t SAVE_DELAY_MS = 5000;
// A failed save is tried again after this, doubling while the card keeps refusing.
constexpr uint32_t SAVE_RETRY_MS = 5000;
constexpr uint32_t SAVE_RETRY_MAX_MS = 5 * 60 * 1000;
constexpr int STOP_SAVE_ATTEMPTS = 3;

// cardMutex is held across every card access made here, never across the network.
// stateMutex guards what follows it and is only held briefly. Order: cardMutex, stateMutex.
std::mutex cardMutex;
std::mutex stateMutex;
placesync::Store store;
placesync::OpenBook openBook;
placesync::Gate gate;
ServerPlace offer;
bool offerReady = false;
bool dirty = false;
bool dirtyUrgent = false;
uint32_t saveFailedAt = 0;
uint32_t saveRetryMs = 0;  // 0: the last save did not fail
std::string account;
std::string settings;  // changes with anything that could fix a refused sign-in

std::atomic<bool> running{false};
std::atomic<bool> stopped{false};
std::atomic<int> suspended{0};
wifiservice::Lease lease;  // main loop only

struct Job {
  std::string path;  // empty: only save the store
  placesync::Entry snapshot;
  bool open = false;
  std::string settings;
};

void refreshAccount() {
  std::string name;
  std::string key;
  if (KOREADER_STORE.hasCredentials()) {
    name = SyncRequest::account();
    key = name + '\n' + KOREADER_STORE.getMd5Password() +
          static_cast<char>('0' + static_cast<int>(KOREADER_STORE.getMatchMethod())) +
          static_cast<char>('0' + static_cast<int>(KOREADER_STORE.getServerType()));
  }
  std::lock_guard<std::mutex> lock(stateMutex);
  account = std::move(name);
  settings = std::move(key);
}

// stateMutex held.
void saveFailed() {
  saveFailedAt = millis();
  saveRetryMs = saveRetryMs == 0 ? SAVE_RETRY_MS : std::min(saveRetryMs * 2, SAVE_RETRY_MAX_MS);
}

// cardMutex held.
void writeStore() {
  std::string data;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (!dirty) return;
    // Cleared before the write: a change made while it runs marks the records again.
    dirty = dirtyUrgent = false;
    data = store.encode();
  }
  Storage.ensureDirectoryExists("/.crosspoint");
  // The temporary file is truncated and the replace removes: neither may meet a cut rename's second name.
  bool written = cutRename::park(STORE_PATH);
  if (written) {
    HalFile file;
    written =
        Storage.openFileForWrite("PSY", STORE_TMP_PATH, file) && file.write(data.data(), data.size()) == data.size();
    if (written) {
      file.flush();
      written = file.close();
    }
  }
  written = written && Storage.replaceFile(STORE_TMP_PATH, STORE_PATH);
  if (!written) LOG_ERR("PSY", "Could not save the sync records");
  std::lock_guard<std::mutex> lock(stateMutex);
  if (written) {
    saveRetryMs = 0;
  } else {
    // Urgency is left to a later change: this one waits its turn.
    dirty = true;
    saveFailed();
  }
}

void save() {
  std::lock_guard<std::mutex> card(cardMutex);
  writeStore();
}

class DeviceIo final : public placesync::Io {
 public:
  DeviceIo(const Job& job) : job(job) {}

  placesync::Reply open(const placesync::Entry& entry, std::string& document,
                        placesync::Tolerance& tolerance) override {
    std::lock_guard<std::mutex> card(cardMutex);
    if (cancelled()) return placesync::Reply::Cancelled;
    if (!Storage.exists(entry.path.c_str())) return placesync::Reply::Unreadable;
    // A closed book may have been replaced since its place was noted.
    const placesync::Reply same = sameFile(entry.path);
    if (same != placesync::Reply::Ok) return same;
    epub = std::make_shared<Epub>(entry.path, "/.crosspoint");
    // As the manual sync does: metadata only, and no cache rebuild when it is missing.
    if (!epub->load(false, true)) return placesync::Reply::Unreadable;
    document = syncEngine::documentId(entry.path);
    if (document.empty()) return placesync::Reply::Unreadable;
    this->document = document;
    tolerance = placesync::toleranceFor(epub->getBookSize());
    return placesync::Reply::Ok;
  }

  placesync::Reply fetch(const std::string& id, placesync::Remote& remote) override {
    KOReaderProgress progress{};
    const auto result = KOReaderSyncClient::getProgress(id, progress);
    if (result == KOReaderSyncClient::NOT_FOUND) return placesync::Reply::None;
    if (result != KOReaderSyncClient::OK) return failure(result);

    std::lock_guard<std::mutex> card(cardMutex);
    if (cancelled()) return placesync::Reply::Cancelled;
    const float pct = progress.percentage > 0.0f ? std::min(progress.percentage, 1.0f) : 0.0f;
    const CrossPointPosition position = ProgressMapper::toContentPosition(epub, {progress.progress, pct});
    // An answer that names no place must not send the reader to the start.
    if (!position.hasVisibleTextOffset && pct <= 0.0f) return placesync::Reply::None;
    remote.xpath = progress.progress;
    remote.place = {};
    remote.place.pct = pct;
    if (position.hasResolvedSpineIndex) {
      remote.place.spine = static_cast<uint16_t>(position.spineIndex);
      remote.place.hasOffset = position.hasVisibleTextOffset;
      remote.place.offset = position.visibleTextOffset;
    } else {
      const int spine = epub->getSpineIndexForSize(static_cast<size_t>(pct * epub->getBookSize()));
      remote.place.spine = static_cast<uint16_t>(std::max(0, spine));
    }
    return placesync::Reply::Ok;
  }

  placesync::Reply send(const placesync::Entry& entry, placesync::Remote& sent) override {
    KOReaderProgress progress;
    {
      std::lock_guard<std::mutex> card(cardMutex);
      if (cancelled()) return placesync::Reply::Cancelled;
      CrossPointPosition position{entry.current.spine, entry.page, entry.pages};
      position.hasResolvedSpineIndex = true;
      position.hasVisibleTextOffset = entry.current.hasOffset;
      position.visibleTextOffset = entry.current.offset;
      const SavedProgressPosition saved = ProgressMapper::toSavedProgress(epub, position);
      progress = syncEngine::localProgress(document, entry.path, epub.get(), position, saved);
      // The mapping read the file at the path: it must still be the book the place was noted in.
      const placesync::Reply same = sameFile(entry.path);
      if (same != placesync::Reply::Ok) return same;

      // Noted on the card before it leaves: if the answer is never recorded, the next fetch
      // still knows the server's place as ours.
      placesync::Place place = entry.current;
      place.pct = progress.percentage;
      {
        std::lock_guard<std::mutex> state(stateMutex);
        placesync::Entry* live = store.find(job.path);
        if (!live || live->syncs != job.snapshot.syncs) return placesync::Reply::Cancelled;
        placesync::sending(*live, document, progress.progress, place);
        dirty = true;
      }
      writeStore();
    }
    if (cancelled()) return placesync::Reply::Cancelled;
    const auto result = KOReaderSyncClient::updateProgress(progress);
    if (result != KOReaderSyncClient::OK) return failure(result);
    sent.xpath = progress.progress;
    sent.place = entry.current;
    sent.place.pct = progress.percentage;
    return placesync::Reply::Ok;
  }

  void confirmed(const placesync::Remote& remote) override {
    std::lock_guard<std::mutex> lock(stateMutex);
    placesync::Entry* live = store.find(job.path);
    if (live && live->syncs == job.snapshot.syncs && placesync::confirmSent(*live, remote)) dirty = dirtyUrgent = true;
  }

  bool cancelled() override {
    if (stopped.load() || suspended.load() > 0) return true;
    std::lock_guard<std::mutex> lock(stateMutex);
    const placesync::Entry* live = store.find(job.path);
    return !live || live->syncs != job.snapshot.syncs;
  }

 private:
  // cardMutex held. Ok: the file at the path is still the record's. A changed file drops the
  // record and cancels this sync.
  placesync::Reply sameFile(const std::string& path) {
    const std::string content = KOReaderDocumentId::calculate(path);
    if (content.empty()) return placesync::Reply::Unreadable;
    std::lock_guard<std::mutex> state(stateMutex);
    placesync::Entry* live = store.find(job.path);
    if (!live || !placesync::replaced(*live, content)) return placesync::Reply::Ok;
    dirty = dirtyUrgent = true;
    return placesync::Reply::Cancelled;
  }

  static placesync::Reply failure(const KOReaderSyncClient::Error error) {
    return error == KOReaderSyncClient::AUTH_FAILED || error == KOReaderSyncClient::NO_CREDENTIALS
               ? placesync::Reply::Refused
               : placesync::Reply::Retry;
  }

  const Job& job;
  std::shared_ptr<Epub> epub;
  std::string document;
};

void finish(const Job& job, const placesync::Outcome& outcome, const bool bookExists) {
  using Kind = placesync::Outcome::Kind;
  std::lock_guard<std::mutex> lock(stateMutex);
  placesync::Entry* live = store.find(job.path);
  if (!live || !placesync::apply(*live, job.snapshot, outcome)) return;
  const bool isOpen = openBook.path == job.path;
  switch (outcome.kind) {
    case Kind::Cancelled:
      return;
    case Kind::Retry:
      gate.failed(millis());
      return;
    case Kind::Refused:
      gate.refused(job.settings);
      return;
    case Kind::Unreadable:
      // A book that is there but will not load keeps its pending place.
      placesync::unreadable(store, openBook, job.path, bookExists);
      dirty = dirtyUrgent = true;
      return;
    case Kind::Follow:
    case Kind::Ask:
      gate.succeeded();
      if (isOpen) {
        offer = {job.path, outcome.remote, outcome.kind == Kind::Ask};
        offerReady = true;
        openBook.offering = true;
      }
      break;
    default:
      gate.succeeded();
      break;
  }
  if (isOpen) openBook.fetchDue = false;
  dirty = dirtyUrgent = true;
}

void run(const Job& job) {
  if (job.path.empty()) {
    save();
    return;
  }
  // Loans of the framebuffer come and go on other tasks.
  buildscratch::neverClaimOnThisTask();
  DeviceIo io(job);
  const placesync::Outcome outcome = placesync::sync(job.snapshot, job.open, io);
  bool bookExists = true;
  if (outcome.kind == placesync::Outcome::Kind::Unreadable) {
    std::lock_guard<std::mutex> card(cardMutex);
    // Once stopped the card is not asked, and no record is dropped.
    bookExists = stopped.load() || Storage.exists(job.path.c_str());
  }
  finish(job, outcome, bookExists);
  {
    // Checked under the lock stop() waits on: no write starts after it.
    std::lock_guard<std::mutex> card(cardMutex);
    if (!stopped.load()) writeStore();
  }
  LOG_INF("PSY", "Sync done: result=%d, stack unused %u", static_cast<int>(outcome.kind),
          static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
}

void taskMain(void* argument) {
  {
    const std::unique_ptr<Job> job(static_cast<Job*>(argument));
    run(*job);
  }
  running.store(false);
  vTaskDelete(nullptr);
}

void start(std::unique_ptr<Job> job) {
  running.store(true);
  // Lowest priority, on the core that does not draw.
  if (xTaskCreatePinnedToCore(taskMain, "placesync", TASK_STACK, job.get(), tskIDLE_PRIORITY, nullptr, 0) != pdPASS) {
    running.store(false);
    LOG_ERR("PSY", "Failed to start the sync task");
    std::lock_guard<std::mutex> lock(stateMutex);
    gate.failed(millis());
    // A save that never ran waits like a failed one, not for the next pass.
    if (dirty) saveFailed();
    return;
  }
  job.release();  // the task owns it now
}

}  // namespace

void begin() {
  std::string data;
  std::string backup;
  bool stale = false;
  const bool alone = cutRename::park(STORE_PATH);
  const bool read = Storage.readFileToString("PSY", STORE_PATH, STORE_CAP, data);
  // The backup is what an interrupted replace leaves behind.
  const bool readBackup = Storage.readFileToString("PSY", STORE_BACKUP_PATH, STORE_CAP, backup);
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (read && store.decode(data)) {
      // The next replace would put it back over the file for a moment.
      stale = alone && readBackup;
    } else if (!(readBackup && store.decode(backup)) && (read || readBackup)) {
      LOG_ERR("PSY", "Sync records unreadable; starting empty");
    }
  }
  if (stale) Storage.remove(STORE_BACKUP_PATH);
  refreshAccount();
}

bool active() { return KOREADER_STORE.hasCredentials() && KOREADER_STORE.getAutoSync(); }

void tick(const bool bluetoothFirst) {
  if (stopped.load()) return;
  static uint32_t accountCheckedAt = 0;
  if (millis() - accountCheckedAt >= ACCOUNT_CHECK_MS) {
    accountCheckedAt = millis();
    refreshAccount();
  }
  if (running.load()) return;
  // Read after the task is seen gone: a failure it stamped is never later than this.
  const uint32_t now = millis();

  const bool enabled = active();
  auto job = std::unique_ptr<Job>();
  std::string due;
  bool saveDue;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    const placesync::Entry* open = openBook.path.empty() ? nullptr : store.find(openBook.path);
    // Switched on, or another account, while the book was already open.
    placesync::Entry* added = nullptr;
    if (enabled && !openBook.path.empty() && (!open || open->account != account)) {
      added = store.use(openBook.path, account);
    }
    if (added) {
      placesync::replaced(*added, openBook.content);  // a new record only takes note of it
      openBook.fetchDue = true;
      openBook.shown = false;  // wait for the page to report its place
    }
    if (enabled && !bluetoothFirst && suspended.load() == 0 && gate.allows(now, settings)) {
      due = placesync::nextDue(store, account, openBook, now);
    }
    // An urgent change does not sit out a long wait, but it does not hurry past the first one.
    saveDue = dirty && (saveRetryMs != 0 ? now - saveFailedAt >= (dirtyUrgent ? SAVE_RETRY_MS : saveRetryMs)
                                         : dirtyUrgent || now - openBook.movedAt >= SAVE_DELAY_MS);
  }

  // Held from when there is something to sync until it is done; the service joins and retries.
  if (due.empty()) {
    lease.drop();
  } else {
    lease.hold(wifiservice::Reason::Background);
  }
  bool online = !due.empty() && wifiservice::state() == wifiservice::State::Connected && WiFi.status() == WL_CONNECTED;
  // Internal memory only: the default heap counts PSRAM, which the stack and radio cannot use.
  // Nothing is changed by waiting, so what is due stays due.
  static bool wasShort = false;
  static uint32_t shortSince = 0;
  if (online && HalMemory::getInternalHeap().freeBytes < MIN_INTERNAL_FREE) {
    online = false;
    if (!wasShort) shortSince = now;
    wasShort = true;
    if (now - shortSince >= MEMORY_WAIT_MS) {
      wasShort = false;
      LOG_INF("PSY", "Sync put off: low memory");
      std::lock_guard<std::mutex> lock(stateMutex);
      gate.failed(now);
    }
  } else {
    wasShort = false;
  }
  if (!online && !saveDue) return;

  job = std::make_unique<Job>();
  if (online) {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (const placesync::Entry* entry = store.find(due)) {
      job->path = due;
      job->snapshot = *entry;
      job->open = openBook.path == due;
      job->settings = settings;
    }
  }
  start(std::move(job));
}

bool bookOpened(const std::string& path, const bool hasSavedPlace, placesync::Place& unsent) {
  refreshAccount();
  // Reads a few blocks of the file, before the lock.
  const std::string content = KOREADER_STORE.hasCredentials() ? KOReaderDocumentId::calculate(path) : std::string();
  std::lock_guard<std::mutex> lock(stateMutex);
  openBook = {};
  openBook.path = path;
  openBook.content = content;
  openBook.fetchDue = true;
  offerReady = false;
  if (account.empty()) return false;
  // Creating the entry even while switched off keeps records for the manual sync.
  placesync::Entry* entry = store.use(path, account);
  if (!entry) return false;
  entry->held = false;
  if (placesync::replaced(*entry, content)) {
    dirty = dirtyUrgent = true;
    return false;
  }
  if (hasSavedPlace) return false;
  if (placesync::openedBlank(*entry)) {
    unsent = entry->current;
    return true;
  }
  dirty = dirtyUrgent = true;
  return false;
}

void pageShown(const std::string& path, const placesync::Place& place, const uint16_t page, const uint16_t pages,
               const bool userMoved, const bool hadPlace) {
  const bool enabled = active();
  std::lock_guard<std::mutex> lock(stateMutex);
  if (openBook.path != path) return;
  if (userMoved) {
    openBook.movedAt = millis();
    openBook.loadFailed = false;
  }
  placesync::Entry* entry = enabled ? store.find(path) : nullptr;
  if (!entry) return;
  openBook.shown = true;
  const bool wasMoved = entry->moved;
  const bool changed = userMoved || !placesync::samePage(entry->current, place) || entry->page != page;
  placesync::shown(*entry, place, page, pages, userMoved, hadPlace);
  if (changed) dirty = true;
  if (entry->moved && !wasMoved) dirtyUrgent = true;
}

void bookClosed(const std::string& path) {
  std::lock_guard<std::mutex> lock(stateMutex);
  if (openBook.path != path) return;
  openBook = {};
  offerReady = false;
  if (dirty) dirtyUrgent = true;
}

void bookMoved(const std::string& from, const std::string& to) {
  std::lock_guard<std::mutex> lock(stateMutex);
  if (openBook.path == from) openBook.path = to;
  if (store.rename(from, to)) dirty = dirtyUrgent = true;
}

bool takeServerPlace(const std::string& path, ServerPlace& out) {
  std::lock_guard<std::mutex> lock(stateMutex);
  if (!offerReady || offer.path != path) return false;
  offerReady = false;
  out = offer;
  return true;
}

namespace {
void answered(const ServerPlace& place, void (*record)(placesync::Entry&, const placesync::Remote&)) {
  std::lock_guard<std::mutex> lock(stateMutex);
  if (openBook.path == place.path) openBook.offering = false;
  if (placesync::Entry* entry = store.find(place.path)) {
    record(*entry, place.remote);
    dirty = dirtyUrgent = true;
  }
}
}  // namespace

void followed(const ServerPlace& place) { answered(place, placesync::followed); }

void dismissed(const ServerPlace& place) { answered(place, placesync::dismissed); }

void agreed(const ServerPlace& place) {
  answered(place, [](placesync::Entry& entry, const placesync::Remote& remote) {
    placesync::recordSync(entry, entry.current, remote);
  });
}

bool keepsPlaces() { return KOREADER_STORE.hasCredentials(); }

void recordSynced(const std::string& path, const std::string& document, const placesync::Place& local,
                  const placesync::Remote& remote) {
  refreshAccount();
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (account.empty()) return;
    placesync::Entry* entry = store.use(path, account);
    if (!entry) return;
    if (openBook.path == path) placesync::replaced(*entry, openBook.content);
    entry->document = document;
    placesync::recordSync(*entry, local, remote);
    entry->current = local;
    entry->hasPlace = true;
    if (openBook.path == path) {
      openBook.offering = false;
      offerReady = false;
    }
    dirty = dirtyUrgent = true;
    // The server answered: an earlier failure is over.
    gate.succeeded();
  }
  save();
}

bool sleepMayUpload(const std::string& path, const std::string& document, const placesync::Place& local,
                    const placesync::Remote* remote, const size_t bookBytes) {
  if (!active()) return true;
  refreshAccount();
  std::lock_guard<std::mutex> lock(stateMutex);
  const placesync::Entry* entry = store.find(path);
  // Unanswered after the file changed: nothing is sent over a place the server holds.
  if (entry && entry->account == account && entry->ask && remote) return false;
  if (entry && (entry->account != account || !entry->synced || entry->document != document)) entry = nullptr;
  return placesync::mayUploadAtSleep(entry, local, remote, placesync::toleranceFor(bookBytes));
}

void stop() {
  stopped.store(true);
  // Waits out a card step of the task; it never holds the card while on the network.
  {
    std::lock_guard<std::mutex> card(cardMutex);
  }
  lease.drop();
  // Nothing retries after this. No wait between tries: sleep is not held up.
  for (int attempt = 0; attempt < STOP_SAVE_ATTEMPTS; attempt++) save();
}

Suspend::Suspend() { suspended++; }
Suspend::~Suspend() { suspended--; }

}  // namespace autosync

#endif  // BOARD_HAS_PSRAM
