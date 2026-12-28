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
// How long a hand-picked network waits for the next user request before it is let go.
constexpr uint32_t PICK_GRACE_MS = 2000;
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

// Who asks. Background and Sleep do not join below 20% battery.
enum class Reason : uint8_t { User, Background, Sleep };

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

// Who holds a request and who has the radio. Not thread safe; the caller locks.
class Requests {
 public:
  void hold(Reason reason);
  void drop(Reason reason);
  bool any() const { return count(Reason::User) + count(Reason::Background) + count(Reason::Sleep) > 0; }
  // Background or sleep work is waiting, which a low battery refuses.
  bool anyAutomatic() const { return count(Reason::Background) + count(Reason::Sleep) > 0; }

  // Somebody else drives the radio. Ignored once sleeping: that screen is going away.
  void borrow() { borrowed_++; }
  // True when the last borrower gave the radio back.
  bool giveBack();
  bool serviceMayDrive(bool sleeping) const { return sleeping || borrowed_ == 0; }

  // Somebody needs the radio off (Bluetooth). Ignored once sleeping, as above.
  void yield() { yields_++; }
  void unyield();
  bool mustBeOff(bool sleeping) const { return !sleeping && yields_ > 0; }

  // Sets user, background, sleep and userRequests.
  void fill(Inputs& in) const;

 private:
  int count(const Reason reason) const { return held_[static_cast<int>(reason)]; }

  int held_[3] = {};
  int borrowed_ = 0;
  int yields_ = 0;
  uint32_t userRequests_ = 0;
};

class Policy {
 public:
  // Call before the first step and whenever the saved networks change.
  void setSaved(const std::vector<Network>& networks, const std::string& lastSsid);
  // Saved networks without a password are joined only when this is on. Off at first.
  void setAutoJoinOpen(bool on);
  // Whether the current link may be joined again by itself once it drops.
  bool mayRejoin() const { return phase_ != Phase::Connected || picked(ssid_) || find(ssid_) != nullptr; }
  Action step(const Inputs& in, uint32_t nowMs);
  // Whether the next steps need the radio. False between retries, so the caller can leave the
  // CPU slow and the radio to others while a request is still held. Ignores `blocked`.
  bool needsRadio(const Inputs& in, uint32_t nowMs) const;
  // The radio is back after somebody else drove it. `ssid` is empty without a link. A network
  // named here was picked by hand: while a user request is held, only that one is joined,
  // whether or not it is saved.
  void adopt(const std::string& ssid, uint32_t nowMs, const std::string& password = {});

  State state() const { return state_; }
  // The network being joined or joined; empty otherwise.
  const std::string& ssid() const { return ssid_; }
  bool radioOn() const { return radioOn_; }

 private:
  enum class Phase : uint8_t { Rest, Scanning, Joining, Connected };

  // Picks the networks that may be joined automatically.
  void applySaved();
  const Network* find(const std::string& ssid) const;
  // True once a user request has been seen for the pick, and until that request ends.
  bool pickActive() const { return pickAsked_ && !pick_.ssid.empty(); }
  bool picked(const std::string& ssid) const { return pickActive() && pick_.ssid == ssid; }
  void dropPick();
  void trackPick(const Inputs& in, uint32_t now);
  Action beginRound(const Inputs& in, uint32_t now);
  Action startScan(uint32_t now);
  Action join(const Network& network, const Inputs& in, uint32_t now);
  Action joinNext(const Inputs& in, uint32_t now);
  Action fail(uint32_t now);
  Action radioOff(State state);
  bool waiting(const Inputs& in, uint32_t now) const;

  std::vector<Network> allSaved_;
  std::vector<Network> saved_;  // those to join automatically
  bool autoJoinOpen_ = false;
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
  Network pick_;  // hand-picked network, empty without one
  bool pickAsked_ = false;
  bool pickUnwanted_ = false;
  uint32_t pickUnwantedAt_ = 0;
};

}  // namespace wifipolicy
