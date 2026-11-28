// Clusters (SPEC "Clusters and redundancy"), first part: the cluster link's frames, membership,
// the leader, and keeping every member's shared settings and show the same. Pure C++: the radio
// (ESP-NOW broadcast) and the encryption (AES-CCM with the cluster key) are injected.
//
// Frame: magic AE 4E, format 1, type, the sender's frame counter (4, big-endian), then the body
// sealed with the cluster key (8-byte tag). The nonce is the sender's MAC, the counter and the
// type, so a frame can't be replayed or passed off as another kind. Nodes of another cluster
// can't open our frames and we ignore theirs.
//
// Shared data (the settings every member holds, plus the show) travels as one blob with a
// version: (counter, origin node). An edit on any member makes a new version above every one
// it has seen and broadcasts it; the others take any version newer than theirs. The newest
// edit wins.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "hal.h"

namespace aether {
namespace cluster {

constexpr uint8_t kMagic0 = 0xAE, kMagic1 = 0x4E, kFormat = 1;
constexpr size_t kMaxFrame = 250;  // ESP-NOW
constexpr size_t kHeader = 8, kTag = 8;
constexpr size_t kMaxBody = kMaxFrame - kHeader - kTag;
constexpr size_t kChunkHead = 20;
constexpr size_t kChunkData = kMaxBody - kChunkHead;
constexpr size_t kMaxBlob = 64 * 1024;
constexpr uint32_t kHelloMs = 1000;
constexpr uint32_t kMemberTimeoutMs = 6000;
constexpr size_t kMaxMembers = 16;

enum class Type : uint8_t { Hello = 1, Chunk = 2, Request = 3 };

struct Version {
  uint32_t counter = 0;
  uint64_t origin = 0;  // node ID (MAC) that made it
  bool operator<(const Version &o) const { return counter != o.counter ? counter < o.counter : origin < o.origin; }
  bool operator==(const Version &o) const { return counter == o.counter && origin == o.origin; }
  bool operator!=(const Version &o) const { return !(*this == o); }
};

// AES-CCM with the cluster key (out = sealed + 8-byte tag)
class Crypto {
 public:
  virtual ~Crypto() = default;
  virtual bool seal(const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out) = 0;
  virtual bool open(const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out) = 0;  // n includes the tag
};

// Broadcast to every node in range on the cluster's channel
class Radio {
 public:
  virtual ~Radio() = default;
  virtual bool send(const uint8_t *frame, size_t n) = 0;
};

struct Member {
  uint64_t id = 0;
  std::string name;
  uint8_t priority = 100;  // lower leads
  uint16_t sidusAddr = 0;
  Version version;
  uint32_t uptimeS = 0;
  int rssi = 0;
  uint32_t lastSeenMs = 0;
};

uint64_t macId(const uint8_t mac[6]);
void idMac(uint64_t id, uint8_t mac[6]);
// FNV-1a, to notice a change in the shared data
uint32_t hash(const std::string &s);

class Core {
 public:
  Core(Radio &radio, Crypto &crypto, const Clock &clock) : radio_(radio), crypto_(crypto), clock_(clock) {}

  // This node. The frame counter must never go back (store it, see counterToSave()).
  void setSelf(uint64_t id, const std::string &name, uint8_t priority, uint16_t sidusAddr);
  void setCounter(uint32_t c) { counter_ = c; }
  uint32_t counter() const { return counter_; }
  // Off: sends and takes nothing (not in a cluster, or the link is down)
  void setActive(bool on);
  bool active() const { return active_; }

  // The shared data we hold and its version (at boot, from storage)
  void setShared(const Version &v, const std::string &blob);
  const Version &version() const { return version_; }
  // We changed the shared data here: give it a new version and send it to the others
  void localChange(const std::string &blob);
  // A newer version arrived (once). After applying it, call setShared(v, <our copy of it>).
  bool takeReceived(Version &v, std::string &blob);

  void onFrame(const uint8_t src[6], const uint8_t *frame, size_t n, int rssi);
  void tick();

  const std::vector<Member> &members() const { return members_; }  // the others, alive
  uint64_t leader() const;  // lowest priority, then lowest ID, of the alive members and us
  bool isLeader() const { return leader() == self_.id; }
  // All alive members hold our version
  bool synced() const;
  // Another alive member uses our Sidus address and should keep it (it has the lower ID)
  bool sidusClash() const;

  // stats
  uint32_t framesIn() const { return in_; }
  uint32_t framesOut() const { return out_; }
  uint32_t rejected() const { return rejected_; }

 private:
  bool sendFrame(Type t, const uint8_t *body, size_t n);
  void sendHello();
  void handleHello(uint64_t from, const uint8_t *b, size_t n, int rssi);
  void handleChunk(const uint8_t *b, size_t n);
  void handleRequest(uint64_t from, const uint8_t *b, size_t n);
  Member *member(uint64_t id);

  Radio &radio_;
  Crypto &crypto_;
  const Clock &clock_;
  Member self_;
  bool active_ = false;
  uint32_t counter_ = 1;
  std::vector<Member> members_;
  struct Seen {
    uint64_t id;
    uint32_t counter;
  };
  std::vector<Seen> seen_;  // last frame counter per sender

  Version version_;
  std::string blob_;
  // sending the blob: next chunk, and how many full passes are left
  size_t sendIndex_ = 0;
  uint8_t passesLeft_ = 0;
  uint32_t lastChunkMs_ = 0, lastServeMs_ = 0;
  // receiving
  Version rxVersion_;
  std::string rx_;
  std::vector<bool> rxGot_;
  size_t rxCount_ = 0, rxHave_ = 0;
  uint32_t lastRequestMs_ = 0;
  bool received_ = false;
  Version receivedVersion_;
  std::string receivedBlob_;

  uint32_t lastHelloMs_ = 0;
  uint32_t in_ = 0, out_ = 0, rejected_ = 0;
};

}  // namespace cluster
}  // namespace aether
