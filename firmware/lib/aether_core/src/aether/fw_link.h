// Firmware over the cluster link (0.39.0). Pure C++.
//
// A node sends its own running firmware to one member over the cluster link (ESP-NOW), which needs
// no shared IP network: with forceAp, or with the members on different networks, the other ways
// (USB, the GitHub feed, /api/update/pull) don't reach a member far away.
//
// Every message is a cluster frame of type Fw (cluster.h), sealed with the cluster key, so only a
// member can offer firmware or take it. Firmware from before 0.39.0 ignores the type: the sender
// hears no answer and says so. Body: an op byte, then
//   Offer  (sender)   to (6), transfer (4), size (4), SHA-256 (32), board (length, text), version (length, text)
//   Ask    (member)   to (6), transfer (4), first chunk wanted (4), mask (2): bit i = chunk first + i
//   Data   (sender)   transfer (4), offset (4), up to kChunk bytes of the image
//   Status (member)   to (6), transfer (4), state (1: 2 installed, 3 failed), bytes in (4), why (text)
//   Cancel (sender)   to (6), transfer (4)
//
// The member pulls: it asks for a window of kWindow chunks by number, holds the ones that arrive
// out of order, and writes them in order (flash is written from the start). It asks for the next
// window when half of this one is written, and again for whatever is missing when the last chunk
// it asked for arrives or nothing comes for kAskAgainMs. The sender sends only what it was asked
// for, one chunk every kGapMs, so the link keeps room for the show (about a third of the air).
//
// The member checks the offer first: the same board, and a newer version (fw_share::refuse), and
// that it can start an update. Once every byte is in, the SHA-256 of what it wrote must match the
// offer's, or the update is aborted and the node keeps its firmware; only then is it made the boot
// image (with the trial and rollback of any update). Either side gives up after kQuietMs without
// hearing the other.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "hal.h"

namespace aether {
namespace fw_link {

constexpr size_t kChunk = 224;
constexpr size_t kDataHead = 9;        // op, transfer (4), offset (4)
constexpr size_t kWindow = 16;         // chunks asked for at once, and held by the member (3.5 KB)
constexpr size_t kMaxImage = 0x1E0000;  // the app slot: nothing bigger is firmware
constexpr uint32_t kOfferEveryMs = 1000;
constexpr uint32_t kOfferMs = 10000;   // no answer to the offer for this long: given up
constexpr uint32_t kGapMs = 6;         // a chunk at most this often (a 250-byte frame is ~2.3 ms of air at 1 Mbps)
constexpr uint8_t kBurst = 3;          // chunks in one pass when the loop fell behind
constexpr uint32_t kAskAgainMs = 300;
constexpr uint32_t kQuietMs = 15000;
constexpr uint32_t kMaxMs = 10 * 60000;  // the whole transfer
constexpr uint32_t kStatusEveryMs = 200;
constexpr uint8_t kStatusTimes = 3;    // the result is said this many times (broadcasts can be lost)

enum class Op : uint8_t { Offer = 1, Ask = 2, Data = 3, Status = 4, Cancel = 5 };

enum class State : uint8_t {
  Idle,
  Offering,  // sender: waiting for the member to take the offer
  Moving,    // the image is on its way
  Checking,  // sender: all of it is in, waiting for the member to check and install it
  Done,      // installed (the member restarts onto it)
  Failed     // nothing changed on the member: it keeps its firmware
};
const char *stateName(State s);  // "idle", "offering", "sending", "checking", "done", "failed"

struct Progress {
  State state = State::Idle;
  uint64_t peer = 0;   // the member (sender), or the node sending (member)
  uint32_t transfer = 0;
  uint32_t size = 0, done = 0;  // bytes
  std::string fw;      // the version on its way
  std::string why;     // Failed: what went wrong
  uint32_t startMs = 0, endMs = 0;
};

using Send = std::function<bool(const uint8_t *body, size_t n)>;  // as a cluster frame (Core::sendFw)

inline uint32_t chunkCount(uint32_t size) { return static_cast<uint32_t>((size + kChunk - 1) / kChunk); }

// The node sending its firmware
class Sender {
 public:
  // read: `n` bytes of the image from `off`
  using Read = std::function<bool(uint32_t off, uint8_t *buf, size_t n)>;
  Sender(const Clock &clock, Send send, Read read) : clock_(clock), send_(std::move(send)), read_(std::move(read)) {}
  void setSelf(uint64_t id) { self_ = id; }
  // Offers the image (size bytes, its SHA-256) to member `to`. "" if started, else why not.
  std::string start(uint64_t to, uint32_t transfer, uint32_t size, const uint8_t sha[32], const std::string &board,
                    const std::string &fw);
  // Stops a transfer that is running (the member is told and keeps its firmware)
  void cancel();
  bool busy() const { return p_.state == State::Offering || p_.state == State::Moving || p_.state == State::Checking; }
  void onFrame(uint64_t from, const uint8_t *b, size_t n);
  void tick();
  const Progress &progress() const { return p_; }
  // Chunks sent so far, again ones included (tests)
  uint32_t chunksSent() const { return sent_; }

 private:
  void sendOffer();
  void sendCancel();
  void fail(const std::string &why);
  const Clock &clock_;
  Send send_;
  Read read_;
  uint64_t self_ = 0;
  Progress p_;
  uint8_t sha_[32] = {0};
  std::string board_;
  uint32_t offerAtMs_ = 0, heardMs_ = 0, sendAtMs_ = 0;
  uint32_t base_ = 0;  // the chunks still to send: bit i of want_ = chunk base_ + i
  uint16_t want_ = 0;
  uint32_t sent_ = 0;
};

// Where the member writes the image (the firmware's Update)
class Sink {
 public:
  virtual ~Sink() = default;
  // Room for `size` bytes: "" or why not (the update is then not started)
  virtual std::string begin(uint32_t size) = 0;
  // The next bytes, in order: "" or why not (the update is then aborted)
  virtual std::string write(const uint8_t *b, size_t n) = 0;
  // All of it is in and its SHA-256 matched: make it the boot image. "" or why not (aborted then).
  virtual std::string finish() = 0;
  // Throw away what was written: the node keeps its firmware
  virtual void abort() = 0;
};

class Hash {
 public:
  virtual ~Hash() = default;
  virtual void begin() = 0;
  virtual void update(const uint8_t *b, size_t n) = 0;
  virtual void finish(uint8_t out[32]) = 0;
};

// The member taking firmware
class Receiver {
 public:
  Receiver(const Clock &clock, Send send, Sink &sink, Hash &hash) : clock_(clock), send_(std::move(send)), sink_(sink), hash_(hash) {}
  // This node: its ID, board and firmware version (what an offer is checked against)
  void setSelf(uint64_t id, const std::string &board, const std::string &fw) { self_ = id, board_ = board, fw_ = fw; }
  void onFrame(uint64_t from, const uint8_t *b, size_t n);
  void tick();
  bool busy() const { return p_.state == State::Moving; }
  // The new firmware is the boot image: restart onto it
  bool installed() const { return p_.state == State::Done; }
  const Progress &progress() const { return p_; }
  // Bytes held for chunks that came out of order (0 when idle)
  size_t held() const { return buf_.capacity(); }

 private:
  void takeOffer(uint64_t from, const uint8_t *b, size_t n);
  void takeData(const uint8_t *b, size_t n);
  void ask();
  void sendStatus();
  void statusTo(uint64_t to, uint32_t transfer, State s, const std::string &why);
  void fail(const std::string &why);
  void finishUp();
  void release();
  const Clock &clock_;
  Send send_;
  Sink &sink_;
  Hash &hash_;
  uint64_t self_ = 0;
  std::string board_, fw_;
  Progress p_;
  uint8_t sha_[32] = {0};
  std::vector<uint8_t> buf_;  // kWindow chunks, chunk i at (i % kWindow) * kChunk
  uint32_t base_ = 0;         // the next chunk to write
  uint16_t got_ = 0;          // bit i: chunk base_ + i is held
  uint32_t askedBase_ = 0, askedLast_ = 0;
  uint32_t askAtMs_ = 0, heardMs_ = 0, statusAtMs_ = 0;
  uint8_t statusLeft_ = 0;
};

}  // namespace fw_link
}  // namespace aether
