// FastCon packet encoder.
//
// Adapted from dennispg/esphome-fastcon (components/fastcon/protocol.cpp, utils.cpp and
// fastcon_controller.cpp), MIT licence, Copyright (c) 2025 Dennis George. Changes: fixed-size
// buffers instead of std::vector, no ESPHome dependencies, single-light commands only.
// Wake, provision and identity-advertisement formats are our own implementation of protocol facts
// documented in KDragon75/fastcon's notes (no code copied; that repo has no licence).
#include "fastcon_codec.h"

#include <cstring>

namespace aether {
namespace fastcon {

uint8_t reverse8(uint8_t d) {
  uint8_t result = 0;
  for (int i = 0; i < 8; i++) result |= ((d >> i) & 1) << (7 - i);
  return result;
}

uint16_t reverse16(uint16_t d) {
  uint16_t result = 0;
  for (int i = 0; i < 16; i++) result |= ((d >> i) & 1) << (15 - i);
  return result;
}

static void crcStep(uint16_t &crc, uint8_t byte) {
  crc ^= static_cast<uint16_t>(byte) << 8;
  for (int j = 0; j < 4; j++) {
    uint16_t tmp = crc << 1;
    if (crc & 0x8000) tmp ^= 0x1021;
    crc = tmp << 1;
    if (tmp & 0x8000) crc ^= 0x1021;
  }
}

uint16_t crc16(const uint8_t *addr, size_t addrLen, const uint8_t *data, size_t dataLen) {
  uint16_t crc = 0xffff;
  for (size_t i = addrLen; i > 0; i--) crcStep(crc, addr[i - 1]);  // address in reverse
  for (size_t i = 0; i < dataLen; i++) crcStep(crc, reverse8(data[i]));
  return static_cast<uint16_t>(~reverse16(crc));
}

void whiten(uint8_t *buf, size_t len, uint8_t seed) {
  const uint32_t val = seed;
  uint32_t f0 = 1;
  uint32_t f4 = (val >> 5) & 1;
  uint32_t f8 = (val >> 4) & 1;
  uint32_t fc = (val >> 3) & 1;
  uint32_t f10 = (val >> 2) & 1;
  uint32_t f14 = (val >> 1) & 1;
  uint32_t f18 = val & 1;

  for (size_t i = 0; i < len; i++) {
    const uint32_t varC = fc, var14 = f14, var18 = f18, var10 = f10;
    const uint32_t var8 = var14 ^ f8;
    const uint32_t var4 = var10 ^ f4;
    const uint32_t v = var18 ^ varC;
    const uint32_t var0 = v ^ f0;

    const uint8_t c = buf[i];
    buf[i] = static_cast<uint8_t>(((c & 0x80) ^ ((var8 ^ var18) << 7)) + ((c & 0x40) ^ (var0 << 6)) +
                                  ((c & 0x20) ^ (var4 << 5)) + ((c & 0x10) ^ (var8 << 4)) +
                                  ((c & 0x08) ^ (v << 3)) + ((c & 0x04) ^ (var10 << 2)) +
                                  ((c & 0x02) ^ (var14 << 1)) + ((c & 0x01) ^ (var18 << 0)));

    f8 = var4;
    fc = var8;
    f10 = var8 ^ varC;
    f14 = var0 ^ var10;
    f18 = var4 ^ var14;
    f0 = var8 ^ var18;
    f4 = var0;
  }
}

size_t lightData(const LightCommand &cmd, uint8_t out[6]) {
  if (cmd.kind == LightCommand::Kind::Off) {
    out[0] = 0x00;
    return 1;
  }
  const uint8_t onBri = static_cast<uint8_t>(0x80 | LightCommand::clampBri(cmd.brightness));
  out[0] = onBri;
  if (cmd.kind == LightCommand::Kind::On) return 1;

  memset(out + 1, 0, 5);
  if (cmd.kind == LightCommand::Kind::Color) {
    out[1] = cmd.b;  // byte order is blue, red, green
    out[2] = cmd.r;
    out[3] = cmd.g;
    out[4] = cmd.warm;  // 0 unless white is mixed in
    out[5] = cmd.cold;
  } else {  // White
    out[4] = cmd.warm;
    out[5] = cmd.cold;
  }
  return 6;
}

void Encoder::setMeshKey(const uint8_t key[4]) {
  memcpy(key_, key, 4);
  hasKey_ = true;
}

uint8_t Encoder::nextSequence() {
  if (seqLocked_) return sequence_;
  const uint8_t s = sequence_++;
  if (sequence_ >= 255) sequence_ = 1;
  return s;
}

size_t Encoder::encodeSingle(uint8_t lightId, const LightCommand &cmd, uint8_t out[kPayloadSize]) {
  return encodeAddressed(2, lightId, 0, cmd, out);
}

size_t Encoder::encodeAddressed(uint8_t kind, uint8_t addr, uint8_t subtype, const LightCommand &cmd,
                                uint8_t out[kPayloadSize]) {
  if (!hasKey_) return 0;
  uint8_t ld[6];
  const size_t ldLen = lightData(cmd, ld);

  uint8_t inner[kInnerSize] = {0};
  inner[0] = static_cast<uint8_t>((kind & 0x0f) | ((ldLen + 1) << 4));
  inner[1] = addr;
  memcpy(inner + 2, ld, ldLen);
  encodeCommand(5, subtype, true, nextSequence(), key_[3], key_, inner, out);
  return kPayloadSize;
}

size_t Encoder::encodeWake(uint8_t out[kPayloadSize]) {
  const uint8_t zeros[kInnerSize] = {0};
  // Type 0, no key: data XORed with the default key, safe key 0xff (matches the app's capture)
  encodeCommand(0, 0, false, nextSequence(), 0xff, kDefaultEncryptKey, zeros, out);
  return kPayloadSize;
}

size_t Encoder::encodeProvision(const uint8_t deviceId[6], uint8_t lightId, uint8_t groupId, const uint8_t newKey[4],
                                uint8_t out[kPayloadSize]) {
  uint8_t data[kInnerSize];
  memcpy(data, deviceId, 6);
  data[6] = lightId;
  data[7] = groupId;
  memcpy(data + 8, newKey, 4);
  // Type 2, encrypted with the default key (the bulb doesn't know the mesh key yet)
  encodeCommand(2, 0, false, nextSequence(), kDefaultEncryptKey[3], kDefaultEncryptKey, data, out);
  return kPayloadSize;
}

void encodeCommand(uint8_t n, uint8_t subtype, bool forward, uint8_t sequence, uint8_t safeKey,
                   const uint8_t dataKey[4], const uint8_t data[kInnerSize], uint8_t out[kPayloadSize]) {
  uint8_t body[kBodySize] = {0};
  body[0] = static_cast<uint8_t>((subtype & 0x0f) | ((n & 0x07) << 4) | (forward ? 0x80 : 0));
  body[1] = sequence;
  body[2] = safeKey;
  memcpy(body + 4, data, kInnerSize);

  uint8_t checksum = 0;
  for (size_t i = 0; i < kBodySize; i++)
    if (i != 3) checksum = static_cast<uint8_t>(checksum + body[i]);
  body[3] = checksum;

  for (size_t i = 0; i < 4; i++) body[i] ^= kDefaultEncryptKey[i & 3];
  for (size_t i = 0; i < kInnerSize; i++) body[4 + i] ^= dataKey[i & 3];

  // RF framing
  uint8_t rf[kRfSize] = {0};
  rf[0x0f] = 0x71;
  rf[0x10] = 0x0f;
  rf[0x11] = 0x55;
  for (size_t i = 0; i < kAddrSize; i++) rf[kRfPrefix + kAddrSize - i - 1] = kBleAddress[i];
  memcpy(rf + kRfPrefix + kAddrSize, body, kBodySize);
  for (size_t i = 0x0f; i < 0x0f + kAddrSize + 3; i++) rf[i] = reverse8(rf[i]);

  const uint16_t crc = crc16(kBleAddress, kAddrSize, body, kBodySize);
  rf[kRfSize - 2] = crc & 0xff;
  rf[kRfSize - 1] = (crc >> 8) & 0xff;

  whiten(rf, kRfSize, 0x25);
  memcpy(out, rf + 0x0f, kPayloadSize);
}

bool parseIdentity(const uint8_t *mfrData, size_t len, uint8_t deviceId[6]) {
  // Manufacturer data of an unpaired bulb: F0 FF, then 16 bytes ending in the default key
  if (len != 18 || mfrData[0] != (kManufacturerId & 0xff) || mfrData[1] != (kManufacturerId >> 8)) return false;
  const uint8_t *p = mfrData + 2;
  if (memcmp(p + 12, kDefaultEncryptKey, 4) != 0) return false;
  memcpy(deviceId, p + 4, 6);
  return true;
}

size_t Encoder::buildAdv(const uint8_t *payload, size_t payloadLen, uint8_t adv[kMaxAdvSize], AdvLength mode) {
  if (3 + 4 + payloadLen > kMaxAdvSize) return 0;
  size_t n = 0;
  adv[n++] = 2;     // length
  adv[n++] = 0x01;  // AD type: flags
  adv[n++] = 0x06;  // BR/EDR not supported | general discoverable
  // esphome-fastcon (confirmed working on BR Mesh) declares payloadLen + 2, one short of the strict
  // AD length (type + company ID + payload = payloadLen + 3) that a capture of the app shows (0x1B).
  // Default is esphome's until both are tried on the bulbs; see docs/protocol-notes.md.
  adv[n++] = static_cast<uint8_t>(payloadLen + (mode == AdvLength::Strict ? 3 : 2));
  adv[n++] = 0xff;  // AD type: manufacturer specific
  adv[n++] = kManufacturerId & 0xff;
  adv[n++] = (kManufacturerId >> 8) & 0xff;
  memcpy(adv + n, payload, payloadLen);
  return n + payloadLen;
}

}  // namespace fastcon
}  // namespace aether
