// Body -> ESP32-CAM: hands over the farm Wi-Fi, so the HMI Wi-Fi page is the
// only place where the Wi-Fi is ever set.
//
// The body broadcasts the Wi-Fi name and password every 2 s over ESP-NOW
// (ESP to ESP radio, no router needed). The packet is encrypted with
// AES-128-CTR; the key comes from the Firebase password that both boards
// already share in secrets.h, so other devices nearby cannot read it.
//
// ESP32-CAM -> body: "light on for a photo" / "photo done" (encodeLight),
// encrypted the same way, so only our camera can switch the grow light.
//
// The same file is in firmware/body and firmware/cam: keep them identical.
#pragma once
#include <Arduino.h>
#include <esp_random.h>
#include "mbedtls/aes.h"
#include "mbedtls/sha256.h"

namespace wifishare {

static const uint8_t BROADCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static const uint8_t MAGIC[4] = {'M', 'W', 'F', '1'};

struct __attribute__((packed)) Plain {
  char tag[4];          // "WIFI": a wrong key gives garbage here
  uint8_t ssidLen;
  char ssid[32];
  uint8_t passLen;
  char pass[64];
  uint32_t check;       // FNV-1a of everything above
};

static const size_t PACKET_LEN = 4 + 16 + sizeof(Plain);   // magic, nonce, encrypted body

inline uint32_t fnv(const uint8_t *p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
  return h;
}

inline void crypt(const char *secret, const uint8_t nonce[16], uint8_t *buf, size_t len) {
  uint8_t hash[32], key[16], ctr[16], block[16];
  mbedtls_sha256((const unsigned char *)secret, strlen(secret), hash, 0);
  memcpy(key, hash, 16);
  memcpy(ctr, nonce, 16);
  size_t off = 0;
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  mbedtls_aes_setkey_enc(&aes, key, 128);
  mbedtls_aes_crypt_ctr(&aes, len, &off, ctr, block, buf, buf);
  mbedtls_aes_free(&aes);
}

// Fills out[PACKET_LEN]. False when the name or password is too long.
inline bool encode(const String &ssid, const String &pass, const char *secret, uint8_t *out) {
  if (ssid.isEmpty() || ssid.length() > 32 || pass.length() > 64) return false;
  Plain p;
  memset(&p, 0, sizeof p);
  memcpy(p.tag, "WIFI", 4);
  p.ssidLen = ssid.length();
  memcpy(p.ssid, ssid.c_str(), p.ssidLen);
  p.passLen = pass.length();
  memcpy(p.pass, pass.c_str(), p.passLen);
  p.check = fnv((const uint8_t *)&p, offsetof(Plain, check));
  memcpy(out, MAGIC, 4);
  esp_fill_random(out + 4, 16);
  memcpy(out + 20, &p, sizeof p);
  crypt(secret, out + 4, out + 20, sizeof p);
  return true;
}

// True when data is a valid packet made with the same secret.
inline bool decode(const uint8_t *data, int len, const char *secret, String &ssid, String &pass) {
  if (len != (int)PACKET_LEN || memcmp(data, MAGIC, 4)) return false;
  Plain p;
  memcpy(&p, data + 20, sizeof p);
  crypt(secret, data + 4, (uint8_t *)&p, sizeof p);
  if (memcmp(p.tag, "WIFI", 4) || p.ssidLen == 0 || p.ssidLen > 32 || p.passLen > 64) return false;
  if (p.check != fnv((const uint8_t *)&p, offsetof(Plain, check))) return false;
  char buf[65];
  memcpy(buf, p.ssid, p.ssidLen);
  buf[p.ssidLen] = 0;
  ssid = buf;
  memcpy(buf, p.pass, p.passLen);
  buf[p.passLen] = 0;
  pass = buf;
  return true;
}

// ---- camera -> body: grow light for a photo ----
static const uint8_t LIGHT_MAGIC[4] = {'M', 'L', 'R', '1'};

struct __attribute__((packed)) LightPlain {
  char tag[4];          // "LITE"
  uint8_t on;           // 1 = light on for a photo, 0 = photo done
  uint32_t check;
};

static const size_t LIGHT_LEN = 4 + 16 + sizeof(LightPlain);

inline void encodeLight(bool on, const char *secret, uint8_t *out) {
  LightPlain p;
  memset(&p, 0, sizeof p);
  memcpy(p.tag, "LITE", 4);
  p.on = on ? 1 : 0;
  p.check = fnv((const uint8_t *)&p, offsetof(LightPlain, check));
  memcpy(out, LIGHT_MAGIC, 4);
  esp_fill_random(out + 4, 16);
  memcpy(out + 20, &p, sizeof p);
  crypt(secret, out + 4, out + 20, sizeof p);
}

inline bool decodeLight(const uint8_t *data, int len, const char *secret, bool &on) {
  if (len != (int)LIGHT_LEN || memcmp(data, LIGHT_MAGIC, 4)) return false;
  LightPlain p;
  memcpy(&p, data + 20, sizeof p);
  crypt(secret, data + 4, (uint8_t *)&p, sizeof p);
  if (memcmp(p.tag, "LITE", 4) || p.on > 1) return false;
  if (p.check != fnv((const uint8_t *)&p, offsetof(LightPlain, check))) return false;
  on = p.on == 1;
  return true;
}

}  // namespace wifishare
