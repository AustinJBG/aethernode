// sACN and Art-Net parsing, patch and dimmer curves.
#include <unity.h>

#include <cstring>
#include <vector>

#include "../fakes.h"
#include "aether/artnet.h"
#include "aether/config.h"
#include "aether/node_core.h"
#include "aether/patch.h"
#include "aether/sacn.h"

using namespace aether;

void setUp() {}
void tearDown() {}

// Builds an E1.31 data packet the way a console sends it
static std::vector<uint8_t> e131(uint16_t universe, uint8_t priority, uint8_t seq, const std::vector<uint8_t> &slots,
                                 uint8_t startCode = 0, uint8_t options = 0) {
  const size_t n = 126 + slots.size();
  std::vector<uint8_t> p(n, 0);
  auto put16 = [&](size_t at, uint16_t v) { p[at] = v >> 8, p[at + 1] = v & 0xff; };
  auto put32 = [&](size_t at, uint32_t v) { put16(at, v >> 16), put16(at + 2, v & 0xffff); };
  put16(0, 0x0010);
  const char id[12] = {'A', 'S', 'C', '-', 'E', '1', '.', '1', '7', 0, 0, 0};
  memcpy(&p[4], id, 12);
  put16(16, static_cast<uint16_t>(0x7000 | (n - 16)));
  put32(18, 4);
  for (int i = 0; i < 16; i++) p[22 + i] = static_cast<uint8_t>(0xA0 + i);  // CID
  put16(38, static_cast<uint16_t>(0x7000 | (n - 38)));
  put32(40, 2);
  strcpy(reinterpret_cast<char *>(&p[44]), "Onyx");
  p[108] = priority;
  p[111] = seq;
  p[112] = options;
  put16(113, universe);
  put16(115, static_cast<uint16_t>(0x7000 | (n - 115)));
  p[117] = 0x02;
  p[118] = 0xa1;
  put16(119, 0);
  put16(121, 1);
  put16(123, static_cast<uint16_t>(slots.size() + 1));
  p[125] = startCode;
  memcpy(&p[126], slots.data(), slots.size());
  return p;
}

void test_sacn_parse() {
  std::vector<uint8_t> slots(512, 0);
  slots[0] = 255, slots[1] = 10;
  auto pkt = e131(7, 120, 33, slots);
  sacn::DataPacket d;
  TEST_ASSERT_EQUAL(static_cast<int>(sacn::ParseResult::Ok), static_cast<int>(sacn::parse(pkt.data(), pkt.size(), d)));
  TEST_ASSERT_EQUAL(7, d.universe);
  TEST_ASSERT_EQUAL(120, d.priority);
  TEST_ASSERT_EQUAL(33, d.sequence);
  TEST_ASSERT_EQUAL(512, d.slotCount);
  TEST_ASSERT_EQUAL(255, d.data[0]);
  TEST_ASSERT_EQUAL(10, d.data[1]);
  TEST_ASSERT_EQUAL(0, strcmp(d.sourceName, "Onyx"));
  TEST_ASSERT_FALSE(d.preview);
  TEST_ASSERT_FALSE(d.streamTerminated);
}

void test_sacn_flags_and_pap() {
  auto pkt = e131(1, 100, 0, std::vector<uint8_t>(10, 50), 0xDD, 0xC0);
  sacn::DataPacket d;
  TEST_ASSERT_EQUAL(static_cast<int>(sacn::ParseResult::Ok), static_cast<int>(sacn::parse(pkt.data(), pkt.size(), d)));
  TEST_ASSERT_EQUAL_HEX8(0xDD, d.startCode);
  TEST_ASSERT_TRUE(d.preview);
  TEST_ASSERT_TRUE(d.streamTerminated);
  TEST_ASSERT_EQUAL(10, d.slotCount);
}

void test_sacn_rejects() {
  sacn::DataPacket d;
  auto pkt = e131(1, 100, 0, std::vector<uint8_t>(512, 0));
  TEST_ASSERT_EQUAL(static_cast<int>(sacn::ParseResult::TooShort), static_cast<int>(sacn::parse(pkt.data(), 100, d)));
  auto bad = pkt;
  bad[4] = 'X';
  TEST_ASSERT_EQUAL(static_cast<int>(sacn::ParseResult::NotE131), static_cast<int>(sacn::parse(bad.data(), bad.size(), d)));
  auto u0 = e131(0, 100, 0, std::vector<uint8_t>(512, 0));
  TEST_ASSERT_EQUAL(static_cast<int>(sacn::ParseResult::BadUniverse), static_cast<int>(sacn::parse(u0.data(), u0.size(), d)));
  auto shortSlots = pkt;
  shortSlots.resize(300);  // count says 513 but the packet is cut short
  TEST_ASSERT_EQUAL(static_cast<int>(sacn::ParseResult::BadLayer),
                    static_cast<int>(sacn::parse(shortSlots.data(), shortSlots.size(), d)));
}

void test_sacn_sequence() {
  TEST_ASSERT_TRUE(sacn::sequenceAccepted(10, 11));
  TEST_ASSERT_FALSE(sacn::sequenceAccepted(10, 10));
  TEST_ASSERT_FALSE(sacn::sequenceAccepted(10, 0));    // 10 behind
  TEST_ASSERT_TRUE(sacn::sequenceAccepted(10, 246));   // 20 behind: treated as a new stream
  TEST_ASSERT_TRUE(sacn::sequenceAccepted(255, 0));    // wrap
  uint8_t ip[4];
  sacn::multicastAddress(258, ip);
  TEST_ASSERT_EQUAL(239, ip[0]);
  TEST_ASSERT_EQUAL(1, ip[2]);
  TEST_ASSERT_EQUAL(2, ip[3]);
}

void test_artnet_dmx() {
  std::vector<uint8_t> p(18 + 512, 0);
  memcpy(p.data(), "Art-Net", 8);
  p[8] = 0x00, p[9] = 0x50;
  p[11] = 14;
  p[12] = 5;
  p[14] = 0x23, p[15] = 0x01;  // net 1, sub-net 2, universe 3
  p[16] = 0x02, p[17] = 0x00;
  p[18] = 99;
  artnet::DmxPacket d;
  TEST_ASSERT_TRUE(artnet::parseDmx(p.data(), p.size(), d));
  TEST_ASSERT_EQUAL_HEX16(0x0123, d.portAddress);
  TEST_ASSERT_EQUAL(512, d.length);
  TEST_ASSERT_EQUAL(99, d.data[0]);
  TEST_ASSERT_EQUAL(5, d.sequence);
  p[16] = 0x02, p[17] = 0x01;  // 513: too long
  TEST_ASSERT_FALSE(artnet::parseDmx(p.data(), p.size(), d));
  TEST_ASSERT_EQUAL(0, artnet::opcode(p.data(), 5));
}

void test_artnet_poll_reply() {
  artnet::NodeInfo n{};
  const uint8_t ip[4] = {10, 0, 0, 51};
  memcpy(n.ip, ip, 4);
  n.shortName = "aethernode-1";
  n.longName = "AetherNode 0.1.0 InDev";
  n.report = "#0001 [0000] OK";
  n.portAddress = 0x0012;
  n.firmwareVersion = 0x0100;
  uint8_t out[artnet::kPollReplySize];
  TEST_ASSERT_EQUAL(239, artnet::buildPollReply(n, out));
  TEST_ASSERT_EQUAL_HEX16(artnet::kOpPollReply, artnet::opcode(out, sizeof(out)));
  TEST_ASSERT_EQUAL(51, out[13]);
  TEST_ASSERT_EQUAL_HEX8(0x36, out[14]);  // 6454 little-endian
  TEST_ASSERT_EQUAL_HEX8(0x19, out[15]);
  TEST_ASSERT_EQUAL(0, strcmp(reinterpret_cast<char *>(out + 26), "aethernode-1"));
  TEST_ASSERT_EQUAL(1, out[19]);  // sub-net
  TEST_ASSERT_EQUAL(2, out[190]); // SwOut
}

void test_patch_overlap_and_auto_address() {
  Patch p;
  TEST_ASSERT_TRUE(p.autoAddress({1, 2, 3}, 1, 1, Personality::Ch5));
  TEST_ASSERT_EQUAL(11, p[2].address);  // start + (N-1) x 5
  PatchedFixture f;
  f.lightId = 9, f.universe = 1, f.address = 15;  // overlaps light 3 (11-15)
  TEST_ASSERT_FALSE(p.add(f));
  f.address = 16;
  TEST_ASSERT_TRUE(p.add(f));
  f.lightId = 9, f.address = 100;  // light already patched
  TEST_ASSERT_FALSE(p.add(f));
  f.lightId = 10, f.address = 509;  // 509-513 runs off the end
  TEST_ASSERT_FALSE(p.add(f));
  // 102 lights fit one universe
  Patch q;
  std::vector<uint8_t> ids;
  for (int i = 1; i <= 102; i++) ids.push_back(static_cast<uint8_t>(i));
  TEST_ASSERT_TRUE(q.autoAddress(ids, 1, 1, Personality::Ch5));
  TEST_ASSERT_FALSE(q.autoAddress({103}, 1, 511, Personality::Ch5));
}

void test_personalities() {
  Patch p;
  PatchedFixture a;
  a.lightId = 1, a.address = 1, a.personality = Personality::Ch5;
  PatchedFixture b;
  b.lightId = 2, b.address = 10, b.personality = Personality::Ch4;
  PatchedFixture c;
  c.lightId = 3, c.address = 20, c.personality = Personality::Ch1;
  c.fixedColor = FixtureValues{0, 255, 100, 0, 0};
  TEST_ASSERT_TRUE(p.add(a) && p.add(b) && p.add(c));
  uint8_t u[512] = {0};
  u[0] = 200, u[1] = 1, u[2] = 2, u[3] = 3, u[4] = 4;
  u[9] = 5, u[10] = 6, u[11] = 7, u[12] = 8;
  u[19] = 128;
  FixtureValues v;
  TEST_ASSERT_TRUE(p.decode(0, u, 512, v));
  TEST_ASSERT_TRUE(v.dim == 200 && v.r == 1 && v.g == 2 && v.b == 3 && v.w == 4);
  TEST_ASSERT_TRUE(p.decode(1, u, 512, v));
  TEST_ASSERT_TRUE(v.dim == 255 && v.r == 5 && v.g == 6 && v.b == 7 && v.w == 8);
  TEST_ASSERT_TRUE(p.decode(2, u, 512, v));
  TEST_ASSERT_TRUE(v.dim == 128 && v.r == 255 && v.g == 100 && v.b == 0);
  TEST_ASSERT_FALSE(p.decode(2, u, 19, v));  // short universe doesn't reach it
}

void test_curves() {
  TEST_ASSERT_EQUAL(0, applyCurve(DimmerCurve::Square, 0, 0));
  TEST_ASSERT_EQUAL(255, applyCurve(DimmerCurve::Square, 0, 255));
  TEST_ASSERT_EQUAL(64, applyCurve(DimmerCurve::Square, 0, 128));
  TEST_ASSERT_EQUAL(1, applyCurve(DimmerCurve::Square, 0, 1));  // never rounds a non-zero level to off
  TEST_ASSERT_EQUAL(255, applyCurve(DimmerCurve::SCurve, 0, 255));
  TEST_ASSERT_EQUAL(128, applyCurve(DimmerCurve::SCurve, 0, 128));
  TEST_ASSERT_TRUE(applyCurve(DimmerCurve::SCurve, 0, 32) < 32);
  TEST_ASSERT_EQUAL(20, applyCurve(DimmerCurve::Linear, 20, 3));  // minimum level
  TEST_ASSERT_EQUAL(0, applyCurve(DimmerCurve::Linear, 20, 0));   // but 0 is still off
}

struct NullOut : OutputDriver {
  bool begin() override { return true; }
  void setFixture(uint16_t, const FixtureValues &) override {}
  void tick() override {}
  DriverStatus status() const override { return DriverStatus(); }
};

// T-07: the read loop, off the board. A datagram longer than the buffer is dropped and the next
// one still arrives; 16 a pass, the rest on the next; an ArtPoll is answered to the sender.
void test_udp_poll() {
  FakeClock clock;
  NullOut drv;
  NodeCore node(drv, clock);
  NodeConfig cfg;
  cfg.universe = 1;
  addLight(cfg, 1);
  node.applyConfig(cfg);
  FakeUdp u;
  uint8_t buf[700], reply[artnet::kPollReplySize];
  std::vector<uint8_t> s(512, 0);
  s[0] = 255;
  u.push(std::vector<uint8_t>(900, 0x41));
  u.push(e131(1, 100, 1, s));
  TEST_ASSERT_EQUAL(2, node.pollUdp(u, sacn::kPort, buf, sizeof(buf), reply, sizeof(reply)));
  TEST_ASSERT_EQUAL_UINT32(1, node.stats().tooBig);
  TEST_ASSERT_EQUAL_UINT32(1, node.stats().sacnPackets);
  TEST_ASSERT_EQUAL_UINT32(0, node.stats().badPackets);
  for (int q = 2; q < 22; q++) u.push(e131(1, 100, static_cast<uint8_t>(q), s));
  TEST_ASSERT_EQUAL(NodeCore::kUdpPerPass, node.pollUdp(u, sacn::kPort, buf, sizeof(buf), reply, sizeof(reply)));
  TEST_ASSERT_EQUAL(4, node.pollUdp(u, sacn::kPort, buf, sizeof(buf), reply, sizeof(reply)));
  TEST_ASSERT_EQUAL(0, node.pollUdp(u, sacn::kPort, buf, sizeof(buf), reply, sizeof(reply)));
  TEST_ASSERT_EQUAL_UINT32(21, node.stats().sacnPackets);
  TEST_ASSERT_EQUAL(0, u.sent.size());
  const uint8_t poll[14] = {'A', 'r', 't', '-', 'N', 'e', 't', 0, 0x00, 0x20, 0, 14, 0, 0};
  const uint8_t ip[4] = {10, 0, 0, 5}, mac[6] = {1, 2, 3, 4, 5, 6};
  node.setNetInfo(ip, mac, true, "aethernode-1");
  u.push(std::vector<uint8_t>(poll, poll + sizeof(poll)), 9);
  TEST_ASSERT_EQUAL(1, node.pollUdp(u, artnet::kPort, buf, sizeof(buf), reply, sizeof(reply)));
  TEST_ASSERT_EQUAL(1, u.sent.size());
  TEST_ASSERT_EQUAL(artnet::kPort, u.sent[0].second);
  TEST_ASSERT_EQUAL(artnet::kPollReplySize, u.sent[0].first.size());
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_sacn_parse);
  RUN_TEST(test_sacn_flags_and_pap);
  RUN_TEST(test_sacn_rejects);
  RUN_TEST(test_sacn_sequence);
  RUN_TEST(test_artnet_dmx);
  RUN_TEST(test_artnet_poll_reply);
  RUN_TEST(test_patch_overlap_and_auto_address);
  RUN_TEST(test_personalities);
  RUN_TEST(test_curves);
  RUN_TEST(test_udp_poll);
  return UNITY_END();
}
