// The cryptography Bluetooth Mesh uses (Mesh Profile 3.8), pure C++ (T-08): AES-128, AES-CMAC
// (RFC 4493), AES-CCM (RFC 3610, SP 800-38C), the key functions s1, k1-k4, and PB-ADV's FCS. It
// was mbedTLS calls inside src/sidus_mesh.cpp, checked only by "sidus selftest" run by hand on a
// board; here test_mesh runs the published vectors on every CI run. Only AES encryption is
// needed: CMAC and CCM both use the cipher forwards.
#pragma once

#include <cstddef>
#include <cstdint>

namespace aether {
namespace mesh {

void aes128(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void cmac(const uint8_t key[16], const uint8_t *m, size_t n, uint8_t out[16]);

// CCM. nonce: 7-13 bytes; aad may be null; micLen 4, 6, 8, 10, 12, 14 or 16. in and out may be
// the same buffer. Decrypt checks the MIC (in constant time) and is false if it doesn't match.
bool ccmEncrypt(const uint8_t key[16], const uint8_t *nonce, size_t nonceLen, const uint8_t *aad, size_t aadLen,
                const uint8_t *in, size_t n, uint8_t *out, uint8_t *mic, size_t micLen);
bool ccmDecrypt(const uint8_t key[16], const uint8_t *nonce, size_t nonceLen, const uint8_t *aad, size_t aadLen,
                const uint8_t *in, size_t n, uint8_t *out, const uint8_t *mic, size_t micLen);
// Mesh's: a 13-byte nonce and no additional data
inline bool ccmEnc(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out,
                   uint8_t *mic, size_t micLen) {
  return ccmEncrypt(key, nonce, 13, nullptr, 0, in, n, out, mic, micLen);
}
inline bool ccmDec(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out,
                   const uint8_t *mic, size_t micLen) {
  return ccmDecrypt(key, nonce, 13, nullptr, 0, in, n, out, mic, micLen);
}

void s1(const uint8_t *m, size_t n, uint8_t out[16]);
void s1(const char *m, uint8_t out[16]);
void k1(const uint8_t *N, size_t nl, const uint8_t salt[16], const uint8_t *P, size_t pl, uint8_t out[16]);
void k1(const uint8_t *N, size_t nl, const uint8_t salt[16], const char *P, uint8_t out[16]);
void k2(const uint8_t N[16], const uint8_t *P, size_t pl, uint8_t &nid, uint8_t enc[16], uint8_t priv[16]);
void k3(const uint8_t N[16], uint8_t out[8]);
uint8_t k4(const uint8_t N[16]);

// 3GPP TS 27.010 FCS, as PB-ADV uses it
uint8_t fcs(const uint8_t *p, size_t n);

}  // namespace mesh
}  // namespace aether
