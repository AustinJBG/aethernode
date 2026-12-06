// Clusters (SPEC "Clusters and redundancy"), first part: the cluster link's frames, membership,
// the leader, and keeping every member's shared settings and show the same. Pure C++: the radio
// (ESP-NOW broadcast) and the encryption (AES-CCM with the cluster key) are injected.
//
// Frame: magic AE 4E, format 1, type, the sender's frame counter (4, big-endian), then the body
// sealed with the cluster key (8-byte tag). The nonce is the sender's MAC, the counter and the
// type, so a frame can't be replayed or passed off as another kind. Nodes of another cluster
// can't open our frames and we ignore theirs.
//
// A restart (0.22.2, A-46): a node keeps no record of the others' counters, so a recording of a
// member's frames, played back to a node that had just restarted while that member was away, used
// to pass, and re-ran what it carried (a blackout, old levels). Each node now starts every time its
// link comes up with a random session number, and says it in a Session frame, sent just before each
// Hello with the sessions of the others it hears. A sender's frames are taken only once a Session
// of its echoes this node's current session: a recording made before can't. A Hello whose lead
// flags don't say "I send Sessions" is from firmware older than that and is taken as it was.
//
// Shared data (the settings every member holds, plus the show) travels as one blob with a
// version: (counter, origin node). An edit on any member makes a new version above every one
// it has seen and broadcasts it; the others take any version newer than theirs. The newest
// edit wins.
//
// Release 2: the leader runs the show. It computes every light's output and sends the members
// the values of the lights they send to (Output), plus a snapshot of every light and the cue
// positions each second (Output with the snapshot flag, State), so a new leader can carry on
// with the same look. Members pass the console input they get (sACN, Art-Net) on to the leader
// (Input). Frames of this kind are only taken from the leader, or, for Input, by it.
// Control at a member (its page, Companion, OSC) goes to the leader as a Control frame, sent again
// until the leader answers with an Ack, so the cluster works with no Wi-Fi network at all.
//
// Another format (0.23.0, A-65): a frame whose format byte isn't ours was dropped unseen, so at the
// next format change every updated node led a cluster of its own beside the old one and the
// lights fought. The header, the sealing and the start of the Hello stay as they are in every
// format: a Hello of another format that opens with our key is a member on other firmware. It is
// listed, and the node with the newer format doesn't lead or send to lights while it hears one
// on an older format (older firmware can't know to give way).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "hal.h"
#include "output_driver.h"
#include "playback.h"

namespace aether {
namespace cluster {

constexpr uint8_t kMagic0 = 0xAE, kMagic1 = 0x4E, kFormat = 3;
constexpr size_t kMaxFrame = 250;  // ESP-NOW
constexpr size_t kHeader = 8, kTag = 8;
constexpr size_t kMaxBody = kMaxFrame - kHeader - kTag;
constexpr size_t kChunkHead = 20;
constexpr size_t kChunkData = kMaxBody - kChunkHead;
constexpr size_t kMaxBlob = 64 * 1024;  // the biggest version taken; a bigger one is refused as too big (takeTooBig)
constexpr uint32_t kRefuseMs = 30000;  // how long a version the app couldn't use is left alone

// Whether there's memory to apply a received version of `blobBytes`: the text is parsed into a
// document and the settings and show are built from that while the text is still held, about four
// times its size at the peak. Without the check a version too big for a node made it restart, ask
// for the version again and restart again.
inline bool roomToApply(size_t blobBytes, size_t freeHeap, size_t largestBlock) {
  return largestBlock >= blobBytes + 1024 && freeHeap >= blobBytes * 4 + 6144;
}
// The biggest version that passes roomToApply with this much memory
inline size_t roomFor(size_t freeHeap, size_t largestBlock) {
  const size_t a = largestBlock > 1024 ? largestBlock - 1024 : 0;
  const size_t b = freeHeap > 6144 ? (freeHeap - 6144) / 4 : 0;
  const size_t r = a < b ? a : b;
  return r < kMaxBlob ? r : kMaxBlob;
}
constexpr uint32_t kHelloMs = 1000;
constexpr uint32_t kMemberTimeoutMs = 6000;
// A version being collected whose pieces have stopped coming, with no member left that holds it
// (its sender lost power halfway), is given up after this long. It used to be kept for good: the
// node stayed "behind" and published nothing more until it was restarted.
constexpr uint32_t kCollectMs = 10000;
constexpr size_t kMaxMembers = 16;
constexpr uint32_t kSameBootMs = 10000;  // (the rule before 0.19.16) started within this of each other: the ID decides
constexpr uint32_t kClaimMs = 4000;      // four Hellos: time to hear a leader before taking the lead
// A node up for less than this has "just started": when nobody leads, one that has been running
// goes first (it holds the look and the cue positions; a leader that crashed and came straight
// back holds neither, and used to be handed the lead again because it was first by ID)
constexpr uint32_t kFreshS = 30;

// Finds the cluster again for a node with no Wi-Fi network of its own to follow (a wired one). The
// cluster link runs on whatever channel the members' Wi-Fi is on, and a router that changes channel
// takes them with it: a node left on the old one heard nobody and led by itself. When no member
// has been heard for kLostMs it listens on each channel in turn, a Hello's length at a time; after
// a full round with nobody heard it goes home and tries again a minute later. Pure C++.
class ChannelFinder {
 public:
  static constexpr uint32_t kLostMs = 10000, kDwellMs = 1300, kRestMs = 60000;
  // Call every pass. canMove: no Wi-Fi network joined and no access point up. heard: a member is
  // alive. home: the channel the settings hold. Returns the channel to move to now, or 0.
  uint8_t step(uint32_t nowMs, bool canMove, bool heard, uint8_t home) {
    if (!canMove || heard) {
      searching_ = false;
      rested_ = false;  // back with the others: the next time they go quiet it looks after kLostMs, not kRestMs
      quietSince_ = 0;
      return 0;
    }
    if (!quietSince_) quietSince_ = nowMs ? nowMs : 1;
    if (!searching_) {
      if (nowMs - quietSince_ < (rested_ ? kRestMs : kLostMs)) return 0;
      searching_ = true;
      hops_ = 0;
      ch_ = home;
      hopAt_ = nowMs - kDwellMs;
    }
    if (nowMs - hopAt_ < kDwellMs) return 0;
    hopAt_ = nowMs;
    if (++hops_ > 13) {  // a full round and nobody: home, and again later
      searching_ = false;
      rested_ = true;
      quietSince_ = nowMs ? nowMs : 1;
      return home;
    }
    ch_ = ch_ >= 13 ? 1 : static_cast<uint8_t>(ch_ + 1);
    return ch_;
  }
  // Listening away from home: if a member is heard now, this channel is the cluster's
  bool searching() const { return searching_; }
  uint8_t channel() const { return ch_; }
  void found() { searching_ = false, rested_ = false, quietSince_ = 0; }

 private:
  bool searching_ = false, rested_ = false;
  uint32_t quietSince_ = 0, hopAt_ = 0;
  uint8_t ch_ = 0, hops_ = 0;
};

enum class Type : uint8_t {
  Hello = 1, Chunk = 2, Request = 3, Output = 4, State = 5, Input = 6, Control = 7, Ack = 8,
  Session = 9,  // (0.22.2) older firmware ignores it
  Timing = 10,  // (0.23.0) the cue lists' fades, delays and follows, as times left (see Timing)
  Battery = 11,  // (0.23.0) every battery light's reading, with its age (see LightBattery)
  Pair = 12,     // (0.38.0) pairing mode on another node, and how it goes there (see PairMsg)
  Fw = 13        // (0.39.0) firmware from one node to another (aether/fw_link.h); older firmware ignores it
};
// Pairing on another node (0.38.0): a node turns a member's pairing mode on or off (sent again each
// second while it should stay on), and the member answers each with how it goes. A bulb is paired by
// the node in reach of it; the light it becomes reaches the others with the next version.
// Body: to (6), flags (bit 0 on, bit 1 asking), seconds left (2), bulbs heard, lights paired, then
// why it couldn't start (text, may be empty).
struct PairMsg {
  uint64_t from = 0;
  bool on = false;
  bool ask = false;  // an order (on or off) from the node that runs it, not a report
  uint16_t secondsLeft = 0;
  uint8_t heard = 0, paired = 0;
  std::string why;
};
constexpr size_t kPairHead = 11;
constexpr uint32_t kPeerSessionMs = 2 * kMemberTimeoutMs;  // a session not heard for this long isn't echoed
constexpr size_t kMaxLists = 8;
constexpr size_t kOutputHead = 2;  // flags, count
constexpr size_t kOutputEntry = 8;  // light ID, dim, r, g, b, w, ct, gm
constexpr size_t kMaxOutputEntries = (kMaxBody - kOutputHead) / kOutputEntry;
// Built-in effects (FixtureValues::fx, one byte each) follow the entries when a light has one (flag kOutputHasFx):
// nodes before 0.19.0 read the entries and ignore them
constexpr uint8_t kOutputHasFx = 0x02;
constexpr size_t kOutputFxEntry = 1;
constexpr size_t kMaxOutputFxEntries = (kMaxBody - kOutputHead) / (kOutputEntry + kOutputFxEntry);
// Then the fire counts, one byte each, when a light has one (flag kOutputHasFire): nodes before
// 0.19.3 ignore them
constexpr uint8_t kOutputHasFire = 0x04;
constexpr size_t kInputHead = 8;   // tag, kind, priority, offset (2), total (2), name length
constexpr size_t kInputName = 24;
constexpr size_t kControlHead = 8;  // to (6), sequence (2)
constexpr size_t kMaxControl = kMaxBody - kControlHead;
constexpr uint32_t kControlRetryMs = 80;
constexpr uint8_t kControlTries = 6;

// What the leader's show is doing, for the members' pages and for whoever leads next
struct ShowState {
  int16_t cues[kMaxLists];  // each list's cue, -1 = none
  uint8_t master = 255;
  bool blackout = false;
  uint8_t programmer = 0;  // lights in the programmer
  uint16_t editing = 0;    // the look being edited, 0 = none
  // 0.19.19: the submasters, the running effects and the parked lights. They live on the leader,
  // and a member's page showed its own (always full, none, none): no Stop for an effect started
  // there, a submaster that jumped back, a parked light that couldn't be unparked. They follow
  // the fields above in the frame, so a node from before ignores them.
  struct Master {
    uint8_t group = 0, level = 255;
  };
  struct Fx {
    uint8_t id = 0, type = 0;
    uint16_t periodMs = 0;
    uint8_t size = 0, spread = 0;
    bool lightsKnown = true;      // false: its lights didn't fit in the frame
    std::vector<uint8_t> lights;
  };
  bool more = false;  // the sender gave these (a leader from before 0.19.19 doesn't)
  bool cut = false;   // not all of them fitted
  std::vector<Master> masters;
  std::vector<Fx> effects;
  std::vector<uint8_t> parked;  // light IDs
  ShowState() {
    for (int16_t &c : cues) c = -1;
  }
};
// The 0.19.19 part of a State frame: into `out` (what fits in `cap`; returns its length), and back
// (false if it's damaged: the state then has none of it).
size_t encodeStateMore(const ShowState &s, uint8_t *out, size_t cap);
bool decodeStateMore(const uint8_t *b, size_t n, ShowState &s);

// Where the leader's show is in time, sent with the State (0.23.0, A-61): each cue list that has a
// cue, and the last look recalled while its fade runs. A new leader used to hold the look where it
// was mid-fade, and a follow never came.
struct Timing {
  std::vector<CueTiming> lists;
  uint16_t scene = 0;  // 0 = none fading
  uint32_t sceneLeftMs = 0;
};
// Its bytes (as in a Timing frame): out holds kTimingMax; returns the length
constexpr size_t kTimingMax = 8 + 18 * kMaxLists;
size_t encodeTiming(const Timing &t, uint8_t *out);
bool decodeTiming(const uint8_t *b, size_t n, Timing &t);

struct LightValue {
  uint8_t lightId = 0;
  FixtureValues v;
  uint8_t fire = 0;  // its fire count (NodeCore::fireCount): a change fires a one-shot effect
};

// Console input a member got, passed to the leader: DMX slots [offset, offset + n) of `total`
struct InputMsg {
  uint64_t from = 0;
  uint8_t tag = 0;   // which of the member's sources
  uint8_t kind = 0;  // SourceKind (sACN or Art-Net)
  uint8_t priority = 100;
  uint16_t offset = 0, total = 0;
  // Fixed, so a frame read or sent takes nothing from the heap (A-42: a name past 15 characters
  // was a heap block per frame, 33 a second per console)
  char name[kInputName + 1] = {0};
  const uint8_t *slots = nullptr;
  size_t n = 0;
  void setName(const char *s) {
    strncpy(name, s ? s : "", kInputName);
    name[kInputName] = '\0';
  }
  size_t nameLen() const { return strnlen(name, kInputName); }
};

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
  // A random number (the session number each time the link comes up)
  virtual uint32_t random32() = 0;
};

// Broadcast to every node in range on the cluster's channel
class Radio {
 public:
  virtual ~Radio() = default;
  virtual bool send(const uint8_t *frame, size_t n) = 0;
};

// How a node is doing, in its Hello (after the name: older nodes ignore it)
enum class Link : uint8_t { None = 0, Wifi = 1, Ethernet = 2, AccessPoint = 3 };
// A battery light's last reading, by the node that reads it (after the health, 0.19.10)
struct LightBattery {
  uint8_t light = 0, pct = 0;
  bool cable = false;
  uint16_t minutes = 0;
  uint16_t ageS = 0;  // how old the reading was when it was sent (Battery frames only)
};
constexpr size_t kMaxBatteries = 8;  // in a Hello (a node with more puts eight in each, in turn)
constexpr size_t kBatteryEntry = 6;   // light, percent and cable, minutes (2), age in s (2)
constexpr size_t kMaxBatteryFrame = (kMaxBody - 2) / kBatteryEntry;  // in a Battery frame
// Of two readings for one light, whether a was taken last (each was `age` s old when it was heard)
inline bool fresherBattery(uint16_t ageA, uint32_t heardA, uint16_t ageB, uint32_t heardB, uint32_t now) {
  return (now - heardA) + ageA * 1000ull < (now - heardB) + ageB * 1000ull;
}
struct Health {
  bool known = false;  // the node sent one (0.18 and later)
  Link link = Link::None;
  int8_t wifiRssi = 0;    // its Wi-Fi signal (dBm), 0 = not on Wi-Fi
  uint16_t heapKB = 0;    // free memory
  uint8_t resetReason = 0;  // why it last started (esp_reset_reason)
  uint16_t crashes = 0;
  bool updating = false;  // receiving new firmware: it goes quiet, then restarts
  std::vector<LightBattery> batteries;  // its battery lights' readings (at most kMaxBatteries)
};
constexpr size_t kHealthBytes = 7;

struct Member {
  uint64_t id = 0;
  std::string name;
  uint8_t priority = 100;  // lower leads
  uint16_t sidusAddr = 0;
  Version version;
  uint32_t uptimeS = 0;
  uint32_t ip = 0;  // IPv4, first octet in the top byte; 0 = none
  uint16_t oscPort = 0;
  int rssi = 0;
  uint32_t lastSeenMs = 0;
  uint32_t bootMs = 0;  // when it started, on our clock (from its uptime)
  Health health;
  // Who leads (0.19.16): it says it leads, and since which term. ext: its Hello carries this
  // (firmware before 0.19.16 doesn't).
  bool ext = false;
  bool lead = false;
  uint32_t term = 0;
  bool alone = false;  // it leads with nobody else heard (0.19.21): it gives way to a leader that has members
  // Still listening after it started or moved channel (0.23.0): the leader goes on sending to the
  // lights it's chosen for until it has settled. Older firmware never says so.
  bool settling = false;
  uint32_t batteriesAtMs = 0;  // when its Battery frame came (0: its batteries are from its Hello)
};

// A cluster member heard on firmware with another frame format (see the top of the file)
struct OtherFormat {
  uint64_t id = 0;
  std::string name;
  uint8_t format = 0;
  uint32_t counter = 0, heardMs = 0;
};

uint64_t macId(const uint8_t mac[6]);
void idMac(uint64_t id, uint8_t mac[6]);
// FNV-1a, to notice a change in the shared data
uint32_t hash(const std::string &s);
uint32_t hash(const char *p, size_t n);

// A node that has just come onto the link (it started, its radio moved channel, or a firmware
// upload to it failed) listens before it acts: until kSettleMs after it first hears another
// member, or kSettleAloneMs if it hears none. Meanwhile it neither leads nor sends to lights, so
// it can't drive them with its own look over a leader that is there. (After a failed upload it
// used to lead at once, its members having gone quiet in its table while it ignored them: A-64.)
class Settle {
 public:
  static constexpr uint32_t kSettleMs = 3000;
  static constexpr uint32_t kSettleAloneMs = 10000;
  void start(uint32_t now) { since_ = now, firstHeard_ = 0, settled_ = false; }
  // heardAny: another member is in the table now
  bool settled(uint32_t now, bool heardAny) {
    if (settled_) return true;
    if (!firstHeard_ && heardAny) firstHeard_ = now ? now : 1;
    settled_ = (firstHeard_ && now - firstHeard_ >= kSettleMs) || now - since_ >= kSettleAloneMs;
    return settled_;
  }
  bool done() const { return settled_; }

 private:
  uint32_t since_ = 0, firstHeard_ = 0;
  bool settled_ = false;
};

class Core {
 public:
  Core(Radio &radio, Crypto &crypto, const Clock &clock) : radio_(radio), crypto_(crypto), clock_(clock) {}

  // This node. The frame counter must never go back (store it, see counterToSave()).
  void setSelf(uint64_t id, const std::string &name, uint8_t priority, uint16_t sidusAddr);
  // Where the others can reach this node's page and OSC (0 = not on a network)
  void setNet(uint32_t ip, uint16_t oscPort) { self_.ip = ip, self_.oscPort = oscPort; }
  // How this node is doing, sent in each Hello
  void setHealth(const Health &h) { self_.health = h, self_.health.known = true; }
  // Say hello now (e.g. the health just changed and the node is about to go quiet)
  void helloNow() {
    if (active_) sendHello();
  }
  uint64_t selfId() const { return self_.id; }
  // (The command sequence used to start from this counter's low 16 bits, and could land on numbers
  // the leader still remembered from before a restart: those commands were acknowledged and never
  // run, A-123. It starts at random with each session now, and the leader remembers by session.)
  void setCounter(uint32_t c) { counter_ = c; }
  // Still listening before acting (see Settle): said in each Hello
  void setSettling(bool s) { settling_ = s; }
  uint32_t counter() const { return counter_; }
  // Off: sends and takes nothing (not in a cluster, or the link is down)
  void setActive(bool on);
  bool active() const { return active_; }
  // This run's session number (see the top of the file)
  uint32_t session() const { return session_; }

  // The shared data we hold and its version (at boot, from storage)
  void setShared(const Version &v, const std::string &blob);
  void setShared(const Version &v, std::string &&blob);
  // Frees our copy of the shared data while a newer one is being applied (setShared follows)
  void dropBlob() {
    std::string().swap(blob_);
    blobDropped_ = true;  // nothing is served or sent until setShared gives it one again
  }
  // The version alone, when its text couldn't be written back out yet (setShared follows)
  void setVersion(const Version &v) { version_ = v; }
  // A member holds a newer version than ours, or one is arriving or waiting to be applied.
  // Nothing of ours is published meanwhile: it would go out above the newer one and replace it.
  bool behind() const;
  // The app couldn't use version `v` (no memory for it, or it can't read it): it isn't asked for
  // or collected again for kRefuseMs, and our own version stays what it was, so the others see
  // this node is out of step.
  void refuse(const Version &v);
  bool refused(const Version &v) const;
  // The biggest version this node has the memory to take (bytes). A bigger one is refused.
  void setRoom(size_t bytes) { room_ = bytes; }
  // A version was refused for its size since the last call
  bool takeTooBig(Version &v, size_t &bytes);
  const Version &version() const { return version_; }
  // We changed the shared data here: give it a new version and send it to the others
  void localChange(const std::string &blob);
  // A newer version arrived (once). After applying it, call setShared(v, <our copy of it>).
  bool takeReceived(Version &v, std::string &blob);
  // Bytes the receive side still holds (what is being collected, and a finished version not yet
  // taken): 0 once a version has been taken (O-14: a member used to keep a dead copy for good)
  size_t receiveHeld() const { return rx_.capacity() + receivedBlob_.capacity() + rxGot_.capacity() / 8; }

  void onFrame(const uint8_t src[6], const uint8_t *frame, size_t n, int rssi);

  // Leader: light values to the members (snapshot = part of the once-a-second copy of every
  // light), the cue lists' positions (-1 = none), and members: console input to the leader.
  // Each sends what fits in one frame (kMaxOutputEntries lights; Input slots after the name).
  bool sendOutput(bool snapshot, const LightValue *v, size_t n);
  bool sendState(const ShowState &s);
  bool sendTiming(const Timing &t);
  bool sendInput(const InputMsg &m);
  // What arrived (from the leader, or for the leader)
  std::function<void(bool fromLeader, bool snapshot, const LightValue *v, size_t n)> onOutput;
  std::function<void(bool fromLeader, const ShowState &s)> onState;
  std::function<void(bool fromLeader, const Timing &t)> onTiming;
  std::function<void(const InputMsg &m)> onInput;
  // Member: a command for the leader to run (up to kMaxControl bytes). Returns its sequence number,
  // 0 if it's too long or this node leads. Sent again until the leader answers; given up after
  // kControlTries. In order: only the oldest one waiting is on the air, the others wait behind it
  // (each used to be tried on its own timer, so a lost one could land after a later one, A-63).
  uint16_t sendControl(const std::string &cmd);
  // Leader: run a member's command, return its result (an HTTP code). Each runs once, even when
  // it arrives again because the answer was lost.
  std::function<int(uint64_t from, const std::string &cmd)> onControl;
  size_t controlsWaiting() const { return pending_.size(); }
  uint32_t controlsLost() const { return ctlLost_; }
  // Member: what the leader answered (0.23.0, A-62), the last 16: the code it ran each with, or 0
  // if it never answered. A page that passed a command on can show that it failed.
  struct ControlResult {
    uint16_t seq = 0;
    int16_t code = 0;
  };
  const std::vector<ControlResult> &controlResults() const { return results_; }
  std::function<void(uint16_t seq, int code)> onControlResult;
  // Pairing on another node (see PairMsg): to a member we know, and what arrives for this node from one
  bool sendPair(uint64_t to, const PairMsg &m);
  std::function<void(const PairMsg &m)> onPair;
  // Firmware over the link (fw_link.h): a body sent as an Fw frame, and the ones that arrive from a
  // member we know
  bool sendFw(const uint8_t *body, size_t n) { return active_ && sendFrame(Type::Fw, body, n); }
  std::function<void(uint64_t from, const uint8_t *body, size_t n)> onFw;
  // Members heard on another frame format (see the top of the file), and whether this node gives
  // way to one (it has the newer format): it then doesn't lead, and the app doesn't send to lights
  std::vector<OtherFormat> otherFormats() const;  // those heard within kMemberTimeoutMs
  bool yielding() const;
  // Tests: frames in this format (a node from before or after a format change)
  void setFormat(uint8_t f) { format_ = f; }
  const Member *member(uint64_t id) const;
  void tick();

  const std::vector<Member> &members() const { return members_; }  // the others, alive
  // Who leads. The leader is whoever says so in its Hello and nobody outranks: the lowest
  // priority number, then the newest term, then the lowest ID. A node takes the lead (with a new
  // term) when no one alive holds it and it is first by priority then ID, or when its priority
  // number is below the leader's; otherwise the leader keeps it for as long as it's alive.
  //
  // It used to be worked out afresh by every node from when each one started: lowest priority,
  // then up longest, then lowest ID. Start times are estimates from each node's own clock, so
  // nodes switched on together drifted past the 10 s "same time" margin within days and two of
  // them led at once; past 24.8 days of difference the comparison turned round. While any member
  // still runs firmware from before 0.19.16 the old rule is used, so a cluster being updated a
  // node at a time agrees throughout.
  uint64_t leader() const;
  bool isLeader() const;
  // How long after starting (or joining) a node waits to hear a leader before taking the lead
  void setClaimDelay(uint32_t ms) { claimAfterMs_ = ms; }
  // Tests: behave as firmware from before 0.19.16 does (no lead or term in the Hello)
  void setLegacy(bool on) { legacy_ = on; }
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
  void handleControl(uint64_t from, const uint8_t *b, size_t n);
  void handleBattery(uint64_t from, const uint8_t *b, size_t n);
  void handleOtherFormat(uint64_t from, const uint8_t *f, size_t n);
  void sendBattery();
  struct PendingControl {
    uint16_t seq = 0;
    std::string cmd;
    uint8_t tries = 0;
    uint32_t atMs = 0;
  };
  void sendControlFrame(PendingControl &p);
  void controlDone(uint16_t seq, int code);
  std::vector<PendingControl> pending_;
  std::vector<ControlResult> results_;
  uint16_t ctlSeq_ = 0;
  struct DoneControl {
    uint64_t from = 0;
    uint32_t session = 0;  // the member's session when it ran: a restarted member starts anew
    uint16_t seq = 0;
    int16_t code = 0;
  };
  uint32_t peerSession(uint64_t id) const;
  DoneControl done_[16];
  size_t doneNext_ = 0;
  uint32_t ctlLost_ = 0;
  Member *member(uint64_t id);

  Radio &radio_;
  Crypto &crypto_;
  const Clock &clock_;
  Member self_;
  bool active_ = false;
  uint32_t counter_ = 1;
  std::vector<Member> members_;
  bool leading_ = false;  // we say we lead
  uint32_t term_ = 0;
  // We lead with nobody else heard. A node cut off from the others takes the lead of itself (its
  // lights still need running), but when it hears them again it must not take the lead from the
  // leader that had the cluster all along, so a lead held alone gives way to one that isn't.
  bool alone_ = false;
  uint32_t notAloneSinceMs_ = 0;  // when members were first heard again with no other leader
  uint32_t topTerm_ = 0;          // the highest term any member has ever said
  uint32_t activeSinceMs_ = 0;
  uint32_t claimAfterMs_ = kClaimMs;
  bool legacy_ = false;
  bool settling_ = false;
  uint8_t format_ = kFormat;
  std::vector<OtherFormat> others_;  // kept for 10 minutes: a recording sent again isn't new
  size_t batteryAt_ = 0;  // the first battery light in the next Hello (more than eight: in turn)
  bool anyLegacy() const;
  uint64_t legacyLeader() const;
  void elect(uint32_t now);
  struct Seen {
    uint64_t id;
    uint32_t counter;
  };
  std::vector<Seen> seen_;  // last frame counter per sender: a sender in here has shown it hears this session
  // The others' sessions, from their newest Session frame, to echo back
  struct Peer {
    uint64_t id;
    uint32_t session, counter, heardMs;
  };
  // Senders whose frames were refused as too old lately, and the last counter we had from them:
  // a node whose stored counter was wiped counts from the bottom again, and is told (in our
  // Sessions) where to go on from
  struct Stale {
    uint64_t id;
    uint32_t counter, atMs;
  };
  std::vector<Stale> stale_;
  std::vector<Peer> peers_;
  uint32_t session_ = 0;
  void sendSession();
  bool handleSession(uint64_t from, uint32_t c, const uint8_t *b, size_t n);

  Version version_;
  std::string blob_;
  bool blobDropped_ = false;
  Version refused_;
  uint32_t refusedAtMs_ = 0;
  bool hasRefused_ = false;
  size_t room_ = kMaxBlob;
  Version tooBig_;
  size_t tooBigBytes_ = 0;
  bool hasTooBig_ = false;
  // sending the blob: next chunk, and how many full passes are left
  size_t sendIndex_ = 0;
  uint8_t passesLeft_ = 0;
  uint32_t lastChunkMs_ = 0, lastServeMs_ = 0;
  // receiving
  Version rxVersion_;
  std::string rx_;
  std::vector<bool> rxGot_;
  size_t rxCount_ = 0, rxHave_ = 0;
  uint32_t rxLastMs_ = 0;  // when the last piece of the version being collected arrived
  uint32_t lastRequestMs_ = 0;
  bool received_ = false;
  Version receivedVersion_;
  std::string receivedBlob_;

  uint32_t lastHelloMs_ = 0;
  uint32_t in_ = 0, out_ = 0, rejected_ = 0;
};

}  // namespace cluster
}  // namespace aether
