// Adopting a new node over ESP-NOW, so it joins the Wi-Fi (and cluster) the others are on without
// anyone connecting to its access point. Pure C++: the radio, the channel and the crypto are
// injected.
//
// A new node (no Wi-Fi network set and not in a cluster) sends a Beacon every half second with its
// ID, name, board, firmware and a Curve25519 public key made at boot. It doesn't know which channel
// the others are on, so it hops channels 1-13 until it hears a Here, then stays there.
// A node on a network sends a Here each second on its channel and lists the new nodes it hears.
// Adopting one sends it the Wi-Fi name and password and the cluster's name, key and channel, sealed
// (AES-CCM) with a key from a fresh exchange with the new node's public key, again until the new
// node answers Adopted, sealed with the same key to show it got it.
// Nothing secret goes out in the clear. Someone in range who answered for the new node with their
// own key would get the credentials, so the page shows a check code from the new node's key, the
// same one the new node's own page shows.
//
// Frames (not sealed with the cluster key, so a node outside any cluster can take part): AE 4C,
// format 1, type, then the body.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "hal.h"

namespace aether {
namespace adopt {

constexpr uint8_t kMagic0 = 0xAE, kMagic1 = 0x4C, kFormat = 1;
constexpr size_t kHead = 4, kMaxFrame = 250;
constexpr size_t kPub = 32, kNonce = 13, kTag = 16;
enum class Type : uint8_t { Beacon = 1, Here = 2, Adopt = 3, Adopted = 4 };

constexpr uint32_t kBeaconMs = 500;
constexpr uint32_t kHereMs = 1000;
constexpr uint32_t kDwellMs = 450;        // each channel, hopping: a Here comes once a second
constexpr uint32_t kAnchorMs = 8000;      // heard a Here: stay on that channel this long since the last
constexpr uint32_t kForgetMs = 15000;     // a new node not heard this long is gone
constexpr uint32_t kAdoptRetryMs = 300;
constexpr uint8_t kAdoptTries = 16;       // about 5 s
constexpr uint8_t kMaxChannel = 13;

// What a new node gets
struct Creds {
  std::string ssid, pass;  // Wi-Fi (ssid "" = none: cluster only, over ESP-NOW)
  std::string cluster;     // "" = no cluster
  uint8_t key[16] = {0};
  uint8_t channel = 0;     // the cluster's (and the network's) channel
};
// Binary, for the sealed frame. False if it doesn't fit (ssid 32, pass 63, cluster 32 at most).
bool packCreds(const Creds &c, uint8_t *out, size_t cap, size_t &n);
bool unpackCreds(const uint8_t *p, size_t n, Creds &c);

class Crypto {
 public:
  virtual ~Crypto() = default;
  virtual void random(uint8_t *out, size_t n) = 0;
  // Curve25519
  virtual bool keyPair(uint8_t priv[32], uint8_t pub[32]) = 0;
  virtual bool shared(const uint8_t priv[32], const uint8_t peerPub[32], uint8_t out[32]) = 0;
  virtual void sha256(const uint8_t *in, size_t n, uint8_t out[32]) = 0;
  // AES-128-CCM, a kTag-byte tag after the n bytes
  virtual bool seal(const uint8_t key[16], const uint8_t nonce[kNonce], const uint8_t *in, size_t n, uint8_t *out) = 0;
  virtual bool open(const uint8_t key[16], const uint8_t nonce[kNonce], const uint8_t *in, size_t n, uint8_t *out) = 0;
};

class Radio {
 public:
  virtual ~Radio() = default;
  virtual bool send(const uint8_t *frame, size_t n) = 0;  // broadcast, on the current channel
};

// Six digits from a public key, to check it's the right node
std::string checkCode(Crypto &c, const uint8_t pub[kPub]);
// The key both ends seal with
void sessionKey(Crypto &c, const uint8_t shared[32], const uint8_t newPub[kPub], const uint8_t adopterPub[kPub],
                uint8_t key[16]);

// ---- the new node ------------------------------------------------------------------------------
class NewNode {
 public:
  NewNode(Radio &r, Crypto &c, const Clock &k) : radio_(r), crypto_(c), clock_(k) {}
  // Makes the key pair. False if the crypto failed.
  bool begin(uint64_t id, const std::string &name, const std::string &board, const std::string &fw);
  // Beacon and listen only while on (a new node). Hopping only while allowed (no one on our
  // access point: changing channel drops them). Once adopted it stays on until the node restarts
  // (0.23.0, A-124): the node that adopted it asks again if the one answer was lost, and the
  // settings it now holds made it a node that's "not new" and stopped listening at once.
  void setOn(bool on);
  bool on() const { return on_; }
  void setHopAllowed(bool a) { hopAllowed_ = a; }
  // Its setup access point's channel (0 = none). Hopping then stays there three visits in four
  // and looks at the others in turn on the fourth (0.23.0, A-67): it moved every 450 ms, and a
  // phone joining the access point found it on its channel one visit in 13.
  void setHome(uint8_t ch) { home_ = ch >= 1 && ch <= kMaxChannel ? ch : 0; }
  // The channel it moves to next, hopping
  uint8_t nextChannel();
  void tick();
  void onFrame(const uint8_t *f, size_t n, int rssi);

  // Move the radio to this channel (hopping, or to where a Here came from)
  std::function<void(uint8_t channel)> setChannel;
  // A node adopted us: apply it (store, restart soon). False to refuse (it isn't sent Adopted).
  std::function<bool(const Creds &c, uint64_t from)> onAdopted;

  const std::string &code() const { return code_; }
  uint8_t channel() const { return channel_; }
  bool anchored() const { return anchored_; }
  const std::string &heardName() const { return heardName_; }  // the last node that said Here
  bool adopted() const { return adopted_; }

 private:
  void sendBeacon();
  void handleAdopt(const uint8_t *b, size_t n);
  Radio &radio_;
  Crypto &crypto_;
  const Clock &clock_;
  uint64_t id_ = 0;
  std::string name_, board_, fw_, code_;
  uint8_t priv_[32] = {0}, pub_[kPub] = {0};
  bool ready_ = false, on_ = false, hopAllowed_ = true;
  uint8_t channel_ = 1;
  uint8_t home_ = 0, away_ = 0, beat_ = 0;
  bool anchored_ = false;
  uint8_t pendingCh_ = 0;  // another channel a Here named, waiting for a second one (A-48)
  uint32_t pendingAtMs_ = 0;
  uint32_t lastHereMs_ = 0, lastBeaconMs_ = 0, lastHopMs_ = 0;
  std::string heardName_;
  bool adopted_ = false;
  uint64_t adoptedBy_ = 0;
  uint8_t adoptedNonce_[kNonce] = {0};
  uint8_t key_[16] = {0};
};

// ---- a node on a network, which adopts them ----------------------------------------------------
struct Found {
  uint64_t id = 0;
  std::string name, board, fw, code;
  uint8_t pub[kPub] = {0};
  int rssi = 0;
  uint32_t lastSeenMs = 0;
  // When a beacon with this ID and another key, or another node showing this name or check code,
  // was last heard (0: never). One of them is made up to get the credentials: not adopted while
  // it lasts (A-44).
  uint32_t clashMs = 0;
  bool clash(uint32_t now) const { return clashMs && now - clashMs < kForgetMs; }
};

class Scout {
 public:
  Scout(Radio &r, Crypto &c, const Clock &k) : radio_(r), crypto_(c), clock_(k) {}
  void setSelf(uint64_t id, const std::string &name, const std::string &cluster, uint8_t channel);
  void setOn(bool on);  // on a network: say Here, list new nodes
  bool on() const { return on_; }
  void tick();
  void onFrame(const uint8_t *f, size_t n, int rssi);

  const std::vector<Found> &nearby() const { return found_; }
  // Whether that node's entry is marked (see Found::clashMs): adopt() then refuses it
  bool clashed(uint64_t id) const;
  // Send these to a new node we hear. False if it isn't heard, or the credentials don't fit.
  bool adopt(uint64_t id, const Creds &c);
  enum class State : uint8_t { None, Sending, Done, NoAnswer };
  struct Job {
    uint64_t id = 0;
    std::string name;
    State state = State::None;
    uint8_t tries = 0;
  };
  const Job &job() const { return job_; }

 private:
  void sendHere();
  void sendAdopt();
  Radio &radio_;
  Crypto &crypto_;
  const Clock &clock_;
  uint64_t id_ = 0;
  std::string name_, cluster_;
  uint8_t channel_ = 0;
  bool on_ = false;
  uint32_t lastHereMs_ = 0;    // the once-a-second Here
  uint32_t lastAnswerMs_ = 0;  // the last Here sent to answer a beacon (kept apart: the regular one
                               // may have gone before the node arrived on our channel)
  std::vector<Found> found_;
  Job job_;
  uint8_t frame_[kMaxFrame];
  size_t frameLen_ = 0;
  uint8_t key_[16] = {0};
  uint32_t lastSendMs_ = 0;
};

}  // namespace adopt
}  // namespace aether
