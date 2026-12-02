// Bluetooth Mesh, the parts the Sidus driver needs, pure C++ (T-08): the network layer (3.4),
// the upper and lower transport (3.5, 3.6: encryption, segment reassembly), PB-ADV reassembly
// (5.2.1), walking a light's composition data (4.2.1), the node's sequence counter and its keys.
// src/sidus_mesh.cpp keeps the radio, the waiting and ECDH. Before this they were all in there,
// tested only by "sidus selftest" on a board; a change to a nonce or a segment header shipped
// with CI green, and the first sign was lights that wouldn't pair.
#pragma once

#include <cstddef>
#include <cstdint>

#include "mesh_crypto.h"

namespace aether {
namespace mesh {

// A network: its keys and what's derived from them (k2, k4)
struct Net {
  bool have = false;
  uint8_t netKey[16] = {0}, appKey[16] = {0};
  uint32_t iv = 0;
  uint8_t nid = 0, enc[16] = {0}, priv[16] = {0}, aid = 0;
  void derive();
};

// ---- network layer -----------------------------------------------------------------------------

void netNonce(const Net &net, uint8_t n[13], uint8_t ctlTtl, uint32_t seq, uint16_t src);
// One network PDU (encrypted and obfuscated) into out; its length, 0 if it doesn't fit
size_t netEncode(const Net &net, bool ctl, uint8_t ttl, uint32_t seq, uint16_t src, uint16_t dst, const uint8_t *tp,
                 size_t tpLen, uint8_t out[29]);

struct NetRx {
  bool ctl = false;
  uint8_t ttl = 0;
  uint32_t seq = 0;
  uint16_t src = 0, dst = 0;
  uint8_t tp[20] = {0};
  size_t tpLen = 0;
};
bool netDecode(const Net &net, const uint8_t *p, size_t n, NetRx &r);

// ---- upper transport -----------------------------------------------------------------------------

void appNonce(const Net &net, uint8_t n[13], bool dev, bool szmic, uint32_t seq, uint16_t src, uint16_t dst);
// An access message's upper PDU: with the app key (AKF set in hdr) or devKey
bool upperDecrypt(const Net &net, const uint8_t *devKey, uint8_t hdr, bool szmic, uint32_t seq, uint16_t src,
                  uint16_t dst, const uint8_t *in, size_t n, uint8_t *out, size_t &outLen);
// An unsegmented access message with the app key, as one advertisement (AD length, 0x2A, the
// network PDU). Its length, 0 if it can't (no keys, too long).
size_t accessAdv(const Net &net, uint8_t ttl, uint32_t seq, uint16_t src, uint16_t dst, const uint8_t *acc, size_t n,
                 uint8_t adv[31]);

// ---- lower transport: a segmented message coming in ------------------------------------------------

struct SarRx {
  enum class Result : uint8_t { Nothing, Ack, Complete };
  // A segmented access PDU (r.tp, from a decoded network PDU). Ack: send a block ack for ackBlock
  // (all of it again: the sender missed ours). Complete: d holds total() bytes from seqAuth, to
  // decrypt with hdr and szmic; an ack for ackBlock is due too.
  Result feed(const NetRx &r, uint32_t &ackBlock);
  size_t total() const { return static_cast<size_t>(segN) * 12 + lastLen; }
  bool active = false, done = false;
  uint16_t src = 0, seqZero = 0;
  uint8_t segN = 0, hdr = 0;
  bool szmic = false;
  uint32_t got = 0;
  uint16_t lastLen = 0;
  uint32_t seqAuth = 0;
  uint8_t d[384] = {0};
};

// ---- PB-ADV ----------------------------------------------------------------------------------------

// The provisioner's end of a PB-ADV link, receiving
struct PbLink {
  bool open = false, up = false, closed = false;
  uint8_t closeReason = 0xFF;
  uint32_t id = 0;
  uint8_t tx = 0;  // our transaction number
  bool acked = false;
  // the device's transaction being received
  uint8_t rxTrans = 0xFF, rxDone = 0xFF, rxSegN = 0, rxFcs = 0;
  uint16_t rxTotal = 0;
  uint32_t rxGot = 0;
  uint8_t rx[80] = {0};
  bool rxReady = false, badFcs = false;
  uint8_t pdu[80] = {0};
  size_t pduLen = 0;
  // One PB-ADV PDU heard (link ID, transaction, generic provisioning PDU). True when an ack for
  // ackTrans must go back (a transaction completed, or one we had already got came again).
  bool feed(const uint8_t *p, size_t n, uint8_t &ackTrans);
};

// ---- composition data ------------------------------------------------------------------------------

// Page 0 (after its opcode and page number): CID, PID, VID, CRPL, features, then each element's
// location, NumS, NumV and model IDs (2 bytes each SIG, then 4 each vendor). fn(element, vendor,
// id, idLen) for each model. False if the data stops partway (the models before it were given).
template <typename Fn>
bool forEachModel(const uint8_t *comp, size_t len, Fn fn) {
  if (!comp || len < 10) return false;
  size_t i = 10;
  uint8_t elem = 0;
  while (i < len) {
    if (i + 4 > len) return false;
    const uint8_t ns = comp[i + 2], nv = comp[i + 3];
    i += 4;
    for (unsigned m = 0; m < static_cast<unsigned>(ns) + nv; m++) {
      const bool vendor = m >= ns;
      const size_t ml = vendor ? 4 : 2;
      if (i + ml > len) return false;
      fn(elem, vendor, comp + i, ml);
      i += ml;
    }
    elem++;
  }
  return true;
}

// ---- the node's sequence numbers ------------------------------------------------------------------

// A light drops anything from us that doesn't count up from what it last heard, so after a
// restart the count must carry on from above every number already used. Stored this far ahead,
// and stored again when the margin is half used. A-138: a store that failed was taken as done, so
// after the next restart numbers were used again and the lights ignored the node. Now a number is
// handed out only below what was stored; a failed store is counted and tried again a second later.
// O-18: stored 2048 ahead once half of that is used, so a flash write every 1024 messages (about
// a minute of an Aputure fade) instead of every 64 (every 4 s, each a stall of the loop). A
// restart skips at most 2048 of the 16.7 million numbers.
// Not thread-safe: the caller locks around take() and due()/stored(), and stores outside its lock.
struct SeqAlloc {
  static constexpr uint32_t kBlock = 2048, kMargin = 1024, kRetryMs = 1000;
  uint32_t next = 1;
  uint32_t saved = 0;  // numbers below this are safe after a restart
  uint32_t fails = 0;
  uint32_t retryAt = 0;
  bool storing = false;
  // From the count stored last time (0: none): nothing is safe until a store has worked
  void begin(uint32_t stored) {
    next = stored ? stored : 1;
    saved = 0;
    storing = false;
  }
  // Counting again from `from` (a fresh address): nothing is safe until a store has worked
  void restart(uint32_t from) {
    next = from ? from : 1;
    saved = 0;
  }
  // The next number, 0 if none is safe yet. Never past kLast (the field is 24 bits: one more would
  // wrap to a number the lights have seen, T-13). The node takes a fresh address well before that
  // (sidusSeqSpent); this is the backstop.
  static constexpr uint32_t kLast = 0xFFFFFF;
  uint32_t take() { return next < saved && next <= kLast ? next++ : 0; }
  // True: store upTo now (outside the lock), then call stored()
  bool due(uint32_t now, uint32_t &upTo) {
    if (storing || next + kMargin < saved) return false;
    if (fails && static_cast<int32_t>(now - retryAt) < 0) return false;
    storing = true;
    upTo = next + kBlock;
    return true;
  }
  void stored(uint32_t upTo, bool ok, uint32_t now) {
    storing = false;
    if (ok) {
      if (upTo > saved) saved = upTo;
      fails = 0;
    } else {
      fails++;
      retryAt = now + kRetryMs;
    }
  }
};

// ---- keys --------------------------------------------------------------------------------------------

struct KeySet {
  bool have = false;
  uint8_t netKey[16] = {0}, appKey[16] = {0};
  uint32_t iv = 0;
  uint16_t addr = 1;  // our own unicast address
};

// The keys in use. A-80: new ones that arrived while a job was using the old (a pairing, a
// battery read) were dropped, and the node sent with the old keys or address until some later
// settings change. Now they wait, and go in once the job is done.
class KeyHolder {
 public:
  // In now, or once nothing is busy with them (apply). True if they went in now.
  bool set(const KeySet &k, bool busy) {
    next_ = k;
    pending_ = true;
    return apply(busy);
  }
  bool apply(bool busy);
  bool pending() const { return pending_; }
  const Net &net() const { return net_; }
  uint16_t own() const { return cur_.addr; }
  const KeySet &current() const { return cur_; }

 private:
  Net net_;
  KeySet cur_, next_;
  bool pending_ = false;
};

}  // namespace mesh
}  // namespace aether
