// Small self-contained crypto for the SMB2 client: MD4, MD5, SHA-256, HMAC, RC4.
// (NTLMv2 needs MD4/MD5; SMB2 signing needs HMAC-SHA256. Implemented here so the
// client is identical on the ESP32-P4 and in the host test harness.)
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace smbcrypto {

static inline uint32_t rol32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
static inline uint32_t ror32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static inline uint32_t ld32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline void st32(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

// ---------------------------------------------------------------- MD4
static void md4Block(uint32_t s[4], const uint8_t* p) {
  uint32_t x[16]; for (int i = 0; i < 16; i++) x[i] = ld32(p + 4 * i);
  uint32_t a = s[0], b = s[1], c = s[2], d = s[3];
  auto F = [](uint32_t x, uint32_t y, uint32_t z) { return (x & y) | (~x & z); };
  auto G = [](uint32_t x, uint32_t y, uint32_t z) { return (x & y) | (x & z) | (y & z); };
  auto H = [](uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; };
  #define MD4OP(f, a, b, c, d, k, sh, add) a = rol32(a + f(b, c, d) + x[k] + (add), sh)
  MD4OP(F,a,b,c,d,0,3,0); MD4OP(F,d,a,b,c,1,7,0); MD4OP(F,c,d,a,b,2,11,0); MD4OP(F,b,c,d,a,3,19,0);
  MD4OP(F,a,b,c,d,4,3,0); MD4OP(F,d,a,b,c,5,7,0); MD4OP(F,c,d,a,b,6,11,0); MD4OP(F,b,c,d,a,7,19,0);
  MD4OP(F,a,b,c,d,8,3,0); MD4OP(F,d,a,b,c,9,7,0); MD4OP(F,c,d,a,b,10,11,0); MD4OP(F,b,c,d,a,11,19,0);
  MD4OP(F,a,b,c,d,12,3,0); MD4OP(F,d,a,b,c,13,7,0); MD4OP(F,c,d,a,b,14,11,0); MD4OP(F,b,c,d,a,15,19,0);
  MD4OP(G,a,b,c,d,0,3,0x5a827999); MD4OP(G,d,a,b,c,4,5,0x5a827999); MD4OP(G,c,d,a,b,8,9,0x5a827999); MD4OP(G,b,c,d,a,12,13,0x5a827999);
  MD4OP(G,a,b,c,d,1,3,0x5a827999); MD4OP(G,d,a,b,c,5,5,0x5a827999); MD4OP(G,c,d,a,b,9,9,0x5a827999); MD4OP(G,b,c,d,a,13,13,0x5a827999);
  MD4OP(G,a,b,c,d,2,3,0x5a827999); MD4OP(G,d,a,b,c,6,5,0x5a827999); MD4OP(G,c,d,a,b,10,9,0x5a827999); MD4OP(G,b,c,d,a,14,13,0x5a827999);
  MD4OP(G,a,b,c,d,3,3,0x5a827999); MD4OP(G,d,a,b,c,7,5,0x5a827999); MD4OP(G,c,d,a,b,11,9,0x5a827999); MD4OP(G,b,c,d,a,15,13,0x5a827999);
  MD4OP(H,a,b,c,d,0,3,0x6ed9eba1); MD4OP(H,d,a,b,c,8,9,0x6ed9eba1); MD4OP(H,c,d,a,b,4,11,0x6ed9eba1); MD4OP(H,b,c,d,a,12,15,0x6ed9eba1);
  MD4OP(H,a,b,c,d,2,3,0x6ed9eba1); MD4OP(H,d,a,b,c,10,9,0x6ed9eba1); MD4OP(H,c,d,a,b,6,11,0x6ed9eba1); MD4OP(H,b,c,d,a,14,15,0x6ed9eba1);
  MD4OP(H,a,b,c,d,1,3,0x6ed9eba1); MD4OP(H,d,a,b,c,9,9,0x6ed9eba1); MD4OP(H,c,d,a,b,5,11,0x6ed9eba1); MD4OP(H,b,c,d,a,13,15,0x6ed9eba1);
  MD4OP(H,a,b,c,d,3,3,0x6ed9eba1); MD4OP(H,d,a,b,c,11,9,0x6ed9eba1); MD4OP(H,c,d,a,b,7,11,0x6ed9eba1); MD4OP(H,b,c,d,a,15,15,0x6ed9eba1);
  #undef MD4OP
  s[0] += a; s[1] += b; s[2] += c; s[3] += d;
}
static void md4(const uint8_t* data, size_t len, uint8_t out[16]) {
  uint32_t s[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
  uint8_t tail[128]; size_t full = len / 64 * 64;
  for (size_t i = 0; i < full; i += 64) md4Block(s, data + i);
  size_t rem = len - full; memcpy(tail, data + full, rem);
  tail[rem++] = 0x80; size_t total = rem <= 56 ? 64 : 128;
  memset(tail + rem, 0, total - rem);
  uint64_t bits = (uint64_t)len * 8; memcpy(tail + total - 8, &bits, 8);
  md4Block(s, tail); if (total == 128) md4Block(s, tail + 64);
  for (int i = 0; i < 4; i++) st32(out + 4 * i, s[i]);
}

// ---------------------------------------------------------------- MD5
static void md5Block(uint32_t s[4], const uint8_t* p) {
  static const uint32_t K[64] = {
    0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
    0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
    0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
    0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
    0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
    0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
    0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
    0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
  static const int S[64] = {7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
                            5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
                            4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
                            6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
  uint32_t x[16]; for (int i = 0; i < 16; i++) x[i] = ld32(p + 4 * i);
  uint32_t a = s[0], b = s[1], c = s[2], d = s[3];
  for (int i = 0; i < 64; i++) {
    uint32_t f; int g;
    if (i < 16)      { f = (b & c) | (~b & d);          g = i; }
    else if (i < 32) { f = (d & b) | (~d & c);          g = (5 * i + 1) % 16; }
    else if (i < 48) { f = b ^ c ^ d;                   g = (3 * i + 5) % 16; }
    else             { f = c ^ (b | ~d);                g = (7 * i) % 16; }
    f += a + K[i] + x[g]; a = d; d = c; c = b; b += rol32(f, S[i]);
  }
  s[0] += a; s[1] += b; s[2] += c; s[3] += d;
}
struct Md5 {
  uint32_t s[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
  uint8_t buf[64]; size_t buflen = 0; uint64_t total = 0;
  void update(const uint8_t* data, size_t len) {
    total += len;
    while (len) {
      size_t take = 64 - buflen; if (take > len) take = len;
      memcpy(buf + buflen, data, take); buflen += take; data += take; len -= take;
      if (buflen == 64) { md5Block(s, buf); buflen = 0; }
    }
  }
  void finish(uint8_t out[16]) {
    uint64_t bits = total * 8;
    uint8_t pad = 0x80; update(&pad, 1); total -= 1;
    uint8_t zero = 0; while (buflen != 56) { update(&zero, 1); total -= 1; }
    uint8_t lb[8]; memcpy(lb, &bits, 8);
    // feed length without touching total accounting
    for (int i = 0; i < 8; i++) { buf[buflen++] = lb[i]; if (buflen == 64) { md5Block(s, buf); buflen = 0; } }
    for (int i = 0; i < 4; i++) st32(out + 4 * i, s[i]);
  }
};
static void md5(const uint8_t* data, size_t len, uint8_t out[16]) { Md5 m; m.update(data, len); m.finish(out); }
static void hmacMd5(const uint8_t* key, size_t keylen, const uint8_t* d1, size_t n1,
                    const uint8_t* d2, size_t n2, uint8_t out[16]) {
  uint8_t k[64] = {0};
  if (keylen > 64) md5(key, keylen, k); else memcpy(k, key, keylen);
  uint8_t pad[64]; Md5 m;
  for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
  m.update(pad, 64); if (n1) m.update(d1, n1); if (n2) m.update(d2, n2);
  uint8_t inner[16]; m.finish(inner);
  for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
  Md5 m2; m2.update(pad, 64); m2.update(inner, 16); m2.finish(out);
}

// ---------------------------------------------------------------- SHA-256
struct Sha256 {
  uint32_t s[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
  uint8_t buf[64]; size_t buflen = 0; uint64_t total = 0;
  void block(const uint8_t* p) {
    static const uint32_t K[64] = {
      0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
      0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
      0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
      0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
      0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
      0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
      0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
      0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (p[4*i] << 24) | (p[4*i+1] << 16) | (p[4*i+2] << 8) | p[4*i+3];
    for (int i = 16; i < 64; i++) {
      uint32_t s0 = ror32(w[i-15], 7) ^ ror32(w[i-15], 18) ^ (w[i-15] >> 3);
      uint32_t s1 = ror32(w[i-2], 17) ^ ror32(w[i-2], 19) ^ (w[i-2] >> 10);
      w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=s[0],b=s[1],c=s[2],d=s[3],e=s[4],f=s[5],g=s[6],h=s[7];
    for (int i = 0; i < 64; i++) {
      uint32_t S1 = ror32(e,6) ^ ror32(e,11) ^ ror32(e,25);
      uint32_t ch = (e & f) ^ (~e & g);
      uint32_t t1 = h + S1 + ch + K[i] + w[i];
      uint32_t S0 = ror32(a,2) ^ ror32(a,13) ^ ror32(a,22);
      uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t t2 = S0 + mj;
      h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    s[0]+=a; s[1]+=b; s[2]+=c; s[3]+=d; s[4]+=e; s[5]+=f; s[6]+=g; s[7]+=h;
  }
  void update(const uint8_t* data, size_t len) {
    total += len;
    while (len) {
      size_t take = 64 - buflen; if (take > len) take = len;
      memcpy(buf + buflen, data, take); buflen += take; data += take; len -= take;
      if (buflen == 64) { block(buf); buflen = 0; }
    }
  }
  void finish(uint8_t out[32]) {
    uint64_t bits = total * 8;
    uint8_t pad = 0x80; update(&pad, 1);
    uint8_t zero = 0; while (buflen != 56) update(&zero, 1);
    for (int i = 7; i >= 0; i--) { buf[buflen++] = (bits >> (8 * i)) & 0xff; if (buflen == 64) { block(buf); buflen = 0; } }
    for (int i = 0; i < 8; i++) { out[4*i] = s[i] >> 24; out[4*i+1] = s[i] >> 16; out[4*i+2] = s[i] >> 8; out[4*i+3] = s[i]; }
  }
};
static void hmacSha256(const uint8_t* key, size_t keylen, const uint8_t* data, size_t len, uint8_t out[32]) {
  uint8_t k[64] = {0};
  if (keylen > 64) { Sha256 h; h.update(key, keylen); h.finish(k); } else memcpy(k, key, keylen);
  uint8_t pad[64]; Sha256 h;
  for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
  h.update(pad, 64); h.update(data, len);
  uint8_t inner[32]; h.finish(inner);
  for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
  Sha256 h2; h2.update(pad, 64); h2.update(inner, 32); h2.finish(out);
}

// ---------------------------------------------------------------- RC4
static void rc4(const uint8_t* key, size_t keylen, const uint8_t* in, uint8_t* out, size_t len) {
  uint8_t s[256]; for (int i = 0; i < 256; i++) s[i] = i;
  int j = 0;
  for (int i = 0; i < 256; i++) { j = (j + s[i] + key[i % keylen]) & 0xff; uint8_t t = s[i]; s[i] = s[j]; s[j] = t; }
  int a = 0; j = 0;
  for (size_t n = 0; n < len; n++) {
    a = (a + 1) & 0xff; j = (j + s[a]) & 0xff;
    uint8_t t = s[a]; s[a] = s[j]; s[j] = t;
    out[n] = in[n] ^ s[(s[a] + s[j]) & 0xff];
  }
}

}  // namespace smbcrypto
