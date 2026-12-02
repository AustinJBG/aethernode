// Bluetooth Mesh in aether_core (T-08): the cryptography against the published vectors (FIPS-197,
// SP 800-38A, RFC 4493, SP 800-38C, RFC 3610, Mesh Profile 8.1 and 8.3.1), the network layer both
// ways, segment and PB-ADV reassembly, the composition walk, the sequence counter (A-138) and the
// keys waiting for a job (A-80). Inputs from the air sit in heap buffers of exactly their size, so
// a read past one stops the memory-checked run.
#include <unity.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "aether/mesh_crypto.h"
#include "aether/mesh_net.h"

using namespace aether;
using namespace aether::mesh;

void setUp() {}
void tearDown() {}

static std::vector<uint8_t> hex(const char *s) {
  std::vector<uint8_t> v;
  auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  for (; s[0] && s[1]; s += 2) v.push_back(static_cast<uint8_t>(nib(s[0]) << 4 | nib(s[1])));
  return v;
}

static std::string hexOf(const uint8_t *p, size_t n) {
  static const char *d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) s += d[p[i] >> 4], s += d[p[i] & 15];
  return s;
}

#define EXPECT_HEX(want, p, n) TEST_ASSERT_EQUAL_STRING(want, hexOf(p, n).c_str())

// A buffer of exactly these bytes
struct Exact {
  std::unique_ptr<uint8_t[]> p;
  size_t n;
  explicit Exact(const std::vector<uint8_t> &v) : p(new uint8_t[v.empty() ? 1 : v.size()]), n(v.size()) {
    if (n) memcpy(p.get(), v.data(), n);
  }
};

// ---- cryptography ---------------------------------------------------------------------------------

void test_aes() {
  uint8_t out[16];
  aes128(hex("000102030405060708090a0b0c0d0e0f").data(), hex("00112233445566778899aabbccddeeff").data(), out);
  EXPECT_HEX("69c4e0d86a7b0430d8cdb78070b4c55a", out, 16);  // FIPS-197 C.1
  aes128(hex("2b7e151628aed2a6abf7158809cf4f3c").data(), hex("6bc1bee22e409f96e93d7e117393172a").data(), out);
  EXPECT_HEX("3ad77bb40d7a3660a89ecaf32466ef97", out, 16);  // SP 800-38A F.1.1
}

void test_cmac() {  // RFC 4493 section 4
  const std::vector<uint8_t> key = hex("2b7e151628aed2a6abf7158809cf4f3c");
  const std::vector<uint8_t> m = hex(
      "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411");
  uint8_t out[16];
  cmac(key.data(), nullptr, 0, out);
  EXPECT_HEX("bb1d6929e95937287fa37d129b756746", out, 16);
  cmac(key.data(), m.data(), 16, out);
  EXPECT_HEX("070a16b46b4d4144f79bdd9dd04a287c", out, 16);
  cmac(key.data(), m.data(), 40, out);
  EXPECT_HEX("dfa66747de9ae63030ca32611497c827", out, 16);
}

struct CcmCase {
  const char *key, *nonce, *aad, *msg, *ct, *mic;
};

static void ccmCase(const CcmCase &c) {
  const std::vector<uint8_t> k = hex(c.key), n = hex(c.nonce), a = hex(c.aad), m = hex(c.msg), mic = hex(c.mic);
  std::vector<uint8_t> ct(m.size()), tag(mic.size()), back(m.size());
  TEST_ASSERT_TRUE(ccmEncrypt(k.data(), n.data(), n.size(), a.empty() ? nullptr : a.data(), a.size(), m.data(),
                              m.size(), ct.data(), tag.data(), tag.size()));
  EXPECT_HEX(c.ct, ct.data(), ct.size());
  EXPECT_HEX(c.mic, tag.data(), tag.size());
  TEST_ASSERT_TRUE(ccmDecrypt(k.data(), n.data(), n.size(), a.empty() ? nullptr : a.data(), a.size(), ct.data(),
                              ct.size(), back.data(), tag.data(), tag.size()));
  TEST_ASSERT_TRUE(back == m);
  // a changed byte anywhere fails, and nothing of the plain text is left in the output
  tag[0] ^= 1;
  TEST_ASSERT_FALSE(ccmDecrypt(k.data(), n.data(), n.size(), a.empty() ? nullptr : a.data(), a.size(), ct.data(),
                               ct.size(), back.data(), tag.data(), tag.size()));
  for (uint8_t b : back) TEST_ASSERT_EQUAL_UINT8(0, b);
  tag[0] ^= 1;
  ct.back() ^= 0x80;
  TEST_ASSERT_FALSE(ccmDecrypt(k.data(), n.data(), n.size(), a.empty() ? nullptr : a.data(), a.size(), ct.data(),
                               ct.size(), back.data(), tag.data(), tag.size()));
}

void test_ccm_vectors() {
  // SP 800-38C C.1 and C.2
  ccmCase({"404142434445464748494a4b4c4d4e4f", "10111213141516", "0001020304050607", "20212223", "7162015b",
           "4dac255d"});
  ccmCase({"404142434445464748494a4b4c4d4e4f", "1011121314151617", "000102030405060708090a0b0c0d0e0f",
           "202122232425262728292a2b2c2d2e2f", "d2a1f0e051ea5f62081a7792073d593d", "1fc64fbfaccd"});
  // RFC 3610 packet vector #1
  ccmCase({"c0c1c2c3c4c5c6c7c8c9cacbcccdcecf", "00000003020100a0a1a2a3a4a5", "0001020304050607",
           "08090a0b0c0d0e0f101112131415161718191a1b1c1d1e", "588c979a61c663d2f066d0c2c0f989806d5f6b61dac384",
           "17e8d12cfdf926e0"});
  // Mesh's shape: a 13-byte nonce, no additional data, a 4-byte MIC
  ccmCase({"63964771734fbd76e3b40519d1d94a48", "010007080d1234973612345678", "", "ea0a00576f726c64", "00ffc926b3932314",
           "a75b4681"});
}

void test_ccm_in_place_and_bad_lengths() {
  const std::vector<uint8_t> k = hex("63964771734fbd76e3b40519d1d94a48"), n = hex("010007080d1234973612345678");
  std::vector<uint8_t> buf = hex("ea0a00576f726c64");
  uint8_t mic[4];
  TEST_ASSERT_TRUE(ccmEnc(k.data(), n.data(), buf.data(), buf.size(), buf.data(), mic, 4));
  EXPECT_HEX("00ffc926b3932314", buf.data(), buf.size());
  TEST_ASSERT_TRUE(ccmDec(k.data(), n.data(), buf.data(), buf.size(), buf.data(), mic, 4));
  EXPECT_HEX("ea0a00576f726c64", buf.data(), buf.size());
  uint8_t big[16];
  TEST_ASSERT_FALSE(ccmEnc(k.data(), n.data(), buf.data(), buf.size(), buf.data(), big, 5));   // odd MIC length
  TEST_ASSERT_FALSE(ccmEncrypt(k.data(), n.data(), 6, nullptr, 0, buf.data(), buf.size(), buf.data(), mic, 4));
}

void test_key_functions() {  // Mesh Profile 8.1
  uint8_t out[16];
  s1("test", out);
  EXPECT_HEX("b73cefbd641ef2ea598c2b6efb62f79c", out, 16);
  const std::vector<uint8_t> n1 = hex("3216d1509884b533248541792b877f98"), salt = hex("2ba14ffa0df84a2831938d57d276cab4"),
                             p1 = hex("5a09d60797eeb4478aada59db3352a0d");
  k1(n1.data(), 16, salt.data(), p1.data(), 16, out);
  EXPECT_HEX("f6ed15a8934afbe7d83e8dcb57fcf5d7", out, 16);
  const std::vector<uint8_t> n2 = hex("f7a2a44f8e8a8029064f173ddc1e2b00");
  uint8_t nid = 0, enc[16], priv[16];
  const uint8_t p0 = 0;
  k2(n2.data(), &p0, 1, nid, enc, priv);
  TEST_ASSERT_EQUAL_HEX8(0x7f, nid);
  EXPECT_HEX("9f589181a0f50de73c8070c7a6d27f46", enc, 16);
  EXPECT_HEX("4c715bd4a64b938f99b453351653124f", priv, 16);
  k3(n2.data(), out);
  EXPECT_HEX("ff046958233db014", out, 8);
  TEST_ASSERT_EQUAL_HEX8(0x38, k4(n1.data()));
}

void test_fcs() {
  // 3GPP TS 27.010's FCS is CRC-8/ROHC (reflected, polynomial 0x07, from 0xFF) inverted: the
  // catalogue's check value 0xd0 for "123456789" becomes 0x2f
  const char *s = "123456789";
  TEST_ASSERT_EQUAL_HEX8(0x2f, fcs(reinterpret_cast<const uint8_t *>(s), 9));
}

// ---- network layer -------------------------------------------------------------------------------

static Net message1Net() {
  Net t;
  t.have = true;
  memcpy(t.netKey, hex("7dd7364cd842ad18c17c2b820c84c3d6").data(), 16);
  memcpy(t.appKey, t.netKey, 16);
  t.iv = 0x12345678;
  t.derive();
  return t;
}

void test_message_1_encodes_and_decodes() {  // Mesh Profile 8.3.1
  const Net t = message1Net();
  TEST_ASSERT_EQUAL_HEX8(0x68, t.nid);
  EXPECT_HEX("0953fa93e7caac9638f58820220a398e", t.enc, 16);
  EXPECT_HEX("8b84eedec100067d670971dd2aa700cf", t.priv, 16);
  const std::vector<uint8_t> tp = hex("034b50057e400000010000");
  uint8_t pdu[29];
  const size_t len = netEncode(t, true, 0, 1, 0x1201, 0xfffd, tp.data(), tp.size(), pdu);
  TEST_ASSERT_EQUAL(28, len);  // 9 header and destination, 11 transport, 8 MIC
  EXPECT_HEX("68eca487516765b5e5bfdacbaf6cb7fb6bff871f035444ce83a670df", pdu, len);

  Exact in(std::vector<uint8_t>(pdu, pdu + len));
  NetRx r;
  TEST_ASSERT_TRUE(netDecode(t, in.p.get(), in.n, r));
  TEST_ASSERT_TRUE(r.ctl);
  TEST_ASSERT_EQUAL(0, r.ttl);
  TEST_ASSERT_EQUAL_UINT32(1, r.seq);
  TEST_ASSERT_EQUAL_HEX16(0x1201, r.src);
  TEST_ASSERT_EQUAL_HEX16(0xfffd, r.dst);
  TEST_ASSERT_EQUAL(tp.size(), r.tpLen);
  TEST_ASSERT_EQUAL_MEMORY(tp.data(), r.tp, tp.size());
}

void test_network_pdus_that_dont_decode() {
  const Net t = message1Net();
  const std::vector<uint8_t> good = hex("68eca487516765b5e5bfdacbaf6cb7fb6bff871f035444ce83a670df");
  NetRx r;
  for (size_t i = 0; i < good.size(); i++) {  // any byte changed
    std::vector<uint8_t> v = good;
    v[i] ^= 0x10;
    Exact b(v);
    TEST_ASSERT_FALSE_MESSAGE(netDecode(t, b.p.get(), b.n, r), std::to_string(i).c_str());
  }
  for (size_t n = 0; n < good.size(); n++) {  // cut short
    Exact b(std::vector<uint8_t>(good.begin(), good.begin() + static_cast<long>(n)));
    TEST_ASSERT_FALSE(netDecode(t, b.p.get(), b.n, r));
  }
  std::vector<uint8_t> longer = good;
  longer.push_back(0);
  Exact b(longer);
  TEST_ASSERT_FALSE(netDecode(t, b.p.get(), b.n, r));  // more than a network PDU holds
  TEST_ASSERT_FALSE(netDecode(t, nullptr, 29, r));
  // too much for one PDU, or nothing
  uint8_t pdu[29], tp[20] = {0};
  TEST_ASSERT_EQUAL(0, netEncode(t, true, 0, 1, 1, 2, tp, 13, pdu));
  TEST_ASSERT_EQUAL(0, netEncode(t, false, 0, 1, 1, 2, tp, 17, pdu));
  TEST_ASSERT_EQUAL(0, netEncode(t, false, 0, 1, 1, 2, tp, 0, pdu));
}

static Net someNet() {
  Net n;
  n.have = true;
  memcpy(n.netKey, hex("00112233445566778899aabbccddeeff").data(), 16);
  memcpy(n.appKey, hex("0f1e2d3c4b5a69788796a5b4c3d2e1f0").data(), 16);
  n.iv = 7;
  n.derive();
  return n;
}

void test_an_access_message_round_trip() {
  const Net n = someNet();
  const std::vector<uint8_t> acc = hex("26112233445566778899");  // a Sidus-sized command
  uint8_t adv[31];
  const size_t len = accessAdv(n, 7, 0x123456, 0x0002, 0x0105, acc.data(), acc.size(), adv);
  TEST_ASSERT_EQUAL(2 + 9 + 1 + acc.size() + 4 + 4, len);
  TEST_ASSERT_EQUAL(len - 1, adv[0]);
  TEST_ASSERT_EQUAL_HEX8(0x2A, adv[1]);

  Exact pdu(std::vector<uint8_t>(adv + 2, adv + len));
  NetRx r;
  TEST_ASSERT_TRUE(netDecode(n, pdu.p.get(), pdu.n, r));
  TEST_ASSERT_FALSE(r.ctl);
  TEST_ASSERT_EQUAL(7, r.ttl);
  TEST_ASSERT_EQUAL_HEX32(0x123456, r.seq);
  TEST_ASSERT_EQUAL_HEX16(0x0002, r.src);
  TEST_ASSERT_EQUAL_HEX16(0x0105, r.dst);
  TEST_ASSERT_EQUAL_HEX8(0x40 | n.aid, r.tp[0]);  // unsegmented, with the app key
  uint8_t out[16];
  size_t outLen = 0;
  TEST_ASSERT_TRUE(upperDecrypt(n, nullptr, r.tp[0], false, r.seq, r.src, r.dst, r.tp + 1, r.tpLen - 1, out, outLen));
  TEST_ASSERT_EQUAL(acc.size(), outLen);
  TEST_ASSERT_EQUAL_MEMORY(acc.data(), out, outLen);
  // the wrong sequence number (another nonce), or no device key for a device-key message
  TEST_ASSERT_FALSE(upperDecrypt(n, nullptr, r.tp[0], false, r.seq + 1, r.src, r.dst, r.tp + 1, r.tpLen - 1, out, outLen));
  TEST_ASSERT_FALSE(upperDecrypt(n, nullptr, 0x00, false, r.seq, r.src, r.dst, r.tp + 1, r.tpLen - 1, out, outLen));
  TEST_ASSERT_FALSE(upperDecrypt(n, nullptr, r.tp[0], false, r.seq, r.src, r.dst, r.tp + 1, 4, out, outLen));

  // too long for one advertisement, no message, no keys
  const std::vector<uint8_t> twelve(12, 0x55);
  TEST_ASSERT_EQUAL(0, accessAdv(n, 7, 1, 2, 3, twelve.data(), 12, adv));
  TEST_ASSERT_EQUAL(0, accessAdv(n, 7, 1, 2, 3, acc.data(), 0, adv));
  Net none;
  TEST_ASSERT_EQUAL(0, accessAdv(none, 7, 1, 2, 3, acc.data(), acc.size(), adv));
}

// ---- segments in ---------------------------------------------------------------------------------------

// One segment of a segmented access message, as netDecode gives it
static NetRx segment(uint16_t src, uint32_t seq, uint16_t seqZero, uint8_t segO, uint8_t segN,
                     const std::vector<uint8_t> &data) {
  NetRx r;
  r.ctl = false;
  r.seq = seq;
  r.src = src;
  r.dst = 0x0001;
  r.tp[0] = 0x80 | 0x40 | 0x05;  // segmented, app key, AID 5
  r.tp[1] = static_cast<uint8_t>((seqZero >> 6) & 0x7F);
  r.tp[2] = static_cast<uint8_t>(((seqZero & 0x3F) << 2) | (segO >> 3));
  r.tp[3] = static_cast<uint8_t>(((segO & 7) << 5) | segN);
  memcpy(r.tp + 4, data.data(), data.size());
  r.tpLen = 4 + data.size();
  return r;
}

void test_segments_out_of_order() {
  std::vector<uint8_t> upper(29);
  for (size_t i = 0; i < upper.size(); i++) upper[i] = static_cast<uint8_t>(i * 7 + 1);
  const auto part = [&](size_t from, size_t n) {
    return std::vector<uint8_t>(upper.begin() + static_cast<long>(from), upper.begin() + static_cast<long>(from + n));
  };
  SarRx s;
  uint32_t block = 0;
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, s.feed(segment(0x0105, 102, 100, 2, 2, part(24, 5)), block));
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, s.feed(segment(0x0105, 100, 100, 0, 2, part(0, 12)), block));
  TEST_ASSERT_EQUAL(SarRx::Result::Complete, s.feed(segment(0x0105, 101, 100, 1, 2, part(12, 12)), block));
  TEST_ASSERT_EQUAL_HEX32(0x7, block);
  TEST_ASSERT_EQUAL(29, s.total());
  TEST_ASSERT_EQUAL_MEMORY(upper.data(), s.d, 29);
  TEST_ASSERT_EQUAL_UINT32(100, s.seqAuth);
  TEST_ASSERT_EQUAL_HEX8(0x45, s.hdr);
  TEST_ASSERT_FALSE(s.szmic);
  // one of them again: the sender missed our ack
  block = 0;
  TEST_ASSERT_EQUAL(SarRx::Result::Ack, s.feed(segment(0x0105, 101, 100, 1, 2, part(12, 12)), block));
  TEST_ASSERT_EQUAL_HEX32(0x7, block);
}

void test_segments_that_dont_fit() {
  SarRx s;
  uint32_t block = 0;
  const std::vector<uint8_t> twelve(12, 1), five(5, 2);
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, s.feed(segment(9, 50, 50, 0, 2, twelve), block));
  // another count of segments for the same message, an offset past the last, a short middle one
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, s.feed(segment(9, 51, 50, 1, 1, five), block));
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, s.feed(segment(9, 52, 50, 3, 2, five), block));
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, s.feed(segment(9, 51, 50, 1, 2, five), block));
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, s.feed(segment(9, 52, 50, 2, 2, five), block));
  TEST_ASSERT_EQUAL_HEX32(0x5, s.got);  // segment 1 never came right
  // 32 segments of 12 fill the 384 bytes exactly; a last segment longer than 12 would run past them
  SarRx big;
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, big.feed(segment(9, 80, 80, 31, 31, twelve), block));
  TEST_ASSERT_EQUAL_HEX32(0x80000000u, big.got);
  SarRx over;
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, over.feed(segment(9, 81, 81, 31, 31, std::vector<uint8_t>(16, 3)), block));
  TEST_ASSERT_EQUAL_HEX32(0, over.got);
  // a control message, or too short
  NetRx ctl = segment(9, 60, 60, 0, 0, five);
  ctl.ctl = true;
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, big.feed(ctl, block));
  NetRx shortOne = segment(9, 60, 60, 0, 0, five);
  shortOne.tpLen = 4;
  TEST_ASSERT_EQUAL(SarRx::Result::Nothing, big.feed(shortOne, block));
}

// ---- PB-ADV ------------------------------------------------------------------------------------------

static std::vector<uint8_t> pb(uint32_t id, uint8_t trans, const std::vector<uint8_t> &g) {
  std::vector<uint8_t> v = {static_cast<uint8_t>(id >> 24), static_cast<uint8_t>(id >> 16), static_cast<uint8_t>(id >> 8),
                            static_cast<uint8_t>(id), trans};
  v.insert(v.end(), g.begin(), g.end());
  return v;
}

static std::vector<uint8_t> start(uint8_t segN, const std::vector<uint8_t> &pdu, size_t first, uint8_t fcsByte) {
  std::vector<uint8_t> g = {static_cast<uint8_t>(segN << 2), static_cast<uint8_t>(pdu.size() >> 8),
                            static_cast<uint8_t>(pdu.size()), fcsByte};
  g.insert(g.end(), pdu.begin(), pdu.begin() + static_cast<long>(first));
  return g;
}

static bool feed(PbLink &L, const std::vector<uint8_t> &v, uint8_t &ack) {
  Exact b(v);
  return L.feed(b.p.get(), b.n, ack);
}

void test_pb_adv_transactions() {
  PbLink L;
  L.open = true;
  L.id = 0x11223344;
  uint8_t ack = 0;
  // one segment
  const std::vector<uint8_t> caps = hex("0101000100000000000000");
  TEST_ASSERT_TRUE(feed(L, pb(L.id, 0x80, start(0, caps, caps.size(), fcs(caps.data(), caps.size()))), ack));
  TEST_ASSERT_EQUAL_HEX8(0x80, ack);
  TEST_ASSERT_TRUE(L.rxReady);
  TEST_ASSERT_EQUAL(caps.size(), L.pduLen);
  TEST_ASSERT_EQUAL_MEMORY(caps.data(), L.pdu, caps.size());
  // it again: acked again, nothing new
  L.rxReady = false;
  ack = 0;
  TEST_ASSERT_TRUE(feed(L, pb(L.id, 0x80, start(0, caps, caps.size(), fcs(caps.data(), caps.size()))), ack));
  TEST_ASSERT_EQUAL_HEX8(0x80, ack);
  TEST_ASSERT_FALSE(L.rxReady);

  // two segments, the continuation first (a public key's 65 bytes: 20, then 23, 22)
  std::vector<uint8_t> key(65);
  for (size_t i = 0; i < key.size(); i++) key[i] = static_cast<uint8_t>(0xA0 + i);
  std::vector<uint8_t> c1 = {(1 << 2) | 2}, c2 = {(2 << 2) | 2};
  c1.insert(c1.end(), key.begin() + 20, key.begin() + 43);
  c2.insert(c2.end(), key.begin() + 43, key.end());
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 0x81, c2), ack));
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 0x81, start(2, key, 20, fcs(key.data(), key.size()))), ack));
  TEST_ASSERT_TRUE(feed(L, pb(L.id, 0x81, c1), ack));
  TEST_ASSERT_EQUAL_HEX8(0x81, ack);
  TEST_ASSERT_EQUAL(65, L.pduLen);
  TEST_ASSERT_EQUAL_MEMORY(key.data(), L.pdu, 65);

  // our transaction acked; the link closed
  L.tx = 3;
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 3, {0x01}), ack));
  TEST_ASSERT_TRUE(L.acked);
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 0, {(2 << 2) | 3, 0x02}), ack));
  TEST_ASSERT_TRUE(L.closed);
  TEST_ASSERT_EQUAL(2, L.closeReason);
}

void test_pb_adv_that_is_rejected() {
  PbLink L;
  L.open = true;
  L.id = 0x01020304;
  uint8_t ack = 0;
  const std::vector<uint8_t> pdu = hex("0500112233445566778899aabbccddeeff");
  // a bad FCS: noted, not taken, not acked
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 0x82, start(0, pdu, pdu.size(), static_cast<uint8_t>(fcs(pdu.data(), pdu.size()) ^ 1))), ack));
  TEST_ASSERT_TRUE(L.badFcs);
  TEST_ASSERT_FALSE(L.rxReady);
  // another link's, too many segments, a continuation past the fourth, a start cut short
  TEST_ASSERT_FALSE(feed(L, pb(0x01020305, 0x83, start(0, pdu, pdu.size(), fcs(pdu.data(), pdu.size()))), ack));
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 0x84, start(4, pdu, pdu.size(), fcs(pdu.data(), pdu.size()))), ack));
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 0x85, {(4 << 2) | 2, 1, 2, 3}), ack));
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 0x86, {0x00, 0x00}), ack));
  // longer than it can hold
  std::vector<uint8_t> big(81, 1);
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 0x87, start(3, big, 20, fcs(big.data(), big.size()))), ack));
  TEST_ASSERT_FALSE(L.rxReady);
  // anything at all, too short, or with no link open
  for (size_t n = 0; n < 6; n++) {
    Exact b(std::vector<uint8_t>(n, 0));
    TEST_ASSERT_FALSE(L.feed(b.p.get(), b.n, ack));
  }
  L.open = false;
  TEST_ASSERT_FALSE(feed(L, pb(L.id, 0x88, start(0, pdu, pdu.size(), fcs(pdu.data(), pdu.size()))), ack));
}

// ---- composition data ----------------------------------------------------------------------------

struct Model {
  uint8_t elem;
  bool vendor;
  std::string id;
};

static bool walk(const std::vector<uint8_t> &v, std::vector<Model> &out) {
  Exact b(v);
  out.clear();
  return forEachModel(b.p.get(), b.n, [&](uint8_t e, bool vendor, const uint8_t *id, size_t len) {
    out.push_back({e, vendor, hexOf(id, len)});
  });
}

void test_composition_walk() {
  // header (CID, PID, VID, CRPL, features), element 0: 2 SIG models and a vendor one; element 1:
  // a vendor one
  const std::vector<uint8_t> comp = hex("1102010002000a000300" "0000" "0201" "0000" "0010" "11223344" "0000" "0001" "55667788");
  std::vector<Model> m;
  TEST_ASSERT_TRUE(walk(comp, m));
  TEST_ASSERT_EQUAL(4, m.size());
  TEST_ASSERT_EQUAL(0, m[0].elem);
  TEST_ASSERT_FALSE(m[0].vendor);
  TEST_ASSERT_EQUAL_STRING("0000", m[0].id.c_str());
  TEST_ASSERT_EQUAL_STRING("0010", m[1].id.c_str());
  TEST_ASSERT_TRUE(m[2].vendor);
  TEST_ASSERT_EQUAL_STRING("11223344", m[2].id.c_str());
  TEST_ASSERT_EQUAL(1, m[3].elem);
  TEST_ASSERT_TRUE(m[3].vendor);
  TEST_ASSERT_EQUAL_STRING("55667788", m[3].id.c_str());

  // cut anywhere: what came before is given, and it says it stopped partway (except right after
  // element 0, which is a whole composition of one element)
  for (size_t n = 11; n < comp.size(); n++) {
    const bool whole = walk(std::vector<uint8_t>(comp.begin(), comp.begin() + static_cast<long>(n)), m);
    TEST_ASSERT_EQUAL_MESSAGE(n == 22, whole, std::to_string(n).c_str());
    TEST_ASSERT_TRUE(m.size() <= 4);
  }
  walk(std::vector<uint8_t>(comp.begin(), comp.begin() + 25), m);
  TEST_ASSERT_EQUAL(3, m.size());
  TEST_ASSERT_TRUE(walk(std::vector<uint8_t>(comp.begin(), comp.begin() + 10), m));  // no elements
  TEST_ASSERT_EQUAL(0, m.size());
  for (size_t n = 0; n < 10; n++) TEST_ASSERT_FALSE(walk(std::vector<uint8_t>(n, 0), m));
}

// ---- sequence numbers (A-138) --------------------------------------------------------------------------

void test_sequence_numbers_wait_for_a_store() {
  SeqAlloc s;
  s.begin(500);
  TEST_ASSERT_EQUAL_UINT32(0, s.take());  // nothing stored yet: none is safe
  uint32_t upTo = 0;
  TEST_ASSERT_TRUE(s.due(0, upTo));
  TEST_ASSERT_EQUAL_UINT32(500 + SeqAlloc::kBlock, upTo);
  TEST_ASSERT_FALSE(s.due(0, upTo));  // already storing
  s.stored(upTo, false, 0);
  TEST_ASSERT_EQUAL_UINT32(1, s.fails);
  TEST_ASSERT_EQUAL_UINT32(0, s.take());
  TEST_ASSERT_FALSE(s.due(SeqAlloc::kRetryMs - 1, upTo));  // tried again a second later
  TEST_ASSERT_TRUE(s.due(SeqAlloc::kRetryMs, upTo));
  s.stored(upTo, true, SeqAlloc::kRetryMs);
  TEST_ASSERT_EQUAL_UINT32(0, s.fails);
  TEST_ASSERT_EQUAL_UINT32(500, s.take());
  TEST_ASSERT_EQUAL_UINT32(501, s.take());
}

void test_a_failing_store_never_reuses_a_number() {
  SeqAlloc s;
  s.begin(0);
  uint32_t upTo = 0, now = 0, lastGood = 0, prev = 0;
  TEST_ASSERT_TRUE(s.due(now, upTo));
  s.stored(upTo, true, now);
  lastGood = upTo;
  bool storesWork = true;
  size_t zeros = 0;
  for (int i = 0; i < 5000; i++) {
    if (i == 100) storesWork = false;  // the flash stops taking it
    if (s.due(now, upTo)) {
      s.stored(upTo, storesWork, now);
      if (storesWork) lastGood = upTo;
    }
    const uint32_t n = s.take();
    if (!n) {
      zeros++;
    } else {
      TEST_ASSERT_TRUE(n < lastGood);  // after a restart the count carries on from lastGood
      TEST_ASSERT_TRUE(n > prev);
      prev = n;
    }
    now += 50;
  }
  TEST_ASSERT_TRUE(zeros > 0);
  TEST_ASSERT_TRUE(s.fails > 1);  // counted, for the status
  // a fresh address starts again from 1, and waits for its own store
  s.restart(1);
  TEST_ASSERT_EQUAL_UINT32(0, s.take());
  now += SeqAlloc::kRetryMs;
  TEST_ASSERT_TRUE(s.due(now, upTo));
  s.stored(upTo, true, now);
  TEST_ASSERT_EQUAL_UINT32(1, s.take());
}

// O-18: the count is stored ahead in big steps: 10,000 numbers take at most 10 writes, and a
// restart from any stored count never hands out a number already used
void test_sequence_numbers_are_stored_rarely() {
  SeqAlloc s;
  s.begin(0);
  uint32_t upTo = 0, writes = 0, lastStored = 0, top = 0;
  for (int i = 0; i < 10000; i++) {
    if (s.due(0, upTo)) {
      s.stored(upTo, true, 0);
      lastStored = upTo, writes++;
    }
    const uint32_t n = s.take();
    TEST_ASSERT_TRUE(n > top);
    top = n;
    if (i % 997 == 0) {  // a restart now, from what is stored: it starts above every number used
      SeqAlloc after;
      after.begin(lastStored);
      uint32_t u = 0;
      TEST_ASSERT_TRUE(after.due(0, u));
      after.stored(u, true, 0);
      TEST_ASSERT_TRUE(after.take() > top);
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(writes <= 10, std::to_string(writes).c_str());
  TEST_ASSERT_TRUE(writes >= 5);
}

// ---- keys (A-80) -------------------------------------------------------------------------------------

void test_keys_wait_for_a_job() {
  KeySet a;
  a.have = true;
  memcpy(a.netKey, hex("7dd7364cd842ad18c17c2b820c84c3d6").data(), 16);
  a.iv = 0x12345678;
  a.addr = 0x0002;
  KeySet b = a;
  b.netKey[0] ^= 1;
  b.addr = 0x0003;

  KeyHolder k;
  TEST_ASSERT_FALSE(k.net().have);
  TEST_ASSERT_TRUE(k.set(a, false));
  TEST_ASSERT_TRUE(k.net().have);
  TEST_ASSERT_EQUAL_HEX8(0x68, k.net().nid);  // derived (message #1's network key)
  TEST_ASSERT_EQUAL_HEX16(0x0002, k.own());
  TEST_ASSERT_FALSE(k.pending());

  // a job is using them: the new ones wait
  TEST_ASSERT_FALSE(k.set(b, true));
  TEST_ASSERT_TRUE(k.pending());
  TEST_ASSERT_EQUAL_HEX16(0x0002, k.own());
  TEST_ASSERT_EQUAL_HEX8(0x68, k.net().nid);
  TEST_ASSERT_FALSE(k.apply(true));
  TEST_ASSERT_TRUE(k.apply(false));
  TEST_ASSERT_FALSE(k.pending());
  TEST_ASSERT_EQUAL_HEX16(0x0003, k.own());
  TEST_ASSERT_EQUAL_MEMORY(b.netKey, k.current().netKey, 16);
  TEST_ASSERT_FALSE(k.apply(false));  // nothing more to put in

  // keys taken away
  KeySet none;
  TEST_ASSERT_TRUE(k.set(none, false));
  TEST_ASSERT_FALSE(k.net().have);
}

// T-13: at the end of the 24-bit count no number is handed out (one more would wrap to 0, a number
// the lights have seen); a fresh address counts from 1 again
void test_sequence_numbers_stop_at_24_bits() {
  SeqAlloc a;
  a.begin(0xFFFFFE);
  uint32_t upTo = 0;
  TEST_ASSERT_TRUE(a.due(0, upTo));
  a.stored(upTo, true, 0);
  TEST_ASSERT_EQUAL_UINT32(0xFFFFFE, a.take());
  TEST_ASSERT_EQUAL_UINT32(0xFFFFFF, a.take());
  TEST_ASSERT_EQUAL_UINT32(0, a.take());
  TEST_ASSERT_EQUAL_UINT32(0, a.take());
  a.restart(1);
  TEST_ASSERT_TRUE(a.due(0, upTo));
  a.stored(upTo, true, 0);
  TEST_ASSERT_EQUAL_UINT32(1, a.take());
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_sequence_numbers_stop_at_24_bits);
  RUN_TEST(test_aes);
  RUN_TEST(test_cmac);
  RUN_TEST(test_ccm_vectors);
  RUN_TEST(test_ccm_in_place_and_bad_lengths);
  RUN_TEST(test_key_functions);
  RUN_TEST(test_fcs);
  RUN_TEST(test_message_1_encodes_and_decodes);
  RUN_TEST(test_network_pdus_that_dont_decode);
  RUN_TEST(test_an_access_message_round_trip);
  RUN_TEST(test_segments_out_of_order);
  RUN_TEST(test_segments_that_dont_fit);
  RUN_TEST(test_pb_adv_transactions);
  RUN_TEST(test_pb_adv_that_is_rejected);
  RUN_TEST(test_composition_walk);
  RUN_TEST(test_sequence_numbers_wait_for_a_store);
  RUN_TEST(test_a_failing_store_never_reuses_a_number);
  RUN_TEST(test_sequence_numbers_are_stored_rarely);
  RUN_TEST(test_keys_wait_for_a_job);
  return UNITY_END();
}
