#include "WifiService.h"

#ifdef BOARD_HAS_PSRAM

#include <Arduino.h>
#include <HalPowerManager.h>
#include <Logging.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <WifiPolicy.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <mutex>
#include <vector>

#include "WifiCredentialStore.h"
#include "activities/RenderLock.h"
#include "network/WifiStation.h"

namespace wifiservice {
namespace {

constexpr uint32_t POLL_MS = 100;
constexpr uint32_t BATTERY_POLL_MS = 10000;
constexpr uint16_t LOW_BATTERY_PERCENT = 20;

// stateMutex guards everything below it and is only held briefly. radioMutex is held across
// Wi-Fi calls. Order: radioMutex, then stateMutex.
std::mutex radioMutex;
std::mutex stateMutex;
wifipolicy::Policy policy;
int leases[3] = {};
uint32_t userRequests = 0;
int radioTaken = 0;
bool sleeping = false;
bool stopped = false;
bool radioBusy = false;
bool preferOff = false;
bool mayStart = false;
bool batteryLow = false;
State published = State::Off;
std::string publishedSsid;

std::atomic<bool> claimed{false};
TaskHandle_t task = nullptr;

int count(const Reason reason) { return leases[static_cast<int>(reason)]; }
bool anyLease() { return count(Reason::User) + count(Reason::Background) + count(Reason::Sleep) > 0; }

void publish() {
  published = static_cast<State>(policy.state());
  publishedSsid = policy.ssid();
}
static_assert(static_cast<int>(State::Blocked) == static_cast<int>(wifipolicy::State::Blocked));
static_assert(static_cast<int>(State::Failed) == static_cast<int>(wifipolicy::State::Failed));

void execute(const wifipolicy::Action& action) {
  switch (action.op) {
    case wifipolicy::Op::None:
      return;
    case wifipolicy::Op::Scan:
      WiFi.mode(WIFI_STA);
      WiFi.scanDelete();
      WiFi.scanNetworks(true);
      return;
    case wifipolicy::Op::Join:
      LOG_INF("WSVC", "Joining %s", action.network.ssid.c_str());
      wifistation::join(action.network.ssid, action.network.password);
      return;
    case wifipolicy::Op::Drop:
      WiFi.disconnect();
      return;
    case wifipolicy::Op::RadioOff:
      LOG_INF("WSVC", "Radio off");
      WiFi.scanDelete();
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
      return;
  }
}

void poll(std::vector<wifipolicy::Seen>& seen, bool& scanning, bool& modemSleepDue) {
  std::lock_guard<std::mutex> radio(radioMutex);

  wifipolicy::Inputs in;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (stopped || (radioTaken > 0 && !sleeping)) return;
  }
  const wl_status_t status = WiFi.status();
  in.link = status == WL_CONNECTED                                      ? wifipolicy::Link::Up
            : status == WL_CONNECT_FAILED || status == WL_NO_SSID_AVAIL ? wifipolicy::Link::Failed
                                                                        : wifipolicy::Link::Pending;
  if (scanning) {
    const int16_t found = WiFi.scanComplete();
    if (found >= 0) {
      seen.clear();
      seen.reserve(found);
      for (int16_t i = 0; i < found; i++) seen.push_back({WiFi.SSID(i).c_str(), static_cast<int>(WiFi.RSSI(i))});
      WiFi.scanDelete();
      scanning = false;
      in.scan = wifipolicy::Scan::Done;
      in.seen = &seen;
    } else {
      in.scan = found == WIFI_SCAN_RUNNING ? wifipolicy::Scan::Running : wifipolicy::Scan::Failed;
    }
  }

  wifipolicy::Action action;
  bool restoreModemSleep = false;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    in.user = count(Reason::User) > 0;
    in.background = count(Reason::Background) > 0;
    in.sleep = count(Reason::Sleep) > 0;
    in.userRequests = userRequests;
    in.sleeping = sleeping;
    in.blocked = radioBusy;
    in.mayStart = mayStart;
    in.batteryLow = batteryLow;
    in.preferOff = preferOff;
    action = policy.step(in, millis());
    publish();
    // Transfers turn modem sleep off; an unused link gets it back.
    if (anyLease()) {
      modemSleepDue = true;
    } else if (modemSleepDue && published == State::Connected) {
      modemSleepDue = false;
      restoreModemSleep = true;
    }
  }
  if (action.op == wifipolicy::Op::Scan) scanning = true;
  if (action.op == wifipolicy::Op::Join || action.op == wifipolicy::Op::RadioOff) scanning = false;
  execute(action);
  if (restoreModemSleep) WiFi.setSleep(true);
}

void taskLoop(void*) {
  std::vector<wifipolicy::Seen> seen;
  bool scanning = false;
  bool modemSleepDue = false;
  while (true) {
    bool idle;
    {
      std::lock_guard<std::mutex> lock(stateMutex);
      idle = !anyLease() && published == State::Off;
    }
    // With the radio off and nobody asking, only a lease or a returned radio wakes the task.
    ulTaskNotifyTake(pdTRUE, idle ? portMAX_DELAY : pdMS_TO_TICKS(POLL_MS));
    poll(seen, scanning, modemSleepDue);
  }
}

void wake() {
  if (task) xTaskNotifyGive(task);
}

// Card reads and writes for the service, on the main loop. Skips the pass when a render holds
// the lock: the card shares the display's bus on some boards.
void syncStore(const bool needed, const State now, const std::string& network) {
  static bool loaded = false;
  static uint32_t seenRevision = 0;
  static std::string savedLast;

  if (needed && !loaded) {
    RenderLock lock(RenderLock::Mode::Try);
    if (!lock.ownsLock()) return;
    WIFI_STORE.loadFromFile();
    loaded = true;
    seenRevision = WIFI_STORE.revision() - 1;
  }
  if (!loaded) return;

  if (now == State::Connected && !network.empty() && network != savedLast) {
    RenderLock lock(RenderLock::Mode::Try);
    if (!lock.ownsLock()) return;
    WIFI_STORE.setLastConnectedSsid(network);
    savedLast = network;
    trustedtime::startSync();
  } else if (now != State::Connected) {
    savedLast.clear();
  }

  const uint32_t revision = WIFI_STORE.revision();
  if (revision == seenRevision) return;
  seenRevision = revision;
  std::vector<wifipolicy::Network> networks;
  const size_t total = WIFI_STORE.getCredentialCount();
  networks.reserve(total);
  for (size_t i = 0; i < total; i++) {
    if (auto cred = WIFI_STORE.getCredentialAt(i)) {
      networks.push_back({std::move(cred->ssid), std::move(cred->password)});
    }
  }
  const std::string last = WIFI_STORE.getLastConnectedSsid();
  std::lock_guard<std::mutex> lock(stateMutex);
  policy.setSaved(networks, last);
}

}  // namespace

void Lease::hold(const Reason reason) {
  if (held_) return;
  held_ = true;
  reason_ = reason;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    leases[static_cast<int>(reason)]++;
    if (reason == Reason::User) userRequests++;
    // The last answer was for an earlier request.
    if (published != State::Connected) published = State::Connecting;
  }
  wake();
}

void Lease::drop() {
  if (!held_) return;
  held_ = false;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    leases[static_cast<int>(reason_)]--;
  }
  wake();
}

void Radio::take() {
  if (taken_) return;
  taken_ = true;
  std::lock_guard<std::mutex> radio(radioMutex);
  std::lock_guard<std::mutex> lock(stateMutex);
  radioTaken++;
}

void Radio::give() {
  if (!taken_) return;
  taken_ = false;
  std::lock_guard<std::mutex> radio(radioMutex);
  const bool up = WiFi.status() == WL_CONNECTED;
  const std::string network = up ? std::string(WiFi.SSID().c_str()) : std::string();
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (--radioTaken > 0 || stopped) return;
    policy.adopt(network, millis());
    publish();
  }
  wake();
}

void begin() {
  if (task) return;
  // 6 KB: esp_wifi init and start run on the calling task.
  if (xTaskCreate(taskLoop, "wifisvc", 6144, nullptr, 1, &task) != pdPASS) {
    task = nullptr;
    LOG_ERR("WSVC", "Failed to start the Wi-Fi task");
  }
}

State state() {
  std::lock_guard<std::mutex> lock(stateMutex);
  return published;
}

std::string ssid() {
  std::lock_guard<std::mutex> lock(stateMutex);
  return publishedSsid;
}

void tick(const MainLoop& loop) {
  static uint32_t batteryReadAt = 0;
  static bool batteryRead = false;

  bool needed;
  bool checkBattery;
  State now;
  std::string network;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    needed = anyLease();
    checkBattery = count(Reason::Background) + count(Reason::Sleep) > 0;
    now = published;
    network = publishedSsid;
  }

  bool low = false;
  if (checkBattery) {
    static bool lastLow = false;
    if (!batteryRead || millis() - batteryReadAt >= BATTERY_POLL_MS) {
      batteryRead = true;
      batteryReadAt = millis();
      // A failed reading is not a low battery.
      uint16_t percent = 0;
      lastLow = powerManager.readBatteryPercentage(percent) && percent < LOW_BATTERY_PERCENT;
    }
    low = lastLow;
  }

  if (!loop.radioBusy) syncStore(needed, now, network);

  // The CPU must be at full speed before the task starts the radio.
  const bool claim = needed && !loop.radioBusy;
  claimed.store(claim);
  powerManager.setRadioClaimed(claim);
  if (claim) powerManager.setPowerSaving(false);

  std::lock_guard<std::mutex> lock(stateMutex);
  radioBusy = loop.radioBusy;
  preferOff = loop.preferOff;
  mayStart = claim;
  batteryLow = low;
}

bool claimsRadio() { return claimed.load(); }

void prepareSleep() {
  std::lock_guard<std::mutex> lock(stateMutex);
  sleeping = true;
}

void shutdown() {
  std::lock_guard<std::mutex> radio(radioMutex);
  std::lock_guard<std::mutex> lock(stateMutex);
  stopped = true;
}

}  // namespace wifiservice

#endif  // BOARD_HAS_PSRAM
