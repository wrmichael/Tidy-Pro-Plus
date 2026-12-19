// Host test for the SMB2 client + crypto vectors.
// Usage: smbtest <host> <share> <domain> <user> <pass> [path]
#include "smb2.h"
#include "smb_crypto.h"
#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <netdb.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

using namespace smbcrypto;
static int sockfd = -1;
static bool hConnect(void*, const char* host, uint16_t port) {
  addrinfo hints{}, *res = nullptr;
  hints.ai_socktype = SOCK_STREAM;
  char ps[8]; snprintf(ps, sizeof ps, "%u", port);
  if (getaddrinfo(host, ps, &hints, &res)) return false;
  sockfd = socket(res->ai_family, SOCK_STREAM, 0);
  bool ok = sockfd >= 0 && ::connect(sockfd, res->ai_addr, res->ai_addrlen) == 0;
  freeaddrinfo(res);
  timeval tv{10, 0}; setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  return ok;
}
static bool hWrite(void*, const uint8_t* d, size_t n) {
  while (n) { ssize_t w = send(sockfd, d, n, 0); if (w <= 0) return false; d += w; n -= w; }
  return true;
}
static bool hRead(void*, uint8_t* d, size_t n) {
  while (n) { ssize_t r = recv(sockfd, d, n, 0); if (r <= 0) return false; d += r; n -= r; }
  return true;
}
static void hClose(void*) { if (sockfd >= 0) close(sockfd); sockfd = -1; }
static void hRandom(void*, uint8_t* out, size_t n) {
  FILE* f = fopen("/dev/urandom", "rb"); fread(out, 1, n, f); fclose(f);
}
static uint64_t hTime(void*) { return time(nullptr); }

static void hex(const uint8_t* p, size_t n, char* out) {
  for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", p[i]);
}
static int cryptoTests() {
  int fails = 0; char buf[129]; uint8_t out[32];
  md4((const uint8_t*)"abc", 3, out); hex(out, 16, buf);
  printf("md4(abc)=%s\n", buf);
  if (strcmp(buf, "a448017aaf21d8525fc10ae87aa6729d")) { printf("MD4 FAIL\n"); fails++; }
  md5((const uint8_t*)"abc", 3, out); hex(out, 16, buf);
  printf("md5(abc)=%s\n", buf);
  if (strcmp(buf, "900150983cd24fb0d6963f7d28e17f72")) { printf("MD5 FAIL\n"); fails++; }
  Sha256 h; h.update((const uint8_t*)"abc", 3); h.finish(out); hex(out, 32, buf);
  printf("sha256(abc)=%s\n", buf);
  if (strcmp(buf, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")) { printf("SHA256 FAIL\n"); fails++; }
  // NT hash of "password" = 8846f7eaee8fb117ad06bdd830b7586c
  const char* pw = "password"; uint8_t pw16[16];
  for (int i = 0; i < 8; i++) { pw16[2*i] = pw[i]; pw16[2*i+1] = 0; }
  md4(pw16, 16, out); hex(out, 16, buf);
  printf("nthash(password)=%s\n", buf);
  if (strcmp(buf, "8846f7eaee8fb117ad06bdd830b7586c")) { printf("MD4 FAIL\n"); fails++; }
  // HMAC-MD5 RFC 2202 case 1
  uint8_t key[16]; memset(key, 0x0b, 16);
  hmacMd5(key, 16, (const uint8_t*)"Hi There", 8, nullptr, 0, out); hex(out, 16, buf);
  if (strcmp(buf, "9294727a3638bb1c13f48ef8158bfc9d")) { printf("HMAC-MD5 FAIL %s\n", buf); fails++; }
  // HMAC-SHA256 RFC 4231 case 1
  uint8_t k2[20]; memset(k2, 0x0b, 20);
  hmacSha256(k2, 20, (const uint8_t*)"Hi There", 8, out); hex(out, 32, buf);
  if (strcmp(buf, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7")) { printf("HMAC-SHA256 FAIL %s\n", buf); fails++; }
  // RC4 test vector Key/Plaintext
  uint8_t rc[16]; rc4((const uint8_t*)"Key", 3, (const uint8_t*)"Plaintext", rc, 9); hex(rc, 9, buf);
  if (strcmp(buf, "bbf316e8d940af0ad3")) { printf("RC4 FAIL %s\n", buf); fails++; }
  printf(fails ? "crypto: %d FAILURES\n" : "crypto: all ok\n", fails);
  return fails;
}

int main(int argc, char** argv) {
  if (cryptoTests()) return 1;
  if (argc < 6) { printf("usage: smbtest host share domain user pass [path]\n"); return 2; }
  SmbHooks hooks{hConnect, hWrite, hRead, hClose, hRandom, hTime, nullptr};
  Smb2Client c(hooks);
  std::string err;
  if (!c.connect(argv[1], argv[2], argv[3], argv[4], argv[5], err)) {
    printf("connect FAILED: %s\n", err.c_str()); return 1;
  }
  printf("connected dialect=0x%04x signing=%d\n", c.dialect(), c.signing());
  std::string path = argc > 6 ? argv[6] : "";
  std::vector<SmbEntry> entries;
  if (!c.list(path, entries, err)) { printf("list FAILED: %s\n", err.c_str()); return 1; }
  for (auto& e : entries) printf("%s %10llu %s\n", e.dir ? "DIR " : "FILE", (unsigned long long)e.size, e.name.c_str());
  // read first file fully, print size + first bytes
  for (auto& e : entries) {
    if (e.dir) continue;
    std::string fp = path.empty() ? e.name : path + "/" + e.name;
    Smb2Client::File f;
    if (!c.openFile(fp, f, err)) { printf("open %s FAILED: %s\n", fp.c_str(), err.c_str()); return 1; }
    uint64_t total = 0; uint8_t buf[32768]; char head[65] = {0};
    for (;;) {
      int n = c.readFile(f, total, buf, sizeof buf, err);
      if (n < 0) { printf("read FAILED: %s\n", err.c_str()); return 1; }
      if (n == 0) break;
      if (total == 0) { int m = n < 32 ? n : 32; hex(buf, m, head); }
      total += n;
    }
    printf("read %s: %llu bytes (header size %llu) head=%s\n", fp.c_str(),
           (unsigned long long)total, (unsigned long long)f.size, head);
    c.closeFile(f);
    break;
  }
  c.disconnect();
  printf("OK\n");
  return 0;
}
