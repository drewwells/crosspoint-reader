#pragma once

#include <cstdint>
#include <string>

// The station connection on boards with PSRAM. Features hold a Lease while they need the
// network; a task joins a saved network, retries, and turns the radio off when no lease is
// left. Boards without PSRAM have no service: everything here does nothing and each screen
// manages Wi-Fi itself, restarting when it is left.
namespace wifiservice {

// Who asks. Background and Sleep do not join below 20% battery.
enum class Reason : uint8_t { User, Background, Sleep };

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

#else

class Lease {
 public:
  void hold(Reason) {}
  void drop() {}
};
class Radio {
 public:
  void take() {}
  void give() {}
};
inline void begin() {}
inline State state() { return State::Off; }
inline std::string ssid() { return {}; }
inline void tick(const MainLoop&) {}
inline bool claimsRadio() { return false; }
inline void prepareSleep() {}
inline void shutdown() {}

#endif

}  // namespace wifiservice
