#include "fw_link.h"

#include <algorithm>
#include <cstring>

#include "fw_share.h"

namespace aether {
namespace fw_link {

namespace {

void put16(uint8_t *p, uint16_t v) { p[0] = static_cast<uint8_t>(v >> 8), p[1] = static_cast<uint8_t>(v); }
void put32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}
void put48(uint8_t *p, uint64_t v) {
  for (int i = 0; i < 6; i++) p[i] = static_cast<uint8_t>(v >> (40 - 8 * i));
}
uint16_t get16(const uint8_t *p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t get32(const uint8_t *p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | p[3];
}
uint64_t get48(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 0; i < 6; i++) v = (v << 8) | p[i];
  return v;
}

constexpr size_t kOfferHead = 1 + 6 + 4 + 4 + 32;  // then board and version, each with its length first
constexpr size_t kAskLen = 1 + 6 + 4 + 4 + 2;
constexpr size_t kStatusHead = 1 + 6 + 4 + 1 + 4;
constexpr size_t kCancelLen = 1 + 6 + 4;
constexpr size_t kMaxText = 32;
constexpr size_t kMaxWhy = 160;  // fits a frame (cluster::kMaxBody is 234) after the head
constexpr uint8_t kStatusDone = 2, kStatusFailed = 3;

static_assert(kDataHead + kChunk <= 234, "a chunk fits one cluster frame");
static_assert(kStatusHead + kMaxWhy <= 234, "a status fits one cluster frame");
static_assert(kOfferHead + 2 + 2 * kMaxText <= 234, "an offer fits one cluster frame");
static_assert(kWindow <= 16, "the mask is 16 bits");

uint32_t lenOf(uint32_t index, uint32_t size) {
  const uint32_t off = index * static_cast<uint32_t>(kChunk);
  return std::min<uint32_t>(static_cast<uint32_t>(kChunk), size - off);
}

}  // namespace

const char *stateName(State s) {
  switch (s) {
    case State::Offering: return "offering";
    case State::Moving: return "sending";
    case State::Checking: return "checking";
    case State::Done: return "done";
    case State::Failed: return "failed";
    default: return "idle";
  }
}

// ---- the sender ----------------------------------------------------------------------------------

std::string Sender::start(uint64_t to, uint32_t transfer, uint32_t size, const uint8_t sha[32], const std::string &board,
                          const std::string &fw) {
  if (busy()) return "this node is sending its firmware already";
  if (!to || to == self_) return "choose another member";
  if (!size || size > kMaxImage) return "this node couldn't read its own firmware";
  const uint32_t now = clock_.millis();
  p_ = Progress();
  p_.state = State::Offering;
  p_.peer = to;
  p_.transfer = transfer;
  p_.size = size;
  p_.fw = fw.substr(0, kMaxText);
  p_.startMs = now;
  memcpy(sha_, sha, 32);
  board_ = board.substr(0, kMaxText);
  base_ = 0, want_ = 0, sent_ = 0;
  heardMs_ = now;
  sendOffer();
  return "";
}

void Sender::sendOffer() {
  uint8_t b[kOfferHead + 2 + 2 * kMaxText];
  b[0] = static_cast<uint8_t>(Op::Offer);
  put48(b + 1, p_.peer);
  put32(b + 7, p_.transfer);
  put32(b + 11, p_.size);
  memcpy(b + 15, sha_, 32);
  size_t n = kOfferHead;
  b[n++] = static_cast<uint8_t>(board_.size());
  memcpy(b + n, board_.data(), board_.size()), n += board_.size();
  b[n++] = static_cast<uint8_t>(p_.fw.size());
  memcpy(b + n, p_.fw.data(), p_.fw.size()), n += p_.fw.size();
  offerAtMs_ = clock_.millis();
  send_(b, n);
}

void Sender::sendCancel() {
  uint8_t b[kCancelLen];
  b[0] = static_cast<uint8_t>(Op::Cancel);
  put48(b + 1, p_.peer);
  put32(b + 7, p_.transfer);
  send_(b, sizeof b);
}

void Sender::fail(const std::string &why) {
  p_.state = State::Failed;
  p_.why = why;
  p_.endMs = clock_.millis();
  want_ = 0;
}

void Sender::cancel() {
  if (!busy()) return;
  sendCancel();
  sendCancel();  // (twice: broadcasts aren't acknowledged; the member also gives up when it stops hearing us)
  fail("cancelled here");
}

void Sender::onFrame(uint64_t from, const uint8_t *b, size_t n) {
  if (!n || !busy() || from != p_.peer) return;
  const Op op = static_cast<Op>(b[0]);
  if (op == Op::Ask) {
    if (n < kAskLen || get48(b + 1) != self_ || get32(b + 7) != p_.transfer) return;
    const uint32_t count = chunkCount(p_.size), first = get32(b + 11);
    if (first > count || p_.state == State::Checking) return;  // (all of it is in: a late Ask changes nothing)
    heardMs_ = clock_.millis();
    p_.done = std::min<uint32_t>(p_.size, first * static_cast<uint32_t>(kChunk));
    if (first == count) {  // all of it is in: the member checks it and installs it
      p_.state = State::Checking;
      want_ = 0;
      return;
    }
    if (p_.state == State::Offering) sendAtMs_ = heardMs_ - kGapMs;
    p_.state = State::Moving;
    base_ = first;
    want_ = get16(b + 15);
    for (uint32_t i = 0; i < kWindow; i++)  // (none past the end)
      if (base_ + i >= count) want_ &= static_cast<uint16_t>(~(1u << i));
  } else if (op == Op::Status) {
    if (n < kStatusHead || get48(b + 1) != self_ || get32(b + 7) != p_.transfer) return;
    heardMs_ = clock_.millis();
    if (b[11] == kStatusDone) {
      p_.state = State::Done;
      p_.done = p_.size;
      p_.endMs = heardMs_;
    } else if (b[11] == kStatusFailed) {
      fail(std::string(reinterpret_cast<const char *>(b + kStatusHead), n - kStatusHead));
    }
  }
}

void Sender::tick() {
  if (!busy()) return;
  const uint32_t now = clock_.millis();
  if (now - p_.startMs >= kMaxMs) {
    sendCancel();
    return fail("it took longer than " + std::to_string(kMaxMs / 60000) + " minutes");
  }
  if (p_.state == State::Offering) {
    if (now - p_.startMs >= kOfferMs)
      return fail("no answer from it: it's out of reach, or its firmware is from before 0.39.0 (update it once over USB or Wi-Fi)");
    if (now - offerAtMs_ >= kOfferEveryMs) sendOffer();
    return;
  }
  if (now - heardMs_ >= kQuietMs) {
    if (p_.state == State::Checking)  // (its answer can be lost as it restarts)
      return fail("it had all of it but didn't say whether it installed it: see its page or its version once it's back");
    sendCancel();
    return fail("it stopped answering (out of reach, or it restarted)");
  }
  if (p_.state != State::Moving || !want_) return;
  uint32_t allowed = (now - sendAtMs_) / kGapMs;
  if (!allowed) return;
  sendAtMs_ = now;
  if (allowed > kBurst) allowed = kBurst;
  uint8_t b[kDataHead + kChunk];
  for (; allowed && want_; allowed--) {
    uint32_t i = 0;
    while (!(want_ & (1u << i))) i++;
    want_ &= static_cast<uint16_t>(~(1u << i));
    const uint32_t index = base_ + i, off = index * static_cast<uint32_t>(kChunk), len = lenOf(index, p_.size);
    b[0] = static_cast<uint8_t>(Op::Data);
    put32(b + 1, p_.transfer);
    put32(b + 5, off);
    if (!read_(off, b + kDataHead, len)) {
      sendCancel();
      return fail("this node couldn't read its own firmware");
    }
    send_(b, kDataHead + len);
    sent_++;
  }
}

// ---- the member ----------------------------------------------------------------------------------

void Receiver::onFrame(uint64_t from, const uint8_t *b, size_t n) {
  if (!n) return;
  switch (static_cast<Op>(b[0])) {
    case Op::Offer: takeOffer(from, b, n); break;
    case Op::Data:
      if (n >= kDataHead && from == p_.peer && get32(b + 1) == p_.transfer) {
        if (p_.state == State::Moving) takeData(b, n);
        else if ((p_.state == State::Failed || p_.state == State::Done) && clock_.millis() - statusAtMs_ >= kAskAgainMs)
          sendStatus();  // it hasn't heard how it ended
      }
      break;
    case Op::Cancel:
      if (n >= kCancelLen && get48(b + 1) == self_ && from == p_.peer && get32(b + 7) == p_.transfer && busy())
        fail("cancelled at the node sending it");
      break;
    default: break;
  }
}

void Receiver::takeOffer(uint64_t from, const uint8_t *b, size_t n) {
  if (n < kOfferHead + 2 || get48(b + 1) != self_) return;
  const uint32_t transfer = get32(b + 7), size = get32(b + 11);
  size_t at = kOfferHead;
  const size_t bl = b[at++];
  if (bl > kMaxText || at + bl + 1 > n) return;
  const std::string board(reinterpret_cast<const char *>(b + at), bl);
  at += bl;
  const size_t fl = b[at++];
  if (fl > kMaxText || at + fl > n) return;
  const std::string fw(reinterpret_cast<const char *>(b + at), fl);
  const uint32_t now = clock_.millis();
  if (from == p_.peer && transfer == p_.transfer && p_.state != State::Idle) {
    // This one again: our answer was lost
    if (busy()) heardMs_ = now, ask();
    else sendStatus();
    return;
  }
  if (busy()) {
    if (from != p_.peer) return statusTo(from, transfer, State::Failed, "it is taking firmware from another node right now");
    sink_.abort();  // the same node started again
    release();
  }
  if (p_.state == State::Done) return statusTo(from, transfer, State::Failed, "it has just installed new firmware and is restarting");
  std::string why;
  // (said from the member's side: the sending node's page shows it too)
  if (!size || size > kMaxImage) why = "that firmware's size is wrong";
  else if (board != board_) why = "that firmware is for the " + (board.empty() ? std::string("other") : board) + " board, and the member is a " + board_;
  else if (!fw_share::parseVersion(fw).ok) why = "that firmware's version (" + fw + ") can't be read";
  else if (fw_share::compare(fw, fw_) <= 0) why = "the member has " + fw_ + " already, and that is " + fw;
  if (why.empty()) why = sink_.begin(size);
  p_ = Progress();
  p_.peer = from;
  p_.transfer = transfer;
  p_.size = size;
  p_.fw = fw;
  p_.startMs = now;
  if (!why.empty()) {
    p_.state = State::Failed;
    p_.why = why;
    p_.endMs = now;
    statusLeft_ = 1;
    sendStatus();
    return;
  }
  p_.state = State::Moving;
  memcpy(sha_, b + 15, 32);
  buf_.assign(kWindow * kChunk, 0);
  base_ = 0, got_ = 0;
  hash_.begin();
  heardMs_ = now;
  ask();
}

void Receiver::ask() {
  const uint32_t count = chunkCount(p_.size);
  uint16_t mask = 0;
  askedLast_ = base_;
  for (uint32_t i = 0; i < kWindow && base_ + i < count; i++)
    if (!(got_ & (1u << i))) mask |= static_cast<uint16_t>(1u << i), askedLast_ = base_ + i;
  askedBase_ = base_;
  uint8_t b[kAskLen];
  b[0] = static_cast<uint8_t>(Op::Ask);
  put48(b + 1, p_.peer);
  put32(b + 7, p_.transfer);
  put32(b + 11, base_);
  put16(b + 15, mask);
  askAtMs_ = clock_.millis();
  send_(b, sizeof b);
}

void Receiver::takeData(const uint8_t *b, size_t n) {
  const uint32_t off = get32(b + 5), count = chunkCount(p_.size);
  if (off % kChunk) return;
  const uint32_t index = off / static_cast<uint32_t>(kChunk);
  if (index >= count || n != kDataHead + lenOf(index, p_.size)) return;
  heardMs_ = clock_.millis();
  if (index < base_ || index >= base_ + kWindow) return;  // had it already, or not asked for yet
  const uint32_t bit = index - base_;
  if (!(got_ & (1u << bit))) {
    memcpy(&buf_[(index % kWindow) * kChunk], b + kDataHead, n - kDataHead);
    got_ |= static_cast<uint16_t>(1u << bit);
  }
  // Written in order, as far as it goes
  while (got_ & 1) {
    const uint8_t *c = &buf_[(base_ % kWindow) * kChunk];
    const uint32_t len = lenOf(base_, p_.size);
    hash_.update(c, len);
    const std::string err = sink_.write(c, len);
    if (!err.empty()) return fail(err);
    got_ >>= 1;
    base_++;
    p_.done = std::min<uint32_t>(p_.size, base_ * static_cast<uint32_t>(kChunk));
  }
  if (base_ == count) return finishUp();
  // The next window when half of this one is written; and what's missing once the last chunk asked
  // for has come (the sender sends in order, so the ones before it that didn't come were lost)
  if (base_ >= askedBase_ + kWindow / 2 || index == askedLast_) ask();
}

void Receiver::finishUp() {
  uint8_t sum[32];
  hash_.finish(sum);
  if (memcmp(sum, sha_, 32) != 0) return fail("it arrived damaged (its SHA-256 doesn't match the offer)");
  // Said before the node gets busy installing: the sender knows it is all in from this Ask
  ask();
  const std::string err = sink_.finish();
  release();
  p_.endMs = clock_.millis();
  if (!err.empty()) {
    p_.state = State::Failed;
    p_.why = err;
  } else {
    p_.state = State::Done;
  }
  statusLeft_ = kStatusTimes;
  sendStatus();
}

void Receiver::fail(const std::string &why) {
  if (p_.state == State::Moving) sink_.abort();
  release();
  p_.state = State::Failed;
  p_.why = why;
  p_.endMs = clock_.millis();
  statusLeft_ = kStatusTimes;
  sendStatus();
}

void Receiver::release() {
  std::vector<uint8_t>().swap(buf_);
  got_ = 0;
}

void Receiver::statusTo(uint64_t to, uint32_t transfer, State s, const std::string &why) {
  uint8_t b[kStatusHead + kMaxWhy];
  b[0] = static_cast<uint8_t>(Op::Status);
  put48(b + 1, to);
  put32(b + 7, transfer);
  b[11] = s == State::Done ? kStatusDone : kStatusFailed;
  put32(b + 12, to == p_.peer && transfer == p_.transfer ? p_.done : 0);
  const size_t wn = std::min(why.size(), kMaxWhy);
  memcpy(b + kStatusHead, why.data(), wn);
  send_(b, kStatusHead + wn);
}

void Receiver::sendStatus() {
  if (statusLeft_) statusLeft_--;
  statusAtMs_ = clock_.millis();
  statusTo(p_.peer, p_.transfer, p_.state, p_.why);
}

void Receiver::tick() {
  const uint32_t now = clock_.millis();
  if (p_.state == State::Moving) {
    if (now - heardMs_ >= kQuietMs) return fail("the node sending it went quiet (out of reach, or it restarted)");
    if (now - p_.startMs >= kMaxMs) return fail("it took longer than " + std::to_string(kMaxMs / 60000) + " minutes");
    if (now - askAtMs_ >= kAskAgainMs && now - heardMs_ >= kAskAgainMs) ask();
    return;
  }
  if (statusLeft_ && now - statusAtMs_ >= kStatusEveryMs) sendStatus();
}

}  // namespace fw_link
}  // namespace aether
