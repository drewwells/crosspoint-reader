#pragma once

#include <WifiPolicy.h>

#include <cstdint>
#include <string>
#include <vector>

// The station connection on boards with PSRAM. Features hold a Lease while they need the
// network; a task joins a saved network, retries, and turns the radio off when no lease is
// left. Boards without PSRAM have no service: everything here does nothing and each screen
// manages Wi-Fi itself, restarting when it is left.
namespace wifiservice {

// Who asks. Background and Sleep do not join below 20% battery.
//
// Keep a lease for as long as the work is wanted and drop it when it is done; a held lease
// keeps the radio on once connected. After Failed there is nothing to do: the service retries
// with growing waits, with the radio off and the CPU free to slow down in between, and dropping
// and retaking a Background lease does not shorten the wait. Taking a User lease retries at
// once. Blocked clears by itself too (Bluetooth, battery, card).
using Reason = wifipolicy::Reason;

#ifdef BOARD_HAS_PSRAM
constexpr bool kPersists = true;
#else
constexpr bool kPersists = false;
#endif

enum class State : uint8_t { Off, Connecting, Connected, Failed, Blocked };

struct MainLoop {
  bool radioBusy;  // Bluetooth holds the radio, or the card is handed to USB
  bool preferOff;  // an unused link goes now: Bluetooth is waiting for the radio
};

#ifdef BOARD_HAS_PSRAM

// A connection request. Any task may hold one; it never blocks on the radio.
class Lease {
 public:
  Lease() = default;
  ~Lease() { drop(); }
  Lease(const Lease&) = delete;
  Lease& operator=(const Lease&) = delete;
  void hold(Reason reason);
  void drop();

 private:
  bool held_ = false;
  Reason reason_ = Reason::User;
};

// Exclusive use of the radio for code that drives it itself (network list, hotspot).
// The service makes no Wi-Fi calls until it is given back, then keeps a link it finds.
class Radio {
 public:
  Radio() = default;
  ~Radio() { give(); }
  Radio(const Radio&) = delete;
  Radio& operator=(const Radio&) = delete;
  void take();  // may wait for the Wi-Fi call in progress
  void give();

 private:
  bool taken_ = false;
};

// Held while Bluetooth is wanted on a screen of its own: the service turns the radio off and
// leaves it off. Poll radioIsOff() before starting Bluetooth; neither call blocks.
class Yield {
 public:
  Yield() = default;
  ~Yield() { give(); }
  Yield(const Yield&) = delete;
  Yield& operator=(const Yield&) = delete;
  void take();
  void give();

 private:
  bool taken_ = false;
};
bool radioIsOff();

void begin();  // once, from setup()

State state();
std::string ssid();  // the network being joined or joined

// Once per main-loop pass: saved networks, battery and CPU speed are read and set here, so the
// service task never touches the card.
void tick(const MainLoop& loop);
// A lease wants the radio and nothing else holds it.
bool claimsRadio();

// Going into deep sleep: from here on only Sleep leases start a join.
void prepareSleep();
// Stops the service's Wi-Fi calls for good; the caller turns the radio off.
void shutdown();

#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
// Bench tests: join from this list, held in memory, instead of the saved networks. Nothing is
// written to the Wi-Fi file until useSavedNetworks().
void useTestNetworks(std::vector<wifipolicy::Network> networks);
void useSavedNetworks();
#endif

#else

class Lease {
 public:
  static void hold(Reason) {}
  static void drop() {}
};
class Radio {
 public:
  static void take() {}
  static void give() {}
};
class Yield {
 public:
  static void take() {}
  static void give() {}
};
inline bool radioIsOff() { return true; }
inline void begin() {}
inline State state() { return State::Off; }
inline std::string ssid() { return {}; }
inline void tick(const MainLoop&) {}
inline bool claimsRadio() { return false; }
inline void prepareSleep() {}
inline void shutdown() {}
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
inline void useTestNetworks(std::vector<wifipolicy::Network>) {}
inline void useSavedNetworks() {}
#endif

#endif

}  // namespace wifiservice
