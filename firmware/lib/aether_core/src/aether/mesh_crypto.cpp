#include "mesh_crypto.h"

#include <cstring>

namespace aether {
namespace mesh {

namespace {

constexpr uint8_t rotl8(uint8_t x, int s) { return static_cast<uint8_t>((x << s) | (x >> (8 - s))); }

// The AES S-box, worked out at compile time (FIPS-197 5.1.1: the inverse in GF(2^8), then the
// affine map), so no table is typed in by hand
struct SBox {
  uint8_t s[256];
  constexpr SBox() : s() {
    uint8_t p = 1, q = 1;
    do {
      p = static_cast<uint8_t>(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));  // p * 3
      q = static_cast<uint8_t>(q ^ (q << 1));                            // q / 3
      q = static_cast<uint8_t>(q ^ (q << 2));
      q = static_cast<uint8_t>(q ^ (q << 4));
      if (q & 0x80) q = static_cast<uint8_t>(q ^ 0x09);
      s[p] = static_cast<uint8_t>(q ^ rotl8(q, 1) ^ rotl8(q, 2) ^ rotl8(q, 3) ^ rotl8(q, 4) ^ 0x63);
    } while (p != 1);
    s[0] = 0x63;
  }
};
constexpr SBox kS{};

inline uint8_t xt(uint8_t a) { return static_cast<uint8_t>((a << 1) ^ ((a & 0x80) ? 0x1B : 0)); }

struct Aes {
  uint8_t rk[176];
  explicit Aes(const uint8_t key[16]) {
    memcpy(rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
      uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
      if (i % 16 == 0) {
        const uint8_t u = t[0];
        t[0] = static_cast<uint8_t>(kS.s[t[1]] ^ rcon);
        t[1] = kS.s[t[2]];
        t[2] = kS.s[t[3]];
        t[3] = kS.s[u];
        rcon = xt(rcon);
      }
      for (int j = 0; j < 4; j++) rk[i + j] = static_cast<uint8_t>(rk[i - 16 + j] ^ t[j]);
    }
  }
  ~Aes() {
    volatile uint8_t *p = rk;  // (the round keys are the key)
    for (size_t i = 0; i < sizeof(rk); i++) p[i] = 0;
  }
  void encrypt(const uint8_t in[16], uint8_t out[16]) const {
    uint8_t s[16], t[16];
    for (int i = 0; i < 16; i++) s[i] = static_cast<uint8_t>(in[i] ^ rk[i]);
    for (int r = 1; r <= 10; r++) {
      for (int c = 0; c < 4; c++)  // SubBytes and ShiftRows (row r moves r columns left)
        for (int row = 0; row < 4; row++) t[c * 4 + row] = kS.s[s[((c + row) % 4) * 4 + row]];
      if (r < 10) {
        for (int c = 0; c < 4; c++) {  // MixColumns
          const uint8_t a0 = t[c * 4], a1 = t[c * 4 + 1], a2 = t[c * 4 + 2], a3 = t[c * 4 + 3];
          s[c * 4 + 0] = static_cast<uint8_t>(xt(a0) ^ xt(a1) ^ a1 ^ a2 ^ a3);
          s[c * 4 + 1] = static_cast<uint8_t>(a0 ^ xt(a1) ^ xt(a2) ^ a2 ^ a3);
          s[c * 4 + 2] = static_cast<uint8_t>(a0 ^ a1 ^ xt(a2) ^ xt(a3) ^ a3);
          s[c * 4 + 3] = static_cast<uint8_t>(xt(a0) ^ a0 ^ a1 ^ a2 ^ xt(a3));
        }
      } else {
        memcpy(s, t, 16);
      }
      for (int i = 0; i < 16; i++) s[i] = static_cast<uint8_t>(s[i] ^ rk[r * 16 + i]);
    }
    memcpy(out, s, 16);
  }
};

void shl(const uint8_t in[16], uint8_t out[16]) {
  for (int i = 0; i < 16; i++) out[i] = static_cast<uint8_t>((in[i] << 1) | (i < 15 ? in[i + 1] >> 7 : 0));
  if (in[0] & 0x80) out[15] ^= 0x87;
}

const uint8_t kZero[16] = {0};

// CCM's CBC-MAC over B0, the additional data (with its length) and the message; T is the tag
// before it's encrypted
struct CbcMac {
  const Aes &aes;
  uint8_t x[16] = {0};
  size_t fill = 0;
  explicit CbcMac(const Aes &a) : aes(a) {}
  void byte(uint8_t b) {
    x[fill++] ^= b;
    if (fill == 16) aes.encrypt(x, x), fill = 0;
  }
  void pad() {
    if (fill) aes.encrypt(x, x), fill = 0;
  }
};

bool ccmOk(size_t nonceLen, size_t n, size_t micLen) {
  if (nonceLen < 7 || nonceLen > 13 || micLen < 4 || micLen > 16 || (micLen & 1)) return false;
  const size_t L = 15 - nonceLen;
  return L >= 4 || n < (static_cast<size_t>(1) << (8 * L));
}

void ccmCounter(const Aes &aes, const uint8_t *nonce, size_t nonceLen, uint32_t i, uint8_t out[16]) {
  const size_t L = 15 - nonceLen;
  uint8_t a[16] = {0};
  a[0] = static_cast<uint8_t>(L - 1);
  memcpy(a + 1, nonce, nonceLen);
  for (size_t k = 0; k < L && k < 4; k++) a[15 - k] = static_cast<uint8_t>(i >> (8 * k));
  aes.encrypt(a, out);
}

void ccmTag(const Aes &aes, const uint8_t *nonce, size_t nonceLen, const uint8_t *aad, size_t aadLen, const uint8_t *msg,
            size_t n, size_t micLen, uint8_t tag[16]) {
  const size_t L = 15 - nonceLen;
  CbcMac m(aes);
  m.byte(static_cast<uint8_t>((aadLen ? 0x40 : 0) | (((micLen - 2) / 2) << 3) | (L - 1)));
  for (size_t k = 0; k < nonceLen; k++) m.byte(nonce[k]);
  for (size_t k = L; k-- > 0;) m.byte(k < sizeof(size_t) ? static_cast<uint8_t>(n >> (8 * k)) : 0);
  if (aadLen) {  // (only lengths below 0xFF00: two bytes)
    m.byte(static_cast<uint8_t>(aadLen >> 8));
    m.byte(static_cast<uint8_t>(aadLen));
    for (size_t k = 0; k < aadLen; k++) m.byte(aad[k]);
    m.pad();
  }
  for (size_t k = 0; k < n; k++) m.byte(msg[k]);
  m.pad();
  memcpy(tag, m.x, 16);
}

void ccmCrypt(const Aes &aes, const uint8_t *nonce, size_t nonceLen, const uint8_t *in, size_t n, uint8_t *out) {
  uint8_t s[16];
  for (size_t off = 0; off < n; off += 16) {
    ccmCounter(aes, nonce, nonceLen, static_cast<uint32_t>(off / 16 + 1), s);
    for (size_t k = 0; k < 16 && off + k < n; k++) out[off + k] = static_cast<uint8_t>(in[off + k] ^ s[k]);
  }
}

}  // namespace

void aes128(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) { Aes(key).encrypt(in, out); }

void cmac(const uint8_t key[16], const uint8_t *m, size_t n, uint8_t out[16]) {
  const Aes aes(key);
  uint8_t L[16] = {0}, K1[16], K2[16], X[16] = {0}, last[16];
  aes.encrypt(L, L);
  shl(L, K1);
  shl(K1, K2);
  size_t blocks = (n + 15) / 16;
  const bool complete = blocks && n % 16 == 0;
  if (!blocks) blocks = 1;
  for (size_t b = 0; b + 1 < blocks; b++) {
    for (int i = 0; i < 16; i++) X[i] ^= m[b * 16 + i];
    aes.encrypt(X, X);
  }
  const size_t off = (blocks - 1) * 16;
  if (complete) {
    for (int i = 0; i < 16; i++) last[i] = static_cast<uint8_t>(m[off + i] ^ K1[i]);
  } else {
    const size_t r = n - off;
    memset(last, 0, 16);
    if (r) memcpy(last, m + off, r);
    last[r] = 0x80;
    for (int i = 0; i < 16; i++) last[i] ^= K2[i];
  }
  for (int i = 0; i < 16; i++) X[i] ^= last[i];
  aes.encrypt(X, out);
}

bool ccmEncrypt(const uint8_t key[16], const uint8_t *nonce, size_t nonceLen, const uint8_t *aad, size_t aadLen,
                const uint8_t *in, size_t n, uint8_t *out, uint8_t *mic, size_t micLen) {
  if (!ccmOk(nonceLen, n, micLen) || (aadLen && !aad) || aadLen >= 0xFF00) return false;
  const Aes aes(key);
  uint8_t tag[16], s0[16];
  ccmTag(aes, nonce, nonceLen, aad, aadLen, in, n, micLen, tag);  // (before out overwrites in)
  ccmCrypt(aes, nonce, nonceLen, in, n, out);
  ccmCounter(aes, nonce, nonceLen, 0, s0);
  for (size_t k = 0; k < micLen; k++) mic[k] = static_cast<uint8_t>(tag[k] ^ s0[k]);
  return true;
}

bool ccmDecrypt(const uint8_t key[16], const uint8_t *nonce, size_t nonceLen, const uint8_t *aad, size_t aadLen,
                const uint8_t *in, size_t n, uint8_t *out, const uint8_t *mic, size_t micLen) {
  if (!ccmOk(nonceLen, n, micLen) || (aadLen && !aad) || aadLen >= 0xFF00) return false;
  const Aes aes(key);
  uint8_t tag[16], s0[16];
  ccmCrypt(aes, nonce, nonceLen, in, n, out);
  ccmTag(aes, nonce, nonceLen, aad, aadLen, out, n, micLen, tag);
  ccmCounter(aes, nonce, nonceLen, 0, s0);
  uint8_t diff = 0;
  for (size_t k = 0; k < micLen; k++) diff |= static_cast<uint8_t>(tag[k] ^ s0[k] ^ mic[k]);
  if (diff) {
    memset(out, 0, n);  // nothing from a message that isn't genuine
    return false;
  }
  return true;
}

void s1(const uint8_t *m, size_t n, uint8_t out[16]) { cmac(kZero, m, n, out); }
void s1(const char *m, uint8_t out[16]) { s1(reinterpret_cast<const uint8_t *>(m), strlen(m), out); }

void k1(const uint8_t *N, size_t nl, const uint8_t salt[16], const uint8_t *P, size_t pl, uint8_t out[16]) {
  uint8_t T[16];
  cmac(salt, N, nl, T);
  cmac(T, P, pl, out);
}
void k1(const uint8_t *N, size_t nl, const uint8_t salt[16], const char *P, uint8_t out[16]) {
  k1(N, nl, salt, reinterpret_cast<const uint8_t *>(P), strlen(P), out);
}

void k2(const uint8_t N[16], const uint8_t *P, size_t pl, uint8_t &nid, uint8_t enc[16], uint8_t priv[16]) {
  uint8_t salt[16], T[16], T1[16], buf[16 + 16 + 1];
  if (pl > 16) pl = 16;
  s1("smk2", salt);
  cmac(salt, N, 16, T);
  memcpy(buf, P, pl);
  buf[pl] = 0x01;
  cmac(T, buf, pl + 1, T1);
  memcpy(buf, T1, 16);
  memcpy(buf + 16, P, pl);
  buf[16 + pl] = 0x02;
  cmac(T, buf, 16 + pl + 1, enc);
  memcpy(buf, enc, 16);
  buf[16 + pl] = 0x03;
  cmac(T, buf, 16 + pl + 1, priv);
  nid = T1[15] & 0x7F;
}

void k3(const uint8_t N[16], uint8_t out[8]) {
  uint8_t salt[16], T[16], r[16];
  const uint8_t p[5] = {'i', 'd', '6', '4', 0x01};
  s1("smk3", salt);
  cmac(salt, N, 16, T);
  cmac(T, p, 5, r);
  memcpy(out, r + 8, 8);
}

uint8_t k4(const uint8_t N[16]) {
  uint8_t salt[16], T[16], r[16];
  const uint8_t p[4] = {'i', 'd', '6', 0x01};
  s1("smk4", salt);
  cmac(salt, N, 16, T);
  cmac(T, p, 4, r);
  return r[15] & 0x3F;
}

uint8_t fcs(const uint8_t *p, size_t n) {
  uint8_t crc = 0xFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= p[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? static_cast<uint8_t>((crc >> 1) ^ 0xE0) : static_cast<uint8_t>(crc >> 1);
  }
  return static_cast<uint8_t>(0xFF - crc);
}

}  // namespace mesh
}  // namespace aether
