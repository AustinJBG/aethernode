// FastCon encoder tests. There are no captured real packets yet (SPEC asks for them); until then
// these decode our own output and check every layer: whitening, framing, CRC, encryption,
// checksum and the light data. Add captured-packet vectors here once we sniff the BR Mesh app.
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

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_reverse8);
  RUN_TEST(test_whiten_is_involution);
  RUN_TEST(test_light_data_forms);
  RUN_TEST(test_no_key_no_packet);
  RUN_TEST(test_encode_roundtrip_color);
  RUN_TEST(test_encode_roundtrip_off);
  RUN_TEST(test_sequence_wraps_to_1);
  RUN_TEST(test_adv_layout);
  return UNITY_END();
}
