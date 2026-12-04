// FastCon encoder tests: captured real packets (from the BR Mesh app, published in KDragon75/fastcon's
// protocol notes) checked byte for byte, plus decoding our own output layer by layer: whitening,
// framing, CRC, encryption, checksum and the light data. Add our own captures here once we sniff.
#include <unity.h>

#include <cstring>

#include "aether/fastcon_codec.h"

using namespace aether;
using namespace aether::fastcon;

static const uint8_t KEY[4] = {0x12, 0x34, 0x56, 0x78};

void setUp() {}
void tearDown() {}

// Undo encodeSingle: returns the decrypted 16-byte body, and checks the frame and CRC.
static void decode(const uint8_t payload[kPayloadSize], const uint8_t key[4], uint8_t body[kBodySize]) {
  uint8_t rf[kRfSize] = {0};
  memcpy(rf + 0x0f, payload, kPayloadSize);
  // Whitening is a keystream XOR from the start of the RF buffer, and the first 0x0f bytes were
  // zero before whitening; re-whitening restores the plain bytes.
  uint8_t plain[kRfSize] = {0};
  memcpy(plain, rf, kRfSize);
  whiten(plain, kRfSize);
  // Bytes before 0x0f were whitened zeros (not transmitted), so ignore them.
  TEST_ASSERT_EQUAL_HEX8(reverse8(0x71), plain[0x0f]);
  TEST_ASSERT_EQUAL_HEX8(reverse8(0x0f), plain[0x10]);
  TEST_ASSERT_EQUAL_HEX8(reverse8(0x55), plain[0x11]);
  TEST_ASSERT_EQUAL_HEX8(reverse8(0xC3), plain[0x12]);
  TEST_ASSERT_EQUAL_HEX8(reverse8(0xC2), plain[0x13]);
  TEST_ASSERT_EQUAL_HEX8(reverse8(0xC1), plain[0x14]);

  uint8_t enc[kBodySize];
  memcpy(enc, plain + 0x15, kBodySize);
  const uint16_t crc = crc16(kBleAddress, 3, enc, kBodySize);
  TEST_ASSERT_EQUAL_HEX8(crc & 0xff, plain[kRfSize - 2]);
  TEST_ASSERT_EQUAL_HEX8(crc >> 8, plain[kRfSize - 1]);

  for (size_t i = 0; i < 4; i++) body[i] = enc[i] ^ kDefaultEncryptKey[i];
  for (size_t i = 0; i < kInnerSize; i++) body[4 + i] = enc[4 + i] ^ key[i & 3];

  uint8_t sum = 0;
  for (size_t i = 0; i < kBodySize; i++)
    if (i != 3) sum = static_cast<uint8_t>(sum + body[i]);
  TEST_ASSERT_EQUAL_HEX8(sum, body[3]);
}

void test_reverse8() {
  TEST_ASSERT_EQUAL_HEX8(0x80, reverse8(0x01));
  TEST_ASSERT_EQUAL_HEX8(0x8E, reverse8(0x71));
  TEST_ASSERT_EQUAL_HEX16(0x8000, reverse16(0x0001));
}

void test_whiten_is_involution() {
  uint8_t a[40], b[40];
  for (int i = 0; i < 40; i++) a[i] = b[i] = static_cast<uint8_t>(i * 37 + 5);
  whiten(b, 40);
  TEST_ASSERT_FALSE(memcmp(a, b, 40) == 0);
  whiten(b, 40);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(a, b, 40);
}

void test_light_data_forms() {
  uint8_t d[6];
  TEST_ASSERT_EQUAL(1, lightData(LightCommand::off(), d));
  TEST_ASSERT_EQUAL_HEX8(0x00, d[0]);

  TEST_ASSERT_EQUAL(1, lightData(LightCommand::on(100), d));
  TEST_ASSERT_EQUAL_HEX8(0x80 | 100, d[0]);

  TEST_ASSERT_EQUAL(6, lightData(LightCommand::color(127, 0x11, 0x22, 0x33), d));
  const uint8_t expColor[6] = {0xff, 0x33, 0x11, 0x22, 0x00, 0x00};  // blue, red, green
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expColor, d, 6);

  TEST_ASSERT_EQUAL(6, lightData(LightCommand::white(127), d));
  const uint8_t expWhite[6] = {0xff, 0, 0, 0, 0x7f, 0x7f};  // the app's capture
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expWhite, d, 6);

  // brightness is clamped to 1..127, so "on" never goes out as 0
  TEST_ASSERT_EQUAL(1, lightData(LightCommand::on(0), d));
  TEST_ASSERT_EQUAL_HEX8(0x81, d[0]);
}

void test_no_key_no_packet() {
  Encoder e;
  uint8_t out[kPayloadSize];
  TEST_ASSERT_EQUAL(0, e.encodeSingle(1, LightCommand::on(127), out));
}

void test_encode_roundtrip_color() {
  Encoder e;
  e.setMeshKey(KEY);
  e.setSequence(7);
  uint8_t out[kPayloadSize];
  TEST_ASSERT_EQUAL(24, e.encodeSingle(42, LightCommand::color(100, 10, 20, 30), out));

  uint8_t body[kBodySize];
  decode(out, KEY, body);
  TEST_ASSERT_EQUAL_HEX8(0x80 | (5 << 4) | 0, body[0]);  // forward, command type 5, id/256 = 0
  TEST_ASSERT_EQUAL_HEX8(7, body[1]);                    // sequence
  TEST_ASSERT_EQUAL_HEX8(KEY[3], body[2]);               // safe key
  TEST_ASSERT_EQUAL_HEX8(2 | (7 << 4), body[4]);         // single control, 6 bytes + 1
  TEST_ASSERT_EQUAL_HEX8(42, body[5]);                   // light id
  const uint8_t ld[6] = {0x80 | 100, 30, 10, 20, 0, 0};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(ld, body + 6, 6);
  for (size_t i = 12; i < kBodySize; i++) TEST_ASSERT_EQUAL_HEX8(0, body[i]);
}

void test_encode_roundtrip_off() {
  Encoder e;
  e.setMeshKey(KEY);
  uint8_t out[kPayloadSize];
  e.encodeSingle(3, LightCommand::off(), out);
  uint8_t body[kBodySize];
  decode(out, KEY, body);
  TEST_ASSERT_EQUAL_HEX8(2 | (2 << 4), body[4]);
  TEST_ASSERT_EQUAL_HEX8(3, body[5]);
  TEST_ASSERT_EQUAL_HEX8(0x00, body[6]);
}

// The group experiment's encoder: kind 2 is the single command, other kinds and addresses only
// change those two bytes (and the header's subtype)
void test_encode_addressed() {
  Encoder a, b;
  a.setMeshKey(KEY), b.setMeshKey(KEY);
  a.setSequence(9), b.setSequence(9);
  uint8_t pa[kPayloadSize], pb[kPayloadSize];
  a.encodeSingle(5, LightCommand::color(90, 1, 2, 3), pa);
  TEST_ASSERT_EQUAL(24, b.encodeAddressed(2, 5, 0, LightCommand::color(90, 1, 2, 3), pb));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(pa, pb, kPayloadSize);

  b.encodeAddressed(4, 1, 3, LightCommand::on(60), pb);
  uint8_t body[kBodySize];
  decode(pb, KEY, body);
  TEST_ASSERT_EQUAL_HEX8(0x80 | (5 << 4) | 3, body[0]);  // subtype 3
  TEST_ASSERT_EQUAL_HEX8(10, body[1]);                   // the next sequence number
  TEST_ASSERT_EQUAL_HEX8(4 | (2 << 4), body[4]);         // kind 4, 1 byte + 1
  TEST_ASSERT_EQUAL_HEX8(1, body[5]);                    // address (group 1)
  TEST_ASSERT_EQUAL_HEX8(0x80 | 60, body[6]);

  Encoder none;
  TEST_ASSERT_EQUAL(0, none.encodeAddressed(4, 1, 0, LightCommand::off(), pb));  // no key
}

void test_sequence_wraps_to_1() {
  Encoder e;
  e.setMeshKey(KEY);
  e.setSequence(254);
  uint8_t out[kPayloadSize], body[kBodySize];
  e.encodeSingle(1, LightCommand::on(1), out);
  decode(out, KEY, body);
  TEST_ASSERT_EQUAL_HEX8(254, body[1]);
  TEST_ASSERT_EQUAL(1, e.sequence());
}

void test_adv_layout() {
  uint8_t payload[kPayloadSize];
  for (size_t i = 0; i < kPayloadSize; i++) payload[i] = static_cast<uint8_t>(i);
  uint8_t adv[kMaxAdvSize];
  TEST_ASSERT_EQUAL(31, Encoder::buildAdv(payload, kPayloadSize, adv));
  const uint8_t head[7] = {0x02, 0x01, 0x06, 26, 0xff, 0xf0, 0xff};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(head, adv, 7);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(payload, adv + 7, kPayloadSize);
}

static void fromHex(const char *h, uint8_t *out, size_t n) {
  for (size_t i = 0; i < n; i++) {
    unsigned v = 0;
    for (int j = 0; j < 2; j++) {
      const char c = h[i * 2 + j];
      v = (v << 4) | (c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
    }
    out[i] = static_cast<uint8_t>(v);
  }
}

// Captured: the app's scan/wake broadcast, sequence 0x71
void test_captured_wake() {
  Encoder e;
  e.setSequence(0x71);
  uint8_t out[kPayloadSize], exp[kPayloadSize];
  TEST_ASSERT_EQUAL(24, e.encodeWake(out));
  fromHex("6db64368931d0d745c0ec63e5f0f65ca0a67aa63130bd3a4", exp, kPayloadSize);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(exp, out, kPayloadSize);
}

// Captured: the app pairing device e87072889dd4 as light 1, group 1, key "2907", sequence 0x82
void test_captured_provision() {
  Encoder e;
  e.setSequence(0x82);
  const uint8_t dev[6] = {0xe8, 0x70, 0x72, 0x88, 0x9d, 0xd4};
  const uint8_t key[4] = {0x32, 0x39, 0x30, 0x37};
  uint8_t out[kPayloadSize], exp[kPayloadSize];
  TEST_ASSERT_EQUAL(24, e.encodeProvision(dev, 1, 1, key, out));
  fromHex("6db64368931d2d8767832e4e2d87f81e0b66985a233c6ff3", exp, kPayloadSize);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(exp, out, kPayloadSize);
}

// Captured: an unpaired bulb's identity advertisement
void test_parse_identity() {
  uint8_t mfr[18], dev[6];
  fromHex("f0ff4e5b7a99e87072889dd4a1a85e367bc4", mfr, 18);
  TEST_ASSERT_TRUE(parseIdentity(mfr, 18, dev));
  const uint8_t exp[6] = {0xe8, 0x70, 0x72, 0x88, 0x9d, 0xd4};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(exp, dev, 6);
  mfr[17] ^= 1;  // not the default-key tail
  TEST_ASSERT_FALSE(parseIdentity(mfr, 18, dev));
  TEST_ASSERT_FALSE(parseIdentity(mfr, 17, dev));
}

void test_sequence_lock() {
  Encoder e;
  e.setMeshKey(KEY);
  e.setSequence(50);
  e.lockSequence(true);
  uint8_t a[kPayloadSize], b[kPayloadSize];
  e.encodeSingle(1, LightCommand::on(10), a);
  e.encodeSingle(1, LightCommand::on(10), b);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(a, b, kPayloadSize);  // identical packets, as two cluster members would send
  TEST_ASSERT_EQUAL(50, e.sequence());
}

void test_adv_strict_length() {
  uint8_t payload[kPayloadSize] = {0};
  uint8_t adv[kMaxAdvSize];
  Encoder::buildAdv(payload, kPayloadSize, adv, AdvLength::Strict);
  TEST_ASSERT_EQUAL_HEX8(0x1b, adv[3]);  // what the app capture shows
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_reverse8);
  RUN_TEST(test_whiten_is_involution);
  RUN_TEST(test_light_data_forms);
  RUN_TEST(test_no_key_no_packet);
  RUN_TEST(test_encode_roundtrip_color);
  RUN_TEST(test_encode_roundtrip_off);
  RUN_TEST(test_encode_addressed);
  RUN_TEST(test_sequence_wraps_to_1);
  RUN_TEST(test_adv_layout);
  RUN_TEST(test_captured_wake);
  RUN_TEST(test_captured_provision);
  RUN_TEST(test_parse_identity);
  RUN_TEST(test_sequence_lock);
  RUN_TEST(test_adv_strict_length);
  return UNITY_END();
}
