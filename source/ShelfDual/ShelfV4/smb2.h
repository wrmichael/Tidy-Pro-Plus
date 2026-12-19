// Minimal read-only SMB2 client (dialects 2.0.2 / 2.1, NTLMv2, SMB2 signing).
// Portable: no Arduino / OS headers. The caller supplies TCP + randomness via hooks.
// Written for The Shelf (Tidy-Pro-Plus new version): browse a Windows share and
// stream files out of it. Read-only by design: no write/create/delete commands.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string>
#include <vector>

struct SmbHooks {
  // TCP to host:445. Return false on failure. readExact must fill n bytes or fail.
  bool (*connect)(void* ctx, const char* host, uint16_t port);
  bool (*writeAll)(void* ctx, const uint8_t* data, size_t n);
  bool (*readExact)(void* ctx, uint8_t* data, size_t n);
  void (*close)(void* ctx);
  void (*random)(void* ctx, uint8_t* out, size_t n);
  uint64_t (*unixTime)(void* ctx);   // seconds since epoch (for NTLMv2 timestamp)
  void* ctx = nullptr;
};

struct SmbEntry {
  std::string name;       // UTF-8
  bool dir = false;
  uint64_t size = 0;
  uint64_t mtimeMs = 0;   // unix ms, 0 if unknown
};

class Smb2Client {
 public:
  explicit Smb2Client(const SmbHooks& hooks) : h_(hooks) {}
  ~Smb2Client() { disconnect(); }

  // host: IP or hostname. share: share name only ("Music"). domain may be ""
  // (local account) or a workgroup/domain. user/pass: Windows credentials.
  bool connect(const std::string& host, const std::string& share,
               const std::string& domain, const std::string& user,
               const std::string& pass, std::string& err);
  void disconnect();
  bool connected() const { return treeId_ != 0xFFFFFFFFu; }

  // path: share-relative, '/' or '\\' separated, "" = share root.
  bool list(const std::string& path, std::vector<SmbEntry>& out, std::string& err);

  struct File {
    uint8_t id[16] = {0};
    uint64_t size = 0;
    bool open = false;
  };
  bool openFile(const std::string& path, File& f, std::string& err);
  // Reads up to len bytes at offset. Returns bytes read, 0 at EOF, -1 on error.
  int readFile(File& f, uint64_t offset, uint8_t* buf, size_t len, std::string& err);
  void closeFile(File& f);

  uint16_t dialect() const { return dialect_; }
  bool signing() const { return sign_; }

 private:
  SmbHooks h_;
  bool tcpOpen_ = false;
  uint64_t msgId_ = 0;
  uint64_t sessionId_ = 0;
  uint32_t treeId_ = 0xFFFFFFFFu;
  uint16_t dialect_ = 0;
  uint16_t serverSecMode_ = 0;
  bool sign_ = false;
  uint8_t sessionKey_[16] = {0};
  uint32_t maxRead_ = 65536;
  std::string host_, share_;

  bool sendMsg(uint16_t cmd, const std::vector<uint8_t>& body, bool sign, std::string& err);
  // Receives one response; fills status + body (after 64-byte header).
  bool recvMsg(uint32_t& status, std::vector<uint8_t>& body, std::string& err);
  bool transact(uint16_t cmd, const std::vector<uint8_t>& body, uint32_t& status,
                std::vector<uint8_t>& resp, std::string& err, bool sign = true);
  bool createPath(const std::string& path, bool dir, File& f, std::string& err);
};
