#include "WifiPolicy.h"

#include <algorithm>
#include <iterator>

namespace wifipolicy {

void Requests::hold(const Reason reason) {
  held_[static_cast<int>(reason)]++;
  if (reason == Reason::User) userRequests_++;
}

void Requests::drop(const Reason reason) {
  if (count(reason) > 0) held_[static_cast<int>(reason)]--;
}

bool Requests::giveBack() {
  if (borrowed_ > 0) borrowed_--;
  return borrowed_ == 0;
}

void Requests::unyield() {
  if (yields_ > 0) yields_--;
}

void Requests::fill(Inputs& in) const {
  in.user = count(Reason::User) > 0;
  in.background = count(Reason::Background) > 0;
  in.sleep = count(Reason::Sleep) > 0;
  in.userRequests = userRequests_;
}

// Between retries after a round that found no network.
bool Policy::waiting(const Inputs& in, const uint32_t now) const {
  if (failures_ == 0) return false;
  // No retries at sleep: the reader is on its way down.
  if (in.sleeping) return true;
  constexpr size_t STEPS = sizeof(RETRY_MS) / sizeof(RETRY_MS[0]);
  return now - failedAt_ < RETRY_MS[std::min<size_t>(failures_ - 1, STEPS - 1)];
}

bool Policy::needsRadio(const Inputs& in, const uint32_t now) const {
  if (!(in.sleeping ? in.sleep : (in.user || in.background))) return false;
  if (radioOn_) return true;
  if (in.batteryLow && !in.user) return false;
  if (savedKnown_ && saved_.empty() && !pickActive()) return false;
  // The next step forgets earlier failures for these.
  const bool fresh = in.userRequests != userRequests_ || savedChanged_ || (in.sleeping && !sleeping_);
  return fresh || !waiting(in, now);
}

const Network* Policy::find(const std::string& ssid) const {
  const auto it =
      std::find_if(saved_.begin(), saved_.end(), [&ssid](const Network& network) { return network.ssid == ssid; });
  return it == saved_.end() ? nullptr : &*it;
}

void Policy::setSaved(const std::vector<Network>& networks, const std::string& lastSsid) {
  allSaved_ = networks;
  lastSsid_ = lastSsid;
  applySaved();
  savedKnown_ = true;
}

void Policy::setAutoJoinOpen(const bool on) {
  if (on == autoJoinOpen_) return;
  autoJoinOpen_ = on;
  applySaved();
}

void Policy::applySaved() {
  std::vector<Network> usable;
  usable.reserve(allSaved_.size());
  std::copy_if(allSaved_.begin(), allSaved_.end(), std::back_inserter(usable),
               [this](const Network& network) { return autoJoinOpen_ || !network.password.empty(); });
  const bool same =
      std::equal(usable.begin(), usable.end(), saved_.begin(), saved_.end(),
                 [](const Network& a, const Network& b) { return a.ssid == b.ssid && a.password == b.password; });
  if (!same && savedKnown_) savedChanged_ = true;
  saved_ = std::move(usable);
}

void Policy::dropPick() {
  pick_ = {};
  pickAsked_ = false;
  pickUnwanted_ = false;
}

// A pick lasts as long as the request it was made for. The screen that picked hands over to
// the screen that asked, so a short moment without a request does not end it.
void Policy::trackPick(const Inputs& in, const uint32_t now) {
  if (pick_.ssid.empty()) return;
  if (in.sleeping) return dropPick();
  if (in.user) {
    pickAsked_ = true;
    pickUnwanted_ = false;
    return;
  }
  if (!pickAsked_) return;
  if (!pickUnwanted_) pickUnwantedAt_ = now;
  pickUnwanted_ = true;
  if (now - pickUnwantedAt_ >= PICK_GRACE_MS) dropPick();
}

void Policy::adopt(const std::string& ssid, const uint32_t nowMs, const std::string& password) {
  dropPick();
  if (!ssid.empty()) pick_ = {ssid, password};
  failures_ = 0;
  lost_ = false;
  idle_ = false;
  idleAt_ = nowMs;
  if (!ssid.empty()) lastSsid_ = ssid;
  ssid_ = ssid;
  // Somebody else may have left the radio on; a later step turns it off if nothing asks.
  radioOn_ = true;
  phase_ = ssid.empty() ? Phase::Rest : Phase::Connected;
  state_ = ssid.empty() ? State::Off : State::Connected;
}

Action Policy::radioOff(const State state) {
  const bool wasOn = radioOn_;
  radioOn_ = false;
  phase_ = Phase::Rest;
  state_ = state;
  ssid_.clear();
  lost_ = false;
  idle_ = false;
  return Action{wasOn ? Op::RadioOff : Op::None, {}};
}

Action Policy::fail(const uint32_t now) {
  failures_++;
  failedAt_ = now;
  return radioOff(State::Failed);
}

Action Policy::startScan(const uint32_t now) {
  phase_ = Phase::Scanning;
  state_ = State::Connecting;
  radioOn_ = true;
  ssid_.clear();
  since_ = now;
  scanTries_ = 1;
  scanRetryAt_ = 0;
  return Action{Op::Scan, {}};
}

Action Policy::join(const Network& network, const Inputs& in, const uint32_t now) {
  timeout_ = in.sleeping ? SLEEP_JOIN_TIMEOUT_MS : tried_.empty() ? FIRST_JOIN_TIMEOUT_MS : NEXT_JOIN_TIMEOUT_MS;
  tried_.push_back(network.ssid);
  ssid_ = network.ssid;
  password_ = network.password;
  phase_ = Phase::Joining;
  state_ = State::Connecting;
  radioOn_ = true;
  since_ = now;
  return Action{Op::Join, network};
}

Action Policy::joinNext(const Inputs& in, const uint32_t now) {
  if (pickActive()) return fail(now);
  if (in.sleeping && tried_.size() >= SLEEP_MAX_JOINS) return fail(now);
  if (!scanned_) return startScan(now);
  while (!candidates_.empty()) {
    const std::string ssid = candidates_.back();
    candidates_.pop_back();
    if (const Network* network = find(ssid)) return join(*network, in, now);
  }
  return fail(now);
}

Action Policy::beginRound(const Inputs& in, const uint32_t now) {
  tried_.clear();
  candidates_.clear();
  scanned_ = false;
  // Only the hand-picked network: switching would move the address a screen is showing.
  if (pickActive()) return join(pick_, in, now);
  // The last used network is tried without a scan, which also reaches a hidden one. At sleep,
  // with several saved, a scan first avoids waiting out a network that is not there.
  if (!(in.sleeping && saved_.size() > 1)) {
    if (const Network* last = find(lastSsid_)) return join(*last, in, now);
    if (saved_.size() == 1) return join(saved_.front(), in, now);
  }
  return startScan(now);
}

Action Policy::step(const Inputs& in, const uint32_t now) {
  const bool wanted = in.sleeping ? in.sleep : (in.user || in.background);
  if (in.userRequests != userRequests_) {
    userRequests_ = in.userRequests;
    failures_ = 0;
  }
  const bool savedChanged = savedChanged_;
  savedChanged_ = false;
  if (savedChanged) failures_ = 0;
  // Sleep work gets its own attempt, whatever failed before it.
  if (in.sleeping && !sleeping_) failures_ = 0;
  sleeping_ = in.sleeping;
  trackPick(in, now);

  if (in.blocked) return radioOff(wanted ? State::Blocked : State::Off);

  if (phase_ == Phase::Connected) {
    if (in.link == Link::Up) {
      lost_ = false;
      state_ = State::Connected;
    } else {
      if (!lost_) lostAt_ = now;
      lost_ = true;
      state_ = State::Connecting;
    }
    // Not one to join by itself: cancel at once whatever reconnect the driver has started.
    if (lost_ && !mayRejoin()) {
      phase_ = Phase::Rest;
      lost_ = false;
      ssid_.clear();
      return Action{Op::Drop, {}};
    }
    if (wanted) {
      idle_ = false;
      if (lost_ && now - lostAt_ >= LINK_LOST_MS) {
        phase_ = Phase::Rest;
        lost_ = false;
        ssid_.clear();
        return Action{Op::Drop, {}};
      }
      return {};
    }
    // Going to sleep: the link stays for the sleep work; the caller turns the radio off.
    if (in.sleeping) return {};
    if (!idle_) idleAt_ = now;
    idle_ = true;
    if (lost_ || in.preferOff || now - idleAt_ >= IDLE_OFF_MS) {
      dropPick();
      return radioOff(State::Off);
    }
    return {};
  }

  if (!wanted) {
    // Sleep leaves a join in progress alone: its own work may ask for the link next.
    if (in.sleeping) return {};
    // Failures are kept: dropping and retaking a request does not skip the retry wait.
    return radioOff(State::Off);
  }
  if (in.batteryLow && !in.user) return radioOff(State::Blocked);
  if (!savedKnown_) {
    state_ = State::Connecting;
    return {};
  }
  if (saved_.empty() && !pickActive()) return radioOff(State::Failed);

  switch (phase_) {
    case Phase::Rest: {
      if (waiting(in, now)) {
        state_ = State::Failed;
        return {};
      }
      if (!in.mayStart) {
        state_ = State::Connecting;
        return {};
      }
      return beginRound(in, now);
    }

    case Phase::Scanning: {
      if (scanRetryAt_ != 0) {
        if (static_cast<int32_t>(now - scanRetryAt_) < 0) return {};
        scanRetryAt_ = 0;
        scanTries_++;
        since_ = now;
        return Action{Op::Scan, {}};
      }
      if (in.scan == Scan::Running && now - since_ < SCAN_TIMEOUT_MS) return {};
      if (in.scan != Scan::Done || in.seen == nullptr) {
        if (scanTries_ >= SCAN_TRIES) return fail(now);
        scanRetryAt_ = now + SCAN_RETRY_MS;
        if (scanRetryAt_ == 0) scanRetryAt_ = 1;
        return {};
      }
      std::vector<Seen> matches;
      for (const Seen& seen : *in.seen) {
        if (!find(seen.ssid) || std::find(tried_.begin(), tried_.end(), seen.ssid) != tried_.end()) continue;
        const auto same = std::find_if(matches.begin(), matches.end(),
                                       [&seen](const Seen& match) { return match.ssid == seen.ssid; });
        if (same == matches.end()) {
          matches.push_back(seen);
        } else {
          same->rssi = std::max(same->rssi, seen.rssi);
        }
      }
      // Worst first, so the best is taken from the back: the last used, then by signal.
      std::sort(matches.begin(), matches.end(), [this](const Seen& a, const Seen& b) {
        const bool aLast = a.ssid == lastSsid_;
        const bool bLast = b.ssid == lastSsid_;
        return aLast != bLast ? bLast : a.rssi < b.rssi;
      });
      candidates_.clear();
      for (const Seen& match : matches) candidates_.push_back(match.ssid);
      scanned_ = true;
      return joinNext(in, now);
    }

    case Phase::Joining: {
      if (savedChanged && !picked(ssid_)) {
        const Network* network = find(ssid_);
        if (!network || network->password != password_) {
          // Edited or forgotten mid-join: start over with what is saved now.
          phase_ = Phase::Rest;
          ssid_.clear();
          return Action{Op::Drop, {}};
        }
      }
      if (in.link == Link::Up) {
        phase_ = Phase::Connected;
        state_ = State::Connected;
        lastSsid_ = ssid_;
        failures_ = 0;
        lost_ = false;
        idle_ = false;
        password_.clear();
        return {};
      }
      if (in.link == Link::Failed || now - since_ >= timeout_) return joinNext(in, now);
      return {};
    }

    case Phase::Connected:
      break;  // handled above
  }
  return {};
}

}  // namespace wifipolicy
