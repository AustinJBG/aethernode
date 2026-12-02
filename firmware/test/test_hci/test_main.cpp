// HCI events and advertising data off the air (T-09): every length is checked against the
// buffer. Each input sits in a heap buffer of exactly its size, so a read one byte past it stops
// the memory-checked run on CI.
#include <unity.h>

#include <cstring>
#include <memory>
#include <vector>

#include "aether/hci_parse.h"

using namespace aether;

void setUp() {}
void tearDown() {}

// A buffer of exactly these bytes
struct Exact {
  std::unique_ptr<uint8_t[]> p;
  size_t n;
  explicit Exact(const std::vector<uint8_t> &v) : p(new uint8_t[v.empty() ? 1 : v.size()]), n(v.size()) {
    if (n) memcpy(p.get(), v.data(), n);
  }
};

struct Report {
  std::vector<uint8_t> addr, data;
  int8_t rssi;
};

static std::vector<Report> reportsOf(const std::vector<uint8_t> &bytes) {
  Exact b(bytes);
  std::vector<Report> out;
  hci_parse::reports(b.p.get(), b.n, [&](const uint8_t *a, int8_t rssi, const uint8_t *d, uint8_t len) {
    out.push_back({std::vector<uint8_t>(a, a + 6), std::vector<uint8_t>(d, d + len), rssi});
  });
  return out;
}

// One report: event type, address type, address, data length, data, RSSI
static std::vector<uint8_t> report(const std::vector<uint8_t> &data, int8_t rssi = -50) {
  std::vector<uint8_t> r = {0x03, 0x00, 1, 2, 3, 4, 5, 6, static_cast<uint8_t>(data.size())};
  r.insert(r.end(), data.begin(), data.end());
  r.push_back(static_cast<uint8_t>(rssi));
  return r;
}

static void test_command_complete_and_status() {
  Exact cc(std::vector<uint8_t>{0x04, 0x0E, 0x04, 0x01, 0x0C, 0x20, 0x00});  // LE Set Scan Enable, ok
  hci_parse::Parsed e = hci_parse::event(cc.p.get(), cc.n);
  TEST_ASSERT_TRUE(e.kind == hci_parse::Event::CommandComplete);
  TEST_ASSERT_EQUAL_HEX16(0x200C, e.opcode);
  TEST_ASSERT_EQUAL(0, e.status);
  Exact cs(std::vector<uint8_t>{0x04, 0x0F, 0x04, 0x0C, 0x01, 0x06, 0x20});  // Command Status 0x0C for 0x2006
  e = hci_parse::event(cs.p.get(), cs.n);
  TEST_ASSERT_TRUE(e.kind == hci_parse::Event::CommandStatus);
  TEST_ASSERT_EQUAL_HEX16(0x2006, e.opcode);
  TEST_ASSERT_EQUAL(0x0C, e.status);
}

// Truncated: a parameter length past the end, too short for its event, or not an event at all
static void test_truncated_events_are_other() {
  const std::vector<std::vector<uint8_t>> bad = {
      {},
      {0x04},
      {0x04, 0x0E},
      {0x04, 0x0E, 0x04, 0x01, 0x0C, 0x20},  // says 4, has 3
      {0x04, 0x0E, 0x03, 0x01, 0x0C, 0x20},  // Command Complete needs 4
      {0x04, 0x0F, 0x02, 0x00, 0x01},
      {0x04, 0x3E, 0x00},                    // LE Meta with no subevent
      {0x04, 0x3E, 0x05, 0x02, 0x01},        // says 5, has 2
      {0x02, 0x0E, 0x04, 0x01, 0x0C, 0x20, 0x00},  // ACL data, not an event
      {0x04, 0x3E, 0x02, 0x01, 0x00},        // another LE subevent
  };
  for (const std::vector<uint8_t> &v : bad) {
    Exact b(v);
    TEST_ASSERT_TRUE(hci_parse::event(b.p.get(), b.n).kind == hci_parse::Event::Other);
  }
  TEST_ASSERT_TRUE(hci_parse::event(nullptr, 7).kind == hci_parse::Event::Other);
}

static void test_reports_in_an_le_meta_event() {
  std::vector<uint8_t> params = {2};  // two reports
  const std::vector<uint8_t> a = report({0x02, 0x01, 0x06}, -40), b = report({0x05, 0xFF, 0xF0, 0xFF, 0x01, 0x02}, -70);
  params.insert(params.end(), a.begin(), a.end());
  params.insert(params.end(), b.begin(), b.end());
  std::vector<uint8_t> h4 = {0x04, 0x3E, static_cast<uint8_t>(params.size() + 1), 0x02};
  h4.insert(h4.end(), params.begin(), params.end());
  Exact e(h4);
  const hci_parse::Parsed p = hci_parse::event(e.p.get(), e.n);
  TEST_ASSERT_TRUE(p.kind == hci_parse::Event::AdvReports);
  TEST_ASSERT_EQUAL(params.size(), p.reportsLen);
  std::vector<Report> got;
  hci_parse::reports(p.reports, p.reportsLen, [&](const uint8_t *ad, int8_t rssi, const uint8_t *d, uint8_t len) {
    got.push_back({std::vector<uint8_t>(ad, ad + 6), std::vector<uint8_t>(d, d + len), rssi});
  });
  TEST_ASSERT_EQUAL(2, got.size());
  TEST_ASSERT_EQUAL(-40, got[0].rssi);
  TEST_ASSERT_EQUAL(3, got[0].data.size());
  TEST_ASSERT_EQUAL(1, got[0].addr[0]);
  TEST_ASSERT_EQUAL(-70, got[1].rssi);
  TEST_ASSERT_EQUAL(6, got[1].data.size());
}

// num_reports larger than the data, a data length that runs past the end, an RSSI missing
static void test_reports_that_overrun_are_dropped() {
  std::vector<uint8_t> v = {5};  // says five
  const std::vector<uint8_t> a = report({1, 2, 3});
  v.insert(v.end(), a.begin(), a.end());
  TEST_ASSERT_EQUAL(1, reportsOf(v).size());  // the one that is there

  std::vector<uint8_t> w = {1, 0x03, 0x00, 1, 2, 3, 4, 5, 6, 31, 0xAA, 0xBB};  // 31 bytes of data said, 2 there
  TEST_ASSERT_EQUAL(0, reportsOf(w).size());

  std::vector<uint8_t> x = report({1, 2, 3});
  x.pop_back();  // no RSSI
  x.insert(x.begin(), 1);
  TEST_ASSERT_EQUAL(0, reportsOf(x).size());

  std::vector<uint8_t> y = {1, 0x03, 0x00, 1, 2, 3};  // cut in the address
  TEST_ASSERT_EQUAL(0, reportsOf(y).size());
  TEST_ASSERT_EQUAL(0, reportsOf({}).size());
  TEST_ASSERT_EQUAL(0, reportsOf({0}).size());

  // a good one, then one that overruns: the first still counts
  std::vector<uint8_t> z = {2};
  z.insert(z.end(), a.begin(), a.end());
  const std::vector<uint8_t> tail = {0x03, 0x00, 1, 2, 3, 4, 5, 6, 200, 1};
  z.insert(z.end(), tail.begin(), tail.end());
  TEST_ASSERT_EQUAL(1, reportsOf(z).size());
}

struct Ad {
  uint8_t type;
  std::vector<uint8_t> value;
};

static std::vector<Ad> adsOf(const std::vector<uint8_t> &bytes) {
  Exact b(bytes);
  std::vector<Ad> out;
  hci_parse::ads(b.p.get(), b.n, [&](uint8_t t, const uint8_t *v, uint8_t n) {
    out.push_back({t, std::vector<uint8_t>(v, v + n)});
    return true;
  });
  return out;
}

static void test_ad_structures() {
  const std::vector<Ad> a = adsOf({0x02, 0x01, 0x06, 0x03, 0x16, 0x27, 0x18});
  TEST_ASSERT_EQUAL(2, a.size());
  TEST_ASSERT_EQUAL_HEX8(0x01, a[0].type);
  TEST_ASSERT_EQUAL(1, a[0].value.size());
  TEST_ASSERT_EQUAL_HEX8(0x16, a[1].type);
  TEST_ASSERT_EQUAL(2, a[1].value.size());
  // a zero length stops the walk; so does one that runs past the end
  TEST_ASSERT_EQUAL(1, adsOf({0x02, 0x01, 0x06, 0x00, 0x03, 0x16, 0x27, 0x18}).size());
  TEST_ASSERT_EQUAL(1, adsOf({0x02, 0x01, 0x06, 0x09, 0xFF, 0xF0}).size());
  TEST_ASSERT_EQUAL(0, adsOf({0x1F}).size());
  TEST_ASSERT_EQUAL(0, adsOf({}).size());
  // length 1: a type and nothing else
  const std::vector<Ad> t = adsOf({0x01, 0x2A});
  TEST_ASSERT_EQUAL(1, t.size());
  TEST_ASSERT_EQUAL(0, t[0].value.size());
}

// The longest advertisement: one AD of 31 bytes, manufacturer data of 30
static void test_31_byte_manufacturer_data() {
  std::vector<uint8_t> v = {30, 0xFF, 0xF0, 0xFF};
  for (int i = 0; i < 27; i++) v.push_back(static_cast<uint8_t>(i));
  TEST_ASSERT_EQUAL(31, v.size());
  Exact b(v);
  const uint8_t *m = nullptr;
  uint8_t n = 0;
  TEST_ASSERT_TRUE(hci_parse::findAd(b.p.get(), b.n, 0xFF, m, n));
  TEST_ASSERT_EQUAL(29, n);
  TEST_ASSERT_EQUAL_HEX8(0xF0, m[0]);
  TEST_ASSERT_EQUAL(26, m[28]);
  // one byte short of what it says: not found
  v.pop_back();
  Exact c(v);
  TEST_ASSERT_FALSE(hci_parse::findAd(c.p.get(), c.n, 0xFF, m, n));
  // found after another AD, and not when another type comes first and then the walk breaks
  Exact d(std::vector<uint8_t>{0x02, 0x01, 0x06, 0x03, 0xFF, 0xF0, 0xFF});
  TEST_ASSERT_TRUE(hci_parse::findAd(d.p.get(), d.n, 0xFF, m, n));
  TEST_ASSERT_EQUAL(2, n);
  Exact e(std::vector<uint8_t>{0x02, 0x01, 0x06, 0x00, 0x03, 0xFF, 0xF0, 0xFF});
  TEST_ASSERT_FALSE(hci_parse::findAd(e.p.get(), e.n, 0xFF, m, n));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_command_complete_and_status);
  RUN_TEST(test_truncated_events_are_other);
  RUN_TEST(test_reports_in_an_le_meta_event);
  RUN_TEST(test_reports_that_overrun_are_dropped);
  RUN_TEST(test_ad_structures);
  RUN_TEST(test_31_byte_manufacturer_data);
  return UNITY_END();
}
