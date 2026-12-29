// The one hash that dex2oat needs, so that no BoringSSL is needed to build it. See sha1.cc.
#pragma once
#include <stddef.h>
#include <stdint.h>
#define SHA_DIGEST_LENGTH 20
struct SHA_CTX { uint32_t h[5]; uint64_t length; uint8_t block[64]; };
int SHA1_Init(SHA_CTX* c);
int SHA1_Update(SHA_CTX* c, const void* data, size_t n);
int SHA1_Final(uint8_t out[SHA_DIGEST_LENGTH], SHA_CTX* c);
