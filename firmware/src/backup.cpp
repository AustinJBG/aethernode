#include "backup.h"

#include <esp_random.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>

#include <cstring>

#include "aether/backup_file.h"

namespace aether {

namespace {

// AES-256-GCM, its key from PBKDF2-HMAC-SHA256 (the rules and the file: aether/backup_file.h)
class MbedCipher : public backup::Cipher {
 public:
  void random(uint8_t *out, size_t n) override { esp_fill_random(out, n); }
  bool seal(const std::string &password, const uint8_t salt[16], const uint8_t iv[12], const uint8_t *in, size_t n,
            uint8_t *out, uint8_t tag[16]) override {
    uint8_t key[32];
    if (!deriveKey(password, salt, key)) return false;
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
                    mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, n, iv, 12, nullptr, 0, in, out, 16, tag) == 0;
    mbedtls_gcm_free(&gcm);
    memset(key, 0, sizeof(key));
    return ok;
  }
  bool open(const std::string &password, const uint8_t salt[16], const uint8_t iv[12], const uint8_t *in, size_t n,
            const uint8_t tag[16], uint8_t *out) override {
    uint8_t key[32];
    if (!deriveKey(password, salt, key)) return false;
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
                    mbedtls_gcm_auth_decrypt(&gcm, n, iv, 12, nullptr, 0, tag, 16, in, out) == 0;
    mbedtls_gcm_free(&gcm);
    memset(key, 0, sizeof(key));
    return ok;
  }

 private:
  static bool deriveKey(const std::string &password, const uint8_t salt[16], uint8_t key[32]) {
    mbedtls_md_context_t md;
    mbedtls_md_init(&md);
    const bool ok = mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) == 0 &&
                    mbedtls_pkcs5_pbkdf2_hmac(&md, reinterpret_cast<const unsigned char *>(password.data()), password.size(),
                                              salt, 16, backup::kRounds, 32, key) == 0;
    mbedtls_md_free(&md);
    return ok;
  }
};

MbedCipher g_cipher;

}  // namespace

std::string makeBackup(const NodeConfig &cfg, const Show &show, const std::string &password) {
  return backup::make(cfg, show, password, g_cipher);
}

bool readBackup(const std::string &json, const std::string &password, NodeConfig &cfg, Show &show, std::string &err) {
  return backup::read(json, password, cfg, show, err, g_cipher);
}

}  // namespace aether
