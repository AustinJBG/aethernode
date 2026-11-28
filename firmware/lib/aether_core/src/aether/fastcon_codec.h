// FastCon (BR Mesh) packet encoder. Pure C++, no ESP32 calls.
//
// The packet layout, CRC, whitening and encryption are adapted from dennispg/esphome-fastcon
// (MIT, Copyright (c) 2025 Dennis George). See THIRD_PARTY.md.
#pragma once

#include <cstddef>
#include <cstdint>

#include "light_command.h"

namespace aether {
namespace fastcon {

// Sizes for a single-light command
constexpr size_t kInnerSize = 12;              // single-control payload
constexpr size_t kBodySize = kInnerSize + 4;   // + header, sequence, safe key, checksum
constexpr size_t kAddrSize = 3;
constexpr size_t kRfPrefix = 0x12;             // offset of the address in the RF buffer
constexpr size_t kRfSize = kRfPrefix + kAddrSize + kBodySize + 2;  // + CRC
constexpr size_t kPayloadSize = kRfSize - 0x0f;  // what goes in the manufacturer data (24)
constexpr size_t kMaxAdvSize = 31;
constexpr uint16_t kManufacturerId = 0xfff0;

constexpr uint8_t kDefaultEncryptKey[4] = {0x5e, 0x36, 0x7b, 0xc4};
constexpr uint8_t kBleAddress[3] = {0xC1, 0xC2, 0xC3};

// Low-level helpers (exposed for tests)
uint8_t reverse8(uint8_t d);
uint16_t reverse16(uint16_t d);
uint16_t crc16(const uint8_t *addr, size_t addrLen, const uint8_t *data, size_t dataLen);
// XORs the BLE whitening sequence (seed 0x25) over buf. Applying it twice restores buf.
void whiten(uint8_t *buf, size_t len, uint8_t seed = 0x25);

// The 1- or 6-byte light data: [on|brightness] or [on|brightness, blue, red, green, warm, cold].
// Returns the length written to out (out must hold 6 bytes).
size_t lightData(const LightCommand &cmd, uint8_t out[6]);

class Encoder {
 public:
  void setMeshKey(const uint8_t key[4]);
  bool hasMeshKey() const { return hasKey_; }

  // Encodes a single-light command into the 24-byte manufacturer payload. Returns its length
  // (kPayloadSize), or 0 if there's no mesh key. Each call uses the next sequence number.
  size_t encodeSingle(uint8_t lightId, const LightCommand &cmd, uint8_t out[kPayloadSize]);

  // Wraps a payload into raw advertising data: flags + manufacturer-specific data (0xfff0).
  // Returns the advertising data length (31 for a single-light command), or 0 if it won't fit.
  static size_t buildAdv(const uint8_t *payload, size_t payloadLen, uint8_t adv[kMaxAdvSize]);

  uint8_t sequence() const { return sequence_; }
  void setSequence(uint8_t s) { sequence_ = s; }

 private:
  size_t generateCommand(uint8_t n, uint32_t lightId, const uint8_t *data, size_t dataLen, bool forward,
                         uint8_t out[kPayloadSize]);

  uint8_t key_[4] = {0, 0, 0, 0};
  bool hasKey_ = false;
  uint8_t sequence_ = 0;
};

}  // namespace fastcon
}  // namespace aether
