#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Decides when the Wi-Fi station joins, retries and turns off. No hardware access:
// src/network/WifiService feeds it what the radio reports and carries out the answer.
namespace wifipolicy {

constexpr uint32_t FIRST_JOIN_TIMEOUT_MS = 15000;
constexpr uint32_t NEXT_JOIN_TIMEOUT_MS = 7000;
constexpr uint32_t SLEEP_JOIN_TIMEOUT_MS = 10000;
constexpr size_t SLEEP_MAX_JOINS = 2;
constexpr uint32_t SCAN_TIMEOUT_MS = 10000;
constexpr uint32_t SCAN_RETRY_MS = 500;
constexpr uint8_t SCAN_TRIES = 4;
constexpr uint32_t LINK_LOST_MS = 10000;  // the driver reconnects by itself first
constexpr uint32_t IDLE_OFF_MS = 3 * 60 * 1000;
constexpr uint32_t RETRY_MS[] = {5000, 15000, 30000, 60000, 120000, 300000};

struct Network {
  std::string ssid;
  std::string password;
};

struct Seen {
  std::string ssid;
  int rssi;
};

enum class Link : uint8_t { Pending, Up, Failed };
enum class Scan : uint8_t { Running, Done, Failed };

struct Inputs {
  // Who holds a connection request right now.
  bool user = false;          // the user started something that needs the network
  bool background = false;    // automatic work
  bool sleep = false;         // work on the way into deep sleep
  uint32_t userRequests = 0;  // counts user requests; a new one retries at once

  bool sleeping = false;    // only `sleep` requests start a join
  bool blocked = false;     // something else owns the radio
  bool mayStart = false;    // the caller is ready for the radio to come up
  bool batteryLow = false;  // no background or sleep joins
  bool preferOff = false;   // drop an unused link now, not after the idle time

  Link link = Link::Pending;
  Scan scan = Scan::Running;
  const std::vector<Seen>* seen = nullptr;  // valid when scan is Done
};

enum class Op : uint8_t { None, Scan, Join, Drop, RadioOff };

struct Action {
  Op op = Op::None;
  Network network;  // for Join
};

enum class State : uint8_t {
  Off,         // nobody asks and no link
  Connecting,  // a request is being served
  Connected,
  Failed,   // no saved network worked; retries while the request is held
  Blocked,  // Bluetooth, the card or the battery comes first
};

class Policy {
 public:
  // Call before the first step and whenever the saved networks change.
  void setSaved(const std::vector<Network>& networks, const std::string& lastSsid);
  Action step(const Inputs& in, uint32_t nowMs);
  // The radio is back after somebody else drove it. `ssid` is empty without a link.
  void adopt(const std::string& ssid, uint32_t nowMs);

  State state() const { return state_; }
  // The network being joined or joined; empty otherwise.
  const std::string& ssid() const { return ssid_; }
  bool radioOn() const { return radioOn_; }

 private:
  enum class Phase : uint8_t { Rest, Scanning, Joining, Connected };

  const Network* find(const std::string& ssid) const;
  Action beginRound(const Inputs& in, uint32_t now);
  Action startScan(uint32_t now);
  Action join(const Network& network, const Inputs& in, uint32_t now);
  Action joinNext(const Inputs& in, uint32_t now);
  Action fail(uint32_t now);
  Action radioOff(State state);

  std::vector<Network> saved_;
  std::string lastSsid_;
  bool savedKnown_ = false;
  bool savedChanged_ = false;

  Phase phase_ = Phase::Rest;
  State state_ = State::Off;
  bool radioOn_ = false;
  std::string ssid_;
  std::string password_;  // of the join in progress, to notice an edit
  std::vector<std::string> tried_;
  std::vector<std::string> candidates_;  // visible saved networks, best last
  bool scanned_ = false;
  uint8_t scanTries_ = 0;
  uint32_t scanRetryAt_ = 0;
  uint32_t since_ = 0;  // start of the scan or join
  uint32_t timeout_ = 0;
  uint32_t failures_ = 0;  // rounds without a link, in a row
  uint32_t failedAt_ = 0;
  uint32_t userRequests_ = 0;
  bool sleeping_ = false;
  bool lost_ = false;
  uint32_t lostAt_ = 0;
  bool idle_ = false;
  uint32_t idleAt_ = 0;
};

}  // namespace wifipolicy
