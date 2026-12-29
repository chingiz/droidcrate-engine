// SHA-1 (RFC 3174). dex2oat uses it to give the files it writes a build id, not for security.
#include <openssl/sha.h>
#include <string.h>

static uint32_t rol(uint32_t x, int n) { return x << n | x >> (32 - n); }

static void add(SHA_CTX* c) {
  uint32_t w[80], h[5];
  for (int i = 0; i < 16; i++) {
    const uint8_t* b = c->block + i * 4;
    w[i] = uint32_t{b[0]} << 24 | uint32_t{b[1]} << 16 | uint32_t{b[2]} << 8 | b[3];
  }
  for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  memcpy(h, c->h, sizeof h);
  for (int i = 0; i < 80; i++) {
    uint32_t f = i < 20 ? ((h[1] & h[2]) | (~h[1] & h[3])) + 0x5a827999
        : i < 40 ? (h[1] ^ h[2] ^ h[3]) + 0x6ed9eba1
        : i < 60 ? ((h[1] & h[2]) | (h[1] & h[3]) | (h[2] & h[3])) + 0x8f1bbcdc
        : (h[1] ^ h[2] ^ h[3]) + 0xca62c1d6;
    uint32_t next = rol(h[0], 5) + f + h[4] + w[i];
    h[4] = h[3]; h[3] = h[2]; h[2] = rol(h[1], 30); h[1] = h[0]; h[0] = next;
  }
  for (int i = 0; i < 5; i++) c->h[i] += h[i];
}

int SHA1_Init(SHA_CTX* c) {
  *c = {{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0}, 0, {}};
  return 1;
}
int SHA1_Update(SHA_CTX* c, const void* data, size_t n) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  while (n != 0) {
    size_t at = c->length % 64, k = 64 - at < n ? 64 - at : n;
    memcpy(c->block + at, p, k);
    c->length += k; p += k; n -= k;
    if (c->length % 64 == 0) add(c);
  }
  return 1;
}
int SHA1_Final(uint8_t out[SHA_DIGEST_LENGTH], SHA_CTX* c) {
  uint64_t bits = c->length * 8;
  uint8_t end[72] = {0x80}, size[8];
  for (int i = 0; i < 8; i++) size[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
  SHA1_Update(c, end, 1 + (119 - c->length % 64) % 64);
  SHA1_Update(c, size, 8);
  for (int i = 0; i < 20; i++) out[i] = static_cast<uint8_t>(c->h[i / 4] >> (24 - 8 * (i % 4)));
  return 1;
}
