// Minimal read-only SMB2 client. See smb2.h.
#include "smb2.h"
#include "smb_crypto.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

using namespace smbcrypto;

namespace {

// ---- little-endian helpers over a byte vector
void put16(std::vector<uint8_t>& v, size_t off, uint16_t x) { v[off] = x; v[off + 1] = x >> 8; }
void put32(std::vector<uint8_t>& v, size_t off, uint32_t x) { for (int i = 0; i < 4; i++) v[off + i] = x >> (8 * i); }
void put64(std::vector<uint8_t>& v, size_t off, uint64_t x) { for (int i = 0; i < 8; i++) v[off + i] = x >> (8 * i); }
uint16_t get16(const uint8_t* p) { return p[0] | (p[1] << 8); }
uint32_t get32(const uint8_t* p) { return ld32(p); }
uint64_t get64(const uint8_t* p) { uint64_t x = 0; for (int i = 7; i >= 0; i--) x = (x << 8) | p[i]; return x; }

// ---- UTF-8 <-> UTF-16LE (BMP; surrogate pairs for astral planes)
std::vector<uint8_t> utf16le(const std::string& s) {
  std::vector<uint8_t> out;
  size_t i = 0;
  while (i < s.size()) {
    uint32_t cp; uint8_t c = s[i];
    if (c < 0x80) { cp = c; i += 1; }
    else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) { cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F); i += 2; }
    else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) { cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F); i += 3; }
    else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) { cp = ((c & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F); i += 4; }
    else { cp = '?'; i += 1; }
    if (cp >= 0x10000) {
      cp -= 0x10000;
      uint16_t hi = 0xD800 + (cp >> 10), lo = 0xDC00 + (cp & 0x3FF);
      out.push_back(hi); out.push_back(hi >> 8); out.push_back(lo); out.push_back(lo >> 8);
    } else { out.push_back(cp); out.push_back(cp >> 8); }
  }
  return out;
}
std::string utf8(const uint8_t* p, size_t n) {  // n = bytes of UTF-16LE
  std::string out;
  for (size_t i = 0; i + 1 < n; i += 2) {
    uint32_t cp = get16(p + i);
    if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < n) {
      uint32_t lo = get16(p + i + 2);
      if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 2; }
    }
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
  }
  return out;
}
std::string upperAscii(std::string s) { for (auto& c : s) c = toupper((uint8_t)c); return s; }

std::string statusText(uint32_t st) {
  char b[64];
  const char* name = "";
  switch (st) {
    case 0xC000006D: name = " (logon failure: wrong user/password?)"; break;
    case 0xC0000022: name = " (access denied)"; break;
    case 0xC0000034: name = " (name not found)"; break;
    case 0xC000003A: name = " (bad network path: share name?)"; break;
    case 0xC00000CC: name = " (bad network name: share name?)"; break;
    case 0xC0000011: name = " (end of file)"; break;
    case 0xC00000A3: name = " (device not ready)"; break;
    case 0x80000006: name = " (no more files)"; break;
    default: break;
  }
  snprintf(b, sizeof b, "SMB error 0x%08x%s", st, name);
  return b;
}

// ---- SPNEGO / NTLMSSP blobs
void derLen(std::vector<uint8_t>& v, size_t len) {
  if (len < 128) v.push_back((uint8_t)len);
  else if (len < 256) { v.push_back(0x81); v.push_back((uint8_t)len); }
  else { v.push_back(0x82); v.push_back(len >> 8); v.push_back(len); }
}
std::vector<uint8_t> derWrap(uint8_t tag, const std::vector<uint8_t>& inner) {
  std::vector<uint8_t> v; v.push_back(tag); derLen(v, inner.size());
  v.insert(v.end(), inner.begin(), inner.end()); return v;
}
const uint8_t kOidSpnego[] = {0x06, 0x06, 0x2b, 0x06, 0x01, 0x05, 0x05, 0x02};
const uint8_t kOidNtlm[] = {0x06, 0x0a, 0x2b, 0x06, 0x01, 0x04, 0x01, 0x82, 0x37, 0x02, 0x02, 0x0a};

std::vector<uint8_t> spnegoInit(const std::vector<uint8_t>& ntlm) {
  std::vector<uint8_t> mechTypes(kOidNtlm, kOidNtlm + sizeof kOidNtlm);
  std::vector<uint8_t> seq;
  auto a0 = derWrap(0xa0, derWrap(0x30, mechTypes));
  auto a2 = derWrap(0xa2, derWrap(0x04, ntlm));
  seq.insert(seq.end(), a0.begin(), a0.end());
  seq.insert(seq.end(), a2.begin(), a2.end());
  std::vector<uint8_t> inner(kOidSpnego, kOidSpnego + sizeof kOidSpnego);
  auto a0seq = derWrap(0xa0, derWrap(0x30, seq));
  inner.insert(inner.end(), a0seq.begin(), a0seq.end());
  return derWrap(0x60, inner);
}
std::vector<uint8_t> spnegoResp(const std::vector<uint8_t>& ntlm) {
  auto a2 = derWrap(0xa2, derWrap(0x04, ntlm));
  return derWrap(0xa1, derWrap(0x30, a2));
}
// Finds the NTLMSSP blob inside a SPNEGO buffer (or returns the buffer itself).
bool extractNtlm(const uint8_t* p, size_t n, std::vector<uint8_t>& out) {
  for (size_t i = 0; i + 8 <= n; i++) {
    if (!memcmp(p + i, "NTLMSSP\0", 8)) { out.assign(p + i, p + n); return true; }
  }
  return false;
}

constexpr uint32_t kNtlmFlags = 0xE2088297u;  // unicode, sign, ntlm, always-sign, ESS, target-info, version, 128, key-exch

std::vector<uint8_t> ntlmNegotiate() {
  std::vector<uint8_t> v(40, 0);
  memcpy(v.data(), "NTLMSSP\0", 8);
  put32(v, 8, 1); put32(v, 12, kNtlmFlags);
  // version 10.0.19041, revision 15
  v[32] = 10; v[33] = 0; v[34] = 19041 & 0xff; v[35] = 19041 >> 8; v[39] = 15;
  return v;
}

}  // namespace

// ---------------------------------------------------------------- transport
bool Smb2Client::sendMsg(uint16_t cmd, const std::vector<uint8_t>& body, bool sign, std::string& err) {
  std::vector<uint8_t> msg(64 + body.size(), 0);
  memcpy(msg.data(), "\xfe" "SMB", 4);
  put16(msg, 4, 64);                       // structure size
  put16(msg, 6, 0);                        // credit charge (2.x)
  put16(msg, 12, cmd);
  put16(msg, 14, 32);                      // credit request
  put32(msg, 16, sign && sign_ ? 0x8 : 0); // flags: SIGNED
  put64(msg, 24, msgId_++);
  put32(msg, 36, treeId_ == 0xFFFFFFFFu ? 0 : treeId_);
  put64(msg, 40, sessionId_);
  memcpy(msg.data() + 64, body.data(), body.size());
  if (sign && sign_) {
    uint8_t mac[32];
    hmacSha256(sessionKey_, 16, msg.data(), msg.size(), mac);
    memcpy(msg.data() + 48, mac, 16);
  }
  uint8_t nb[4] = {0, (uint8_t)(msg.size() >> 16), (uint8_t)(msg.size() >> 8), (uint8_t)msg.size()};
  if (!h_.writeAll(h_.ctx, nb, 4) || !h_.writeAll(h_.ctx, msg.data(), msg.size())) {
    err = "network write failed"; return false;
  }
  return true;
}

bool Smb2Client::recvMsg(uint32_t& status, std::vector<uint8_t>& body, std::string& err) {
  for (;;) {
    uint8_t nb[4];
    if (!h_.readExact(h_.ctx, nb, 4)) { err = "network read failed (no answer from share)"; return false; }
    uint32_t len = (nb[1] << 16) | (nb[2] << 8) | nb[3];
    if (len < 64 || len > 1024 * 1024) { err = "bad SMB reply size"; return false; }
    std::vector<uint8_t> msg(len);
    if (!h_.readExact(h_.ctx, msg.data(), len)) { err = "network read failed mid-reply"; return false; }
    if (memcmp(msg.data(), "\xfe" "SMB", 4)) { err = "not an SMB2 reply (SMB1 only?)"; return false; }
    status = get32(msg.data() + 8);
    if (sessionId_ == 0) sessionId_ = get64(msg.data() + 40);
    if (status == 0x00000103) continue;    // STATUS_PENDING: real reply follows
    body.assign(msg.begin() + 64, msg.end());
    return true;
  }
}

bool Smb2Client::transact(uint16_t cmd, const std::vector<uint8_t>& body, uint32_t& status,
                          std::vector<uint8_t>& resp, std::string& err, bool sign) {
  if (!sendMsg(cmd, body, sign, err)) return false;
  return recvMsg(status, resp, err);
}

// ---------------------------------------------------------------- connect
bool Smb2Client::connect(const std::string& host, const std::string& share,
                         const std::string& domain, const std::string& user,
                         const std::string& pass, std::string& err) {
  disconnect();
  host_ = host; share_ = share;
  msgId_ = 0; sessionId_ = 0; treeId_ = 0xFFFFFFFFu; sign_ = false;
  if (!h_.connect(h_.ctx, host.c_str(), 445)) { err = "can't reach " + host + ":445"; return false; }
  tcpOpen_ = true;

  // Negotiate SMB 2.1 / 2.0.2 (SMB3 signing/encryption deliberately not offered:
  // 2.1 signing is HMAC-SHA256, which this client implements; Windows and Samba
  // both still accept 2.1 unless the server is set to SMB3-only).
  {
    std::vector<uint8_t> body(36 + 4, 0);
    put16(body, 0, 36); put16(body, 2, 2);          // structure size, dialect count
    put16(body, 4, 1);                              // security mode: signing enabled
    h_.random(h_.ctx, body.data() + 12, 16);        // client GUID
    put16(body, 36, 0x0210); put16(body, 38, 0x0202);
    uint32_t st; std::vector<uint8_t> resp;
    if (!transact(0, body, st, resp, err, false)) return false;
    if (st != 0 || resp.size() < 64) { err = statusText(st); return false; }
    serverSecMode_ = get16(resp.data() + 2);
    dialect_ = get16(resp.data() + 4);
    maxRead_ = std::min<uint32_t>(get32(resp.data() + 32), 65536);
    if (maxRead_ < 8192) maxRead_ = 8192;
  }

  // Session setup, leg 1: NTLMSSP negotiate inside SPNEGO.
  std::vector<uint8_t> type1 = ntlmNegotiate();
  std::vector<uint8_t> challenge;
  {
    auto blob = spnegoInit(type1);
    std::vector<uint8_t> body(24 + blob.size(), 0);
    put16(body, 0, 25); body[3] = 1;                // structure size, security mode
    put16(body, 12, 64 + 24); put16(body, 14, (uint16_t)blob.size());
    memcpy(body.data() + 24, blob.data(), blob.size());
    uint32_t st; std::vector<uint8_t> resp;
    if (!transact(1, body, st, resp, err, false)) return false;
    if (st != 0xC0000016 || resp.size() < 8) { err = statusText(st); return false; }
    uint16_t off = get16(resp.data() + 4), len = get16(resp.data() + 6);
    if (off < 64 || (size_t)(off - 64) + len > resp.size() ||
        !extractNtlm(resp.data() + off - 64, len, challenge)) {
      err = "share didn't send an NTLM challenge"; return false;
    }
  }
  if (challenge.size() < 48 || get32(challenge.data() + 8) != 2) { err = "bad NTLM challenge"; return false; }
  const uint8_t* serverChallenge = challenge.data() + 24;
  uint16_t tiLen = get16(challenge.data() + 40);
  uint32_t tiOff = get32(challenge.data() + 44);
  std::vector<uint8_t> targetInfo;
  if (tiOff + tiLen <= challenge.size()) targetInfo.assign(challenge.begin() + tiOff, challenge.begin() + tiOff + tiLen);
  // If the server sent a timestamp AV pair, echo it; else use our clock.
  uint64_t fileTime = (h_.unixTime(h_.ctx) + 11644473600ULL) * 10000000ULL;
  for (size_t i = 0; i + 4 <= targetInfo.size();) {
    uint16_t id = get16(targetInfo.data() + i), len = get16(targetInfo.data() + i + 2);
    if (id == 0) break;
    if (id == 7 && len == 8 && i + 12 <= targetInfo.size()) fileTime = get64(targetInfo.data() + i + 4);
    if (id == 6 && len >= 4 && i + 8 <= targetInfo.size())  // MsvAvFlags: MIC present
      targetInfo[i + 4] |= 0x02;
    i += 4 + len;
  }

  // NTLMv2 response.
  uint8_t ntHash[16];
  auto pass16 = utf16le(pass);
  md4(pass16.data(), pass16.size(), ntHash);
  auto userDom16 = utf16le(upperAscii(user) + domain);
  uint8_t ntowfv2[16];
  hmacMd5(ntHash, 16, userDom16.data(), userDom16.size(), nullptr, 0, ntowfv2);

  uint8_t clientChallenge[8]; h_.random(h_.ctx, clientChallenge, 8);
  std::vector<uint8_t> blob;
  blob.resize(28 + targetInfo.size(), 0);
  blob[0] = 1; blob[1] = 1;                          // resp type / hi resp type
  put64(blob, 8, fileTime);
  memcpy(blob.data() + 16, clientChallenge, 8);
  memcpy(blob.data() + 28, targetInfo.data(), targetInfo.size());

  uint8_t proof[16];
  hmacMd5(ntowfv2, 16, serverChallenge, 8, blob.data(), blob.size(), proof);
  std::vector<uint8_t> ntResp(proof, proof + 16);
  ntResp.insert(ntResp.end(), blob.begin(), blob.end());
  uint8_t sessionBaseKey[16];
  hmacMd5(ntowfv2, 16, proof, 16, nullptr, 0, sessionBaseKey);
  uint8_t lmProof[16];
  hmacMd5(ntowfv2, 16, serverChallenge, 8, clientChallenge, 8, lmProof);
  std::vector<uint8_t> lmResp(lmProof, lmProof + 16);
  lmResp.insert(lmResp.end(), clientChallenge, clientChallenge + 8);
  h_.random(h_.ctx, sessionKey_, 16);                // exported session key
  uint8_t encKey[16];
  rc4(sessionBaseKey, 16, sessionKey_, encKey, 16);

  // Authenticate message.
  auto dom16 = utf16le(domain), user16 = utf16le(user), ws16 = utf16le("SHELF");
  std::vector<uint8_t> type3(88, 0);
  memcpy(type3.data(), "NTLMSSP\0", 8);
  put32(type3, 8, 3);
  auto field = [&](size_t at, const uint8_t* data, size_t n) {
    put16(type3, at, (uint16_t)n); put16(type3, at + 2, (uint16_t)n);
    put32(type3, at + 4, (uint32_t)type3.size());
    type3.insert(type3.end(), data, data + n);
  };
  field(12, lmResp.data(), lmResp.size());
  field(20, ntResp.data(), ntResp.size());
  field(28, dom16.data(), dom16.size());
  field(36, user16.data(), user16.size());
  field(44, ws16.data(), ws16.size());
  field(52, encKey, 16);
  put32(type3, 60, kNtlmFlags);
  type3[64] = 10; type3[66] = 19041 & 0xff; type3[67] = 19041 >> 8; type3[71] = 15;
  {  // MIC over type1 + type2 + type3 (MIC field zeroed)
    std::vector<uint8_t> micData;
    micData.insert(micData.end(), type1.begin(), type1.end());
    micData.insert(micData.end(), challenge.begin(), challenge.end());
    micData.insert(micData.end(), type3.begin(), type3.end());
    uint8_t mic[16];
    hmacMd5(sessionKey_, 16, micData.data(), micData.size(), nullptr, 0, mic);
    memcpy(type3.data() + 72, mic, 16);
  }

  {
    auto blob2 = spnegoResp(type3);
    std::vector<uint8_t> body(24 + blob2.size(), 0);
    put16(body, 0, 25); body[3] = 1;
    put16(body, 12, 64 + 24); put16(body, 14, (uint16_t)blob2.size());
    memcpy(body.data() + 24, blob2.data(), blob2.size());
    uint32_t st; std::vector<uint8_t> resp;
    if (!transact(1, body, st, resp, err, false)) return false;
    if (st != 0) { err = statusText(st); return false; }
    if (resp.size() >= 4 && (get16(resp.data() + 2) & 1)) {  // session flags: guest
      err = "share logged us in as guest (check user/password)"; return false;
    }
  }
  sign_ = serverSecMode_ != 0;   // sign when the server enables/requires it

  // Tree connect.
  {
    auto path16 = utf16le("\\\\" + host + "\\" + share);
    std::vector<uint8_t> body(8 + path16.size(), 0);
    put16(body, 0, 9);
    put16(body, 4, 64 + 8); put16(body, 6, (uint16_t)path16.size());
    memcpy(body.data() + 8, path16.data(), path16.size());
    // tree id comes back in the header, so do this one by hand
    if (!sendMsg(3, body, true, err)) return false;
    uint8_t nb[4];
    if (!h_.readExact(h_.ctx, nb, 4)) { err = "network read failed"; return false; }
    uint32_t len = (nb[1] << 16) | (nb[2] << 8) | nb[3];
    if (len < 64 || len > 1048576) { err = "bad SMB reply size"; return false; }
    std::vector<uint8_t> msg(len);
    if (!h_.readExact(h_.ctx, msg.data(), len)) { err = "network read failed mid-reply"; return false; }
    uint32_t st = get32(msg.data() + 8);
    if (st != 0) { err = statusText(st); return false; }
    treeId_ = get32(msg.data() + 36);
  }
  return true;
}

void Smb2Client::disconnect() {
  if (tcpOpen_) {
    std::string err; uint32_t st; std::vector<uint8_t> resp;
    if (treeId_ != 0xFFFFFFFFu) {
      std::vector<uint8_t> body(4, 0); put16(body, 0, 4);
      transact(4, body, st, resp, err);              // tree disconnect
      treeId_ = 0xFFFFFFFFu;
    }
    if (sessionId_) {
      std::vector<uint8_t> body(4, 0); put16(body, 0, 4);
      transact(2, body, st, resp, err);              // logoff
      sessionId_ = 0;
    }
    h_.close(h_.ctx);
    tcpOpen_ = false;
  }
}

// ---------------------------------------------------------------- files
static std::string smbPath(const std::string& path) {
  std::string p = path;
  for (auto& c : p) if (c == '/') c = '\\';
  while (!p.empty() && p.front() == '\\') p.erase(p.begin());
  while (!p.empty() && p.back() == '\\') p.pop_back();
  return p;
}

bool Smb2Client::createPath(const std::string& path, bool dir, File& f, std::string& err) {
  auto name16 = utf16le(smbPath(path));
  std::vector<uint8_t> body(std::max<size_t>(57, 56 + name16.size()), 0);  // SS=57: at least 1 buffer byte
  put16(body, 0, 57);
  put32(body, 8, 2);                                 // impersonation level
  put32(body, 24, 0x80000000u);                      // desired access: GENERIC_READ
  put32(body, 32, 7);                                // share access: read/write/delete
  put32(body, 36, 1);                                // disposition: OPEN
  put32(body, 40, dir ? 0x00000001 : 0x00000040);    // DIRECTORY_FILE / NON_DIRECTORY_FILE
  put16(body, 44, 64 + 56); put16(body, 46, (uint16_t)name16.size());
  memcpy(body.data() + 56, name16.data(), name16.size());
  uint32_t st; std::vector<uint8_t> resp;
  if (!transact(5, body, st, resp, err)) return false;
  if (st != 0 || resp.size() < 80) { err = statusText(st); return false; }
  f.size = get64(resp.data() + 48);                  // end of file
  memcpy(f.id, resp.data() + 64, 16);
  f.open = true;
  return true;
}

bool Smb2Client::openFile(const std::string& path, File& f, std::string& err) {
  return createPath(path, false, f, err);
}

void Smb2Client::closeFile(File& f) {
  if (!f.open) return;
  std::vector<uint8_t> body(24, 0);
  put16(body, 0, 24);
  memcpy(body.data() + 8, f.id, 16);
  std::string err; uint32_t st; std::vector<uint8_t> resp;
  transact(6, body, st, resp, err);
  f.open = false;
}

int Smb2Client::readFile(File& f, uint64_t offset, uint8_t* buf, size_t len, std::string& err) {
  if (len > maxRead_) len = maxRead_;
  std::vector<uint8_t> body(49, 0);  // SS=49: 48 fixed + 1 buffer byte (Samba checks)
  put16(body, 0, 49);
  body[2] = 0;                                       // padding
  put32(body, 4, (uint32_t)len);
  put64(body, 8, offset);
  memcpy(body.data() + 16, f.id, 16);
  uint32_t st; std::vector<uint8_t> resp;
  if (!transact(8, body, st, resp, err)) return -1;
  if (st == 0xC0000011) return 0;                    // EOF
  if (st != 0 || resp.size() < 16) { err = statusText(st); return -1; }
  uint8_t dataOff = resp[2];
  uint32_t dataLen = get32(resp.data() + 4);
  if (dataOff < 64 || (size_t)(dataOff - 64) + dataLen > resp.size()) { err = "bad read reply"; return -1; }
  if (dataLen > len) dataLen = len;
  memcpy(buf, resp.data() + dataOff - 64, dataLen);
  return (int)dataLen;
}

bool Smb2Client::list(const std::string& path, std::vector<SmbEntry>& out, std::string& err) {
  File dir;
  if (!createPath(path, true, dir, err)) return false;
  bool first = true;
  for (;;) {
    auto pat16 = utf16le("*");
    std::vector<uint8_t> body(32 + pat16.size(), 0);
    put16(body, 0, 33);
    body[2] = 37;                                    // FileIdBothDirectoryInformation
    body[3] = first ? 1 : 0;                         // RESTART_SCANS first time
    memcpy(body.data() + 8, dir.id, 16);
    put16(body, 24, 64 + 32); put16(body, 26, (uint16_t)pat16.size());
    put32(body, 28, 65536);                          // output buffer length
    memcpy(body.data() + 32, pat16.data(), pat16.size());
    uint32_t st; std::vector<uint8_t> resp;
    if (!transact(14, body, st, resp, err)) { closeFile(dir); return false; }
    first = false;
    if (st == 0x80000006) break;                     // NO_MORE_FILES
    if (st != 0 || resp.size() < 8) { err = statusText(st); closeFile(dir); return false; }
    uint16_t off = get16(resp.data() + 2);
    uint32_t outLen = get32(resp.data() + 4);
    if (off < 64 || (size_t)(off - 64) + outLen > resp.size()) { err = "bad directory reply"; closeFile(dir); return false; }
    const uint8_t* p = resp.data() + off - 64;
    const uint8_t* end = p + outLen;
    while (p + 104 <= end) {
      uint32_t next = get32(p);
      SmbEntry e;
      uint64_t mtime = get64(p + 24);                // last write (FILETIME)
      e.mtimeMs = mtime > 116444736000000000ULL ? (mtime - 116444736000000000ULL) / 10000 : 0;
      e.size = get64(p + 40);
      uint32_t attrs = get32(p + 56);
      uint32_t nameLen = get32(p + 60);
      e.dir = (attrs & 0x10) != 0;
      if (p + 104 + nameLen <= end) e.name = utf8(p + 104, nameLen);
      if (!e.name.empty() && e.name != "." && e.name != "..") out.push_back(e);
      if (!next) break;
      p += next;
    }
  }
  closeFile(dir);
  std::sort(out.begin(), out.end(), [](const SmbEntry& a, const SmbEntry& b) {
    if (a.dir != b.dir) return a.dir > b.dir;
    return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
  });
  return true;
}
