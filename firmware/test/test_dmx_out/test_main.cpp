// DMX output: channel layouts, the output universe, routing, packet builders and the settings.
#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "aether/artnet.h"
#include "aether/config.h"
#include "aether/dmx_out.h"
#include "aether/sacn.h"

using namespace aether;

void setUp() {}
void tearDown() {}

static FixtureValues fv(uint8_t dim, uint8_t r, uint8_t g, uint8_t b, uint8_t w = 0) {
  FixtureValues v;
  v.dim = dim, v.r = r, v.g = g, v.b = b, v.w = w;
  return v;
}

void test_layout_parse() {
  std::vector<DmxChannel> l;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(parseDmxLayout("dim, R,g b ,W,128,fine", l, err), err.c_str());
  TEST_ASSERT_EQUAL(7, l.size());
  TEST_ASSERT_TRUE(l[0].kind == DmxCh::Dim);
  TEST_ASSERT_TRUE(l[1].kind == DmxCh::R);
  TEST_ASSERT_TRUE(l[5].kind == DmxCh::Fixed);
  TEST_ASSERT_EQUAL(128, l[5].value);
  TEST_ASSERT_TRUE(l[6].kind == DmxCh::DimFine);
  TEST_ASSERT_EQUAL_STRING("dim,r,g,b,w,128,fine", dmxLayoutText(l).c_str());
  const char *bad[] = {"", " , ", "dim,256", "dim,x", "0,0", "fine", "-1"};
  for (const char *b : bad) TEST_ASSERT_FALSE_MESSAGE(parseDmxLayout(b, l, err), b);
  std::string many;
  for (int i = 0; i < 33; i++) many += "dim,";
  TEST_ASSERT_FALSE(parseDmxLayout(many, l, err));
}

void test_render() {
  std::vector<DmxChannel> l;
  std::string err;
  uint8_t o[8];
  parseDmxLayout("dim,r,g,b,40", l, err);
  renderDmx(l, fv(128, 255, 10, 0), o);
  TEST_ASSERT_EQUAL(128, o[0]);
  TEST_ASSERT_EQUAL(255, o[1]);  // colours as they are when there's a dim channel
  TEST_ASSERT_EQUAL(10, o[2]);
  TEST_ASSERT_EQUAL(40, o[4]);
  parseDmxLayout("r,g,b,w", l, err);
  renderDmx(l, fv(128, 255, 0, 0, 255), o);
  TEST_ASSERT_EQUAL(128, o[0]);  // no dim channel: scaled by the intensity
  TEST_ASSERT_EQUAL(0, o[1]);
  TEST_ASSERT_EQUAL(128, o[3]);
  renderDmx(l, fv(0, 255, 255, 255, 255), o);
  TEST_ASSERT_EQUAL(0, o[0]);
  parseDmxLayout("dim,fine", l, err);
  renderDmx(l, fv(255, 0, 0, 0), o);
  TEST_ASSERT_EQUAL(255, o[0]);
  TEST_ASSERT_EQUAL(255, o[1]);
}

struct Mesh : OutputDriver {
  std::vector<uint16_t> ids;
  bool begin() override { return true; }
  void setFixture(uint16_t id, const FixtureValues &) override { ids.push_back(id); }
  void tick() override {}
  DriverStatus status() const override { return {}; }
};

void test_universe_and_routing() {
  std::string err;
  DmxOutFixture a, b;
  a.lightId = 200, a.address = 1;
  parseDmxLayout("dim,r,g,b", a.layout, err);
  b.lightId = 201, b.address = 10;
  parseDmxLayout("dim,99", b.layout, err);
  DmxUniverse u;
  u.configure({a, b});
  TEST_ASSERT_TRUE(u.handles(200));
  TEST_ASSERT_FALSE(u.handles(1));
  TEST_ASSERT_EQUAL(99, u.slots()[10]);  // fixed channels are there from the start
  TEST_ASSERT_FALSE(u.due(0));            // but nothing is sent until a light is set

  Mesh mesh;
  RoutingDriver r(mesh, u);
  r.setFixture(1, fv(255, 1, 2, 3));
  r.setFixture(200, fv(200, 1, 2, 3));
  TEST_ASSERT_EQUAL(1, mesh.ids.size());
  TEST_ASSERT_EQUAL(200, u.slots()[0]);
  TEST_ASSERT_EQUAL(3, u.slots()[3]);

  TEST_ASSERT_TRUE(u.due(1000));
  u.sent(1000);
  TEST_ASSERT_FALSE(u.due(1010));  // nothing changed
  r.setFixture(201, fv(50, 0, 0, 0));
  TEST_ASSERT_FALSE(u.due(1010));  // changed, but too soon after the last frame
  TEST_ASSERT_TRUE(u.due(1025));
  u.sent(1025);
  TEST_ASSERT_EQUAL(50, u.slots()[9]);
  TEST_ASSERT_FALSE(u.due(2000));
  TEST_ASSERT_TRUE(u.due(2025));  // keep-alive
  // Reconfigured: kept lights keep their values, dropped ones' channels go to 0
  a.address = 100;
  u.configure({a});
  TEST_ASSERT_EQUAL(200, u.slots()[99]);
  TEST_ASSERT_EQUAL(0, u.slots()[0]);
  TEST_ASSERT_EQUAL(0, u.slots()[10]);
  TEST_ASSERT_FALSE(u.handles(201));
}

void test_sacn_build() {
  uint8_t cid[16];
  for (int i = 0; i < 16; i++) cid[i] = static_cast<uint8_t>(i * 7);
  static uint8_t slots[512];
  for (int i = 0; i < 512; i++) slots[i] = static_cast<uint8_t>(i);
  static uint8_t buf[640];
  const size_t n = sacn::buildData(buf, sizeof(buf), cid, "aethernode-aa34", 120, 7, 42, slots, 512);
  TEST_ASSERT_EQUAL(638, n);
  sacn::DataPacket p;
  TEST_ASSERT_TRUE(sacn::parse(buf, n, p) == sacn::ParseResult::Ok);
  TEST_ASSERT_EQUAL(7, p.universe);
  TEST_ASSERT_EQUAL(120, p.priority);
  TEST_ASSERT_EQUAL(42, p.sequence);
  TEST_ASSERT_EQUAL(512, p.slotCount);
  TEST_ASSERT_EQUAL(0, p.startCode);
  TEST_ASSERT_EQUAL(200, p.data[200]);
  TEST_ASSERT_EQUAL_STRING("aethernode-aa34", p.sourceName);
  TEST_ASSERT_EQUAL_MEMORY(cid, p.cid, 16);
  TEST_ASSERT_FALSE(p.preview);
  // Flags and length (E1.31 table 4-1): 638 - 16 = 622 = 0x26e
  TEST_ASSERT_EQUAL_HEX8(0x72, buf[16]);
  TEST_ASSERT_EQUAL_HEX8(0x6e, buf[17]);
  TEST_ASSERT_EQUAL(0, sacn::buildData(buf, 100, cid, "x", 100, 1, 0, slots, 512));
  TEST_ASSERT_EQUAL(0, sacn::buildData(buf, sizeof(buf), cid, "x", 100, 0, 0, slots, 512));
}

void test_artnet_build() {
  uint8_t slots[5] = {1, 2, 3, 4, 5};
  uint8_t buf[600];
  const size_t n = artnet::buildDmx(buf, sizeof(buf), 9, 0x0123, slots, 5);
  TEST_ASSERT_EQUAL(18 + 6, n);  // rounded up to even
  artnet::DmxPacket p;
  TEST_ASSERT_TRUE(artnet::parseDmx(buf, n, p));
  TEST_ASSERT_EQUAL(0x0123, p.portAddress);
  TEST_ASSERT_EQUAL(9, p.sequence);
  TEST_ASSERT_EQUAL(6, p.length);
  TEST_ASSERT_EQUAL(5, p.data[4]);
  TEST_ASSERT_EQUAL(0, p.data[5]);
}

void test_config() {
  NodeConfig c;
  std::string err;
  c.fixtures.push_back(FixtureConfig{});
  c.fixtures[0].lightId = 1;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(
      R"({"dmxOut":"sacn","dmxUniverse":5,"dmxDest":"10.0.0.9","dmxPriority":150,"fixtures":[
        {"id":1,"address":1},
        {"id":2,"address":6,"type":"dmx","outAddress":10,"layout":"dim,r,g,b","name":"MC Pro"}]})", c, err), err.c_str());
  TEST_ASSERT_EQUAL(2, c.fixtures.size());
  TEST_ASSERT_FALSE(c.fixtures[0].dmx);
  TEST_ASSERT_TRUE(c.fixtures[1].dmx);
  TEST_ASSERT_EQUAL(10, c.fixtures[1].outAddress);
  TEST_ASSERT_EQUAL(4, c.fixtures[1].layout.size());
  TEST_ASSERT_EQUAL(1, dmxFixtures(c).size());
  TEST_ASSERT_EQUAL(1, nextFreeOutAddress(c, 9));
  TEST_ASSERT_EQUAL(14, nextFreeOutAddress(c, 10));
  TEST_ASSERT_EQUAL(3, freeLightId(c));

  NodeConfig back;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(configToJson(c, true), back, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("sacn", back.dmxOut.c_str());
  TEST_ASSERT_EQUAL(5, back.dmxUniverse);
  TEST_ASSERT_EQUAL_STRING("10.0.0.9", back.dmxDest.c_str());
  TEST_ASSERT_EQUAL(150, back.dmxPriority);
  TEST_ASSERT_TRUE(back.fixtures[1].dmx);
  TEST_ASSERT_TRUE(back.fixtures[1].layout == c.fixtures[1].layout);

  const char *bad[] = {
      R"({"dmxOut":"dmx512"})",
      R"({"dmxOut":"sacn","dmxUniverse":1})",  // the input universe: it would loop back
      R"({"dmxDest":"10.0.0"})",
      R"({"dmxDest":"10.0.0.256"})",
      R"({"dmxPriority":0})",
      R"({"fixtures":[{"id":2,"address":1,"type":"dmx","outAddress":510,"layout":"dim,r,g,b"}]})",
      R"({"fixtures":[{"id":2,"address":1,"type":"dmx","outAddress":1,"layout":"dim,r"},{"id":3,"address":6,"type":"dmx","outAddress":2,"layout":"dim"}]})",
      R"({"fixtures":[{"id":2,"address":1,"type":"dmx","layout":"dim,banana"}]})",
      R"({"fixtures":[{"id":2,"address":1,"type":"laser"}]})",
  };
  for (const char *b : bad) {
    NodeConfig t = c;
    TEST_ASSERT_FALSE_MESSAGE(applyConfigJson(b, t, err), b);
    TEST_ASSERT_EQUAL(150, t.dmxPriority);  // unchanged
  }
  uint8_t ip[4];
  TEST_ASSERT_TRUE(parseIpv4("192.168.1.20", ip));
  TEST_ASSERT_EQUAL(20, ip[3]);
  TEST_ASSERT_FALSE(parseIpv4("1.2.3.4.5", ip));
  TEST_ASSERT_FALSE(parseIpv4("1..3.4", ip));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_layout_parse);
  RUN_TEST(test_render);
  RUN_TEST(test_universe_and_routing);
  RUN_TEST(test_sacn_build);
  RUN_TEST(test_artnet_build);
  RUN_TEST(test_config);
  return UNITY_END();
}
