#include "mesh_net.h"

#include <cstring>

namespace aether {
namespace mesh {

void Net::derive() {
  const uint8_t p0 = 0;
  k2(netKey, &p0, 1, nid, enc, priv);
  aid = k4(appKey);
}

// ---- network layer (3.4) -------------------------------------------------------------------------

namespace {

void putIv(uint8_t *p, uint32_t iv) {
  p[0] = static_cast<uint8_t>(iv >> 24);
  p[1] = static_cast<uint8_t>(iv >> 16);
  p[2] = static_cast<uint8_t>(iv >> 8);
  p[3] = static_cast<uint8_t>(iv);
}

// PECB: the privacy key over (5 zero bytes, IV index, the PDU's encrypted bytes 7-13)
void privacy(const Net &net, const uint8_t *pdu, uint8_t pecb[16]) {
  uint8_t pp[16] = {0};
  putIv(pp + 5, net.iv);
  memcpy(pp + 9, pdu + 7, 7);
  aes128(net.priv, pp, pecb);
}

}  // namespace

void netNonce(const Net &net, uint8_t n[13], uint8_t ctlTtl, uint32_t seq, uint16_t src) {
  n[0] = 0x00;
  n[1] = ctlTtl;
  n[2] = static_cast<uint8_t>(seq >> 16);
  n[3] = static_cast<uint8_t>(seq >> 8);
  n[4] = static_cast<uint8_t>(seq);
  n[5] = static_cast<uint8_t>(src >> 8);
  n[6] = static_cast<uint8_t>(src);
  n[7] = n[8] = 0;
  putIv(n + 9, net.iv);
}

size_t netEncode(const Net &net, bool ctl, uint8_t ttl, uint32_t seq, uint16_t src, uint16_t dst, const uint8_t *tp,
                 size_t tpLen, uint8_t out[29]) {
  const size_t micLen = ctl ? 8 : 4;
  if (!tp || tpLen < 1 || 9 + tpLen + micLen > 29) return 0;
  const uint8_t ctlTtl = static_cast<uint8_t>((ctl ? 0x80 : 0) | (ttl & 0x7F));
  uint8_t nonce[13], plain[20];
  netNonce(net, nonce, ctlTtl, seq, src);
  plain[0] = static_cast<uint8_t>(dst >> 8);
  plain[1] = static_cast<uint8_t>(dst);
  memcpy(plain + 2, tp, tpLen);
  if (!ccmEnc(net.enc, nonce, plain, 2 + tpLen, out + 7, out + 7 + 2 + tpLen, micLen)) return 0;
  out[0] = static_cast<uint8_t>(((net.iv & 1) << 7) | net.nid);
  const uint8_t hdr[6] = {ctlTtl, static_cast<uint8_t>(seq >> 16), static_cast<uint8_t>(seq >> 8),
                          static_cast<uint8_t>(seq), static_cast<uint8_t>(src >> 8), static_cast<uint8_t>(src)};
  uint8_t pecb[16];
  privacy(net, out, pecb);
  for (int i = 0; i < 6; i++) out[1 + i] = static_cast<uint8_t>(hdr[i] ^ pecb[i]);
  return 7 + 2 + tpLen + micLen;
}

bool netDecode(const Net &net, const uint8_t *p, size_t n, NetRx &r) {
  if (!p || n < 14 || n > 29 || (p[0] & 0x7F) != net.nid) return false;
  uint8_t pecb[16], hdr[6];
  privacy(net, p, pecb);
  for (int i = 0; i < 6; i++) hdr[i] = static_cast<uint8_t>(p[1 + i] ^ pecb[i]);
  r.ctl = hdr[0] & 0x80;
  r.ttl = hdr[0] & 0x7F;
  r.seq = (static_cast<uint32_t>(hdr[1]) << 16) | (static_cast<uint32_t>(hdr[2]) << 8) | hdr[3];
  r.src = static_cast<uint16_t>((hdr[4] << 8) | hdr[5]);
  const size_t micLen = r.ctl ? 8 : 4;
  if (n < 7 + 3 + micLen) return false;
  const size_t encLen = n - 7 - micLen;
  uint8_t nonce[13], plain[22];
  netNonce(net, nonce, hdr[0], r.seq, r.src);
  if (encLen > sizeof(plain) || encLen - 2 > sizeof(r.tp) ||
      !ccmDec(net.enc, nonce, p + 7, encLen, plain, p + 7 + encLen, micLen))
    return false;
  r.dst = static_cast<uint16_t>((plain[0] << 8) | plain[1]);
  r.tpLen = encLen - 2;
  memcpy(r.tp, plain + 2, r.tpLen);
  return true;
}

// ---- upper transport (3.6) ---------------------------------------------------------------------------

void appNonce(const Net &net, uint8_t n[13], bool dev, bool szmic, uint32_t seq, uint16_t src, uint16_t dst) {
  n[0] = dev ? 0x02 : 0x01;
  n[1] = szmic ? 0x80 : 0x00;
  n[2] = static_cast<uint8_t>(seq >> 16);
  n[3] = static_cast<uint8_t>(seq >> 8);
  n[4] = static_cast<uint8_t>(seq);
  n[5] = static_cast<uint8_t>(src >> 8);
  n[6] = static_cast<uint8_t>(src);
  n[7] = static_cast<uint8_t>(dst >> 8);
  n[8] = static_cast<uint8_t>(dst);
  putIv(n + 9, net.iv);
}

bool upperDecrypt(const Net &net, const uint8_t *devKey, uint8_t hdr, bool szmic, uint32_t seq, uint16_t src,
                  uint16_t dst, const uint8_t *in, size_t n, uint8_t *out, size_t &outLen) {
  const size_t mic = szmic ? 8 : 4;
  if (!in || n <= mic) return false;
  const bool akf = hdr & 0x40;
  if (akf && (hdr & 0x3F) != net.aid) return false;
  if (!akf && !devKey) return false;
  uint8_t nonce[13];
  appNonce(net, nonce, !akf, szmic, seq, src, dst);
  outLen = n - mic;
  return ccmDec(akf ? net.appKey : devKey, nonce, in, outLen, out, in + outLen, mic);
}

size_t accessAdv(const Net &net, uint8_t ttl, uint32_t seq, uint16_t src, uint16_t dst, const uint8_t *acc, size_t n,
                 uint8_t adv[31]) {
  if (!net.have || !acc || n < 1 || n > 11) return 0;  // unsegmented: up to 11 bytes with a 4-byte MIC
  uint8_t nonce[13], tp[16], pdu[29];
  appNonce(net, nonce, false, false, seq, src, dst);
  tp[0] = static_cast<uint8_t>(0x40 | net.aid);
  if (!ccmEnc(net.appKey, nonce, acc, n, tp + 1, tp + 1 + n, 4)) return 0;
  const size_t len = netEncode(net, false, ttl, seq, src, dst, tp, 1 + n + 4, pdu);
  if (!len) return 0;
  adv[0] = static_cast<uint8_t>(len + 1);
  adv[1] = 0x2A;
  memcpy(adv + 2, pdu, len);
  return len + 2;
}

// ---- lower transport (3.5): segments in ----------------------------------------------------------------

SarRx::Result SarRx::feed(const NetRx &r, uint32_t &ackBlock) {
  if (r.ctl || r.tpLen < 5 || !(r.tp[0] & 0x80)) return Result::Nothing;
  const bool sz = r.tp[1] & 0x80;
  const uint16_t zero = static_cast<uint16_t>(((r.tp[1] & 0x7F) << 6) | (r.tp[2] >> 2));
  const uint8_t segO = static_cast<uint8_t>(((r.tp[2] & 3) << 3) | (r.tp[3] >> 5));
  const uint8_t n = r.tp[3] & 0x1F;
  if (segO > n) return Result::Nothing;
  if (!active || src != r.src || seqZero != zero) {
    *this = SarRx();
    active = true;
    src = r.src;
    seqZero = zero;
    segN = n;
    hdr = r.tp[0] & 0x7F;
    szmic = sz;
    seqAuth = r.seq - ((r.seq - zero) & 0x1FFF);
  }
  if (n != segN) return Result::Nothing;  // (a segment that disagrees about how many there are)
  const uint32_t all = segN >= 31 ? 0xFFFFFFFFu : ((1u << (segN + 1)) - 1);
  if (done) {
    ackBlock = all;  // it missed our ack
    return Result::Ack;
  }
  const size_t len = r.tpLen - 4;
  if (static_cast<size_t>(segO) * 12 + len > sizeof(d) || (segO < segN && len != 12)) return Result::Nothing;
  memcpy(d + static_cast<size_t>(segO) * 12, r.tp + 4, len);
  if (segO == segN) lastLen = static_cast<uint16_t>(len);
  got |= 1u << segO;
  if (got != all) return Result::Nothing;
  done = true;
  ackBlock = all;
  return Result::Complete;
}

// ---- PB-ADV (5.2.1) ------------------------------------------------------------------------------------

bool PbLink::feed(const uint8_t *p, size_t n, uint8_t &ackTrans) {
  if (!p || n < 6 || !open) return false;
  const uint32_t lid = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                       (static_cast<uint32_t>(p[2]) << 8) | p[3];
  if (lid != id) return false;
  const uint8_t trans = p[4];
  const uint8_t *g = p + 5;
  const size_t gl = n - 5;
  switch (g[0] & 3) {
    case 3: {  // bearer control
      const uint8_t op = g[0] >> 2;
      if (op == 1) up = true;
      else if (op == 2) closed = true, closeReason = gl > 1 ? g[1] : 0xFF;
      return false;
    }
    case 1:  // transaction ack
      if (trans == tx) acked = true;
      return false;
    case 0: {  // transaction start
      if (gl < 4) return false;
      if (trans == rxDone) return ackTrans = trans, true;
      if (trans != rxTrans) rxTrans = trans, rxGot = 0;
      const uint8_t segN = g[0] >> 2;
      const uint16_t total = static_cast<uint16_t>((g[1] << 8) | g[2]);
      // At most 80 bytes: the start's 20 and three continuations of 23
      if (total > sizeof(rx) || segN > 3) return false;
      rxSegN = segN;
      rxTotal = total;
      rxFcs = g[3];
      const size_t len = gl - 4;
      memcpy(rx, g + 4, len > rxTotal ? rxTotal : len);
      rxGot |= 1;
      break;
    }
    default: {  // continuation
      if (trans == rxDone) return ackTrans = trans, true;
      if (trans != rxTrans) rxTrans = trans, rxGot = 0, rxTotal = 0;
      const uint8_t idx = g[0] >> 2;
      if (!idx || idx > 3) return false;
      const size_t off = 20 + (static_cast<size_t>(idx) - 1) * 23;
      if (off + gl - 1 > sizeof(rx)) return false;
      memcpy(rx + off, g + 1, gl - 1);
      rxGot |= 1u << idx;
      break;
    }
  }
  if (!rxTotal || rxTrans != trans || rxGot != ((1u << (rxSegN + 1)) - 1)) return false;
  if (fcs(rx, rxTotal) != rxFcs) {
    badFcs = true;
    rxGot = 0;
    return false;
  }
  memcpy(pdu, rx, rxTotal);
  pduLen = rxTotal;
  rxReady = true;
  rxDone = trans;
  rxTrans = 0xFF;
  return ackTrans = trans, true;
}

// ---- keys ------------------------------------------------------------------------------------------------

bool KeyHolder::apply(bool busy) {
  if (!pending_ || busy) return false;
  cur_ = next_;
  net_.have = cur_.have;
  memcpy(net_.netKey, cur_.netKey, 16);
  memcpy(net_.appKey, cur_.appKey, 16);
  net_.iv = cur_.iv;
  if (net_.have) net_.derive();
  pending_ = false;
  return true;
}

}  // namespace mesh
}  // namespace aether
