// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the cloud link's TLS client (src/cloudtls_engine.c) with the P-256 code the dongle runs
// (p256_verify.c) on the whole BearSSL of the ESP8266 core: the pinned key, a signature a server made, and connections
// over sockets to `openssl s_server` on this machine with keys made for the run.
#include <arpa/inet.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include "cloudtls_engine.h"
#include "p256_verify.h"

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) {
  checks++;
  if (!ok) {
    fails++;
    printf("FAIL: %s\n", what);
  }
}

// ------------------------------------------------------------------ the server's messages of 2026-12-30
// The public key the cloud server presented, and of one handshake with it: both randoms, the ECDH parameters of its
// ServerKeyExchange and the signature over the three (ecdsa_secp256r1_sha256). All of it is sent in the clear.
static const char SERVER_KEY[] =
    "3059301306072a8648ce3d020106082a8648ce3d03010703420004a8362371673a960e0c5c30b99ddf7e849f8c5d3dae"
    "efa22d7430c0fccb73fb5db76d55d8e7ed22a3cb4d2e5947b8ca90564f6aa93e6956f4cc6a6cdf42ab7969";
static const char CLIENT_RANDOM[] =
    "dc7e954fa06a6a4b9a69124d748f1aff55e949449d8195a2b6ebe38e999de74d";
static const char SERVER_RANDOM[] =
    "a5f6c0a077209d83775e581d30188c29dab2fa152059a02e444f574e47524401";
static const char ECDH_PARAMS[] =
    "03001741042e2b2cdd78e84d2f3ba99ee9f3c54b7cc51e69249e3eeec66b89e2dfa1e2ac43eaa0f92965a8c32d8a5c4f"
    "8fd89d34561d33a065a9e375155b65b88a7975153c";
static const char SIGNATURE[] =
    "3045022026ad229e4091520215827b7c950e12682d86d03bbdbb6aafac541aae8cc4ded6022100f15f2567e238a66630"
    "ab73af0f0950e58b7df575b8ff8c9d5d9b3203911005f9";

static std::vector<uint8_t> bytes(const char *hex) {
  std::vector<uint8_t> out;
  for (size_t i = 0; hex[i] && hex[i + 1]; i += 2)
    out.push_back(static_cast<uint8_t>(std::stoul(std::string(hex + i, 2), nullptr, 16)));
  return out;
}

// ------------------------------------------------------------------ the transport: a socket
struct Wire {
  int fd = -1;
  bool closed = false;      // the other side has closed and everything was read
  bool writeFails = false;  // as a connection that takes no more
  bool hooked = false;      // bytes are shown only after the yield hook ran, as the ESP8266's network stack delivers
  bool armed = false;
  int yields = 0, writes = 0, fails = 0;
  size_t in = 0, out = 0;
  size_t cap = 0;  // where not 0, a write takes at most this many bytes, as a full send buffer does
};
static Wire &wireOf(void *ctx) { return *static_cast<Wire *>(ctx); }

static int readable(Wire &w) {
  int n = 0;
  if (w.fd < 0 || ioctl(w.fd, FIONREAD, &n)) return 0;
  return n;
}
static int tRead(void *ctx, unsigned char *buf, size_t len) {
  Wire &w = wireOf(ctx);
  const ssize_t n = recv(w.fd, buf, len, 0);
  if (n <= 0) return -1;
  w.in += n;
  return static_cast<int>(n);
}
static size_t tWrite(void *ctx, const unsigned char *buf, size_t len) {
  Wire &w = wireOf(ctx);
  if (w.writeFails || w.closed) return 0;
  if (w.cap && len > w.cap) len = w.cap;
  const ssize_t n = send(w.fd, buf, len, 0);
  if (n <= 0) return 0;
  w.writes++;
  w.out += n;
  return static_cast<size_t>(n);
}
static int tAvailable(void *ctx) {
  Wire &w = wireOf(ctx);
  if (w.hooked) {
    if (!w.armed) return 0;
    w.armed = false;
  }
  return readable(w);
}
static int tConnected(void *ctx) {
  Wire &w = wireOf(ctx);
  if (w.fd < 0 || w.closed) return 0;
  pollfd p = {w.fd, POLLIN, 0};
  char c;
  if (poll(&p, 1, 0) == 1 && readable(w) == 0 && recv(w.fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) <= 0) w.closed = true;
  return !w.closed;
}
static void tYield(void *ctx) {
  Wire &w = wireOf(ctx);
  w.yields++;
  w.armed = true;
  usleep(200);
}
static uint32_t now() {
  timeval t;
  gettimeofday(&t, nullptr);
  return static_cast<uint32_t>(t.tv_sec * 1000ULL + t.tv_usec / 1000);
}
static uint32_t tMillis(void *) { return now(); }
static void tFail(void *ctx) {  // as the ESP8266's abort(): the connection is gone at once
  Wire &w = wireOf(ctx);
  w.fails++;
  w.closed = true;
  if (w.fd >= 0) shutdown(w.fd, SHUT_RDWR);
}
static const msb_cloudtls_io IO = {tRead, tWrite, tAvailable, tConnected, tYield, tMillis, tFail};

// ------------------------------------------------------------------ sockets and the server
static sockaddr_in loopback(int port) {
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(port);
  return a;
}
static int listenAnywhere(int &port) {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a = loopback(0);
  socklen_t len = sizeof(a);
  if (fd < 0 || bind(fd, reinterpret_cast<sockaddr *>(&a), len) || listen(fd, 1) ||
      getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len)) {
    perror("listen");
    exit(2);
  }
  port = ntohs(a.sin_port);
  return fd;
}
static int dial(int port) {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a = loopback(port);
  if (fd >= 0 && !connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof(a))) return fd;
  if (fd >= 0) close(fd);
  return -1;
}

static std::string dir;
static void run(const std::string &command) {
  if (system((command + " 2>>'" + dir + "/openssl.log'").c_str())) {
    printf("FAIL: %s\n", command.c_str());
    exit(2);
  }
}
static std::vector<uint8_t> fileBytes(const std::string &path) {
  std::vector<uint8_t> out;
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) return out;
  int c;
  while ((c = fgetc(f)) != EOF) out.push_back(static_cast<uint8_t>(c));
  fclose(f);
  return out;
}
// A P-256 key and a self-signed certificate in dir; returns the public key's DER.
static std::vector<uint8_t> makeKey(const std::string &name) {
  const std::string key = dir + "/" + name + ".key", cert = dir + "/" + name + ".crt", pub = dir + "/" + name + ".der";
  run("openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out '" + key + "'");
  run("openssl req -new -x509 -key '" + key + "' -out '" + cert + "' -days 2 -subj /CN=test");
  run("openssl pkey -in '" + key + "' -pubout -outform DER -out '" + pub + "'");
  return fileBytes(pub);
}

struct Server {
  pid_t pid = -1;
  int port = 0;
  // s_server with the key of name; -rev sends every line back reversed and closes on the line CLOSE.
  Server(const std::string &name, const char *suite) {
    close(listenAnywhere(port));
    const std::string at = "127.0.0.1:" + std::to_string(port), key = dir + "/" + name + ".key",
                      cert = dir + "/" + name + ".crt", log = dir + "/" + name + ".log";
    pid = fork();
    if (!pid) {
      const int null = open("/dev/null", O_RDONLY), out = open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
      dup2(null, 0);
      dup2(out, 1);
      dup2(out, 2);
      execlp("openssl", "openssl", "s_server", "-accept", at.c_str(), "-key", key.c_str(), "-cert", cert.c_str(),
             "-tls1_2", "-cipher", suite, "-rev", "-quiet", static_cast<char *>(nullptr));
      _exit(127);
    }
    for (int i = 0; i < 500; i++) {
      const int fd = dial(port);
      if (fd >= 0) {
        close(fd);
        return;
      }
      usleep(10000);
    }
    printf("FAIL: openssl s_server does not listen\n");
    exit(2);
  }
  ~Server() {
    kill(pid, SIGTERM);
    waitpid(pid, nullptr, 0);
  }
};

// ------------------------------------------------------------------ one connection of the client
struct Link {
  msb_cloudtls tls;
  unsigned char in[512 + 325], out[512 + 85];  // the dongle's sizes
  Wire wire;
  int error = 0;
  bool up = false;
  Link() = default;
  Link(const Link &) = delete;
  ~Link() {
    if (wire.fd >= 0) close(wire.fd);
  }
  br_ssl_engine_context *eng() { return &tls.sc.eng; }
  bool open(int port, const std::vector<uint8_t> &key, br_ssl_session_parameters *session = nullptr,
            uint32_t limit = 15000) {
    msb_cloudtls_pin pin;
    if (!msb_cloudtls_key(&pin, key.data(), key.size())) return false;
    wire.fd = dial(port);
    if (wire.fd < 0) return false;
    if (!msb_cloudtls_start(&tls, &pin, msb_ec_low_stack(), in, sizeof(in), out, sizeof(out), "cloud.example.invalid",
                            session))
      return false;
    up = msb_cloudtls_handshake(eng(), &IO, &wire, limit, &error) == 1;
    memset(&pin, 0, sizeof(pin));  // nothing after the handshake reads it
    return up;
  }
  size_t write(const std::string &s) {
    return msb_cloudtls_write(eng(), &IO, &wire, reinterpret_cast<const unsigned char *>(s.data()), s.size(), 5000);
  }
  // Polls as PubSubClient does: available(), then read().
  std::string read(size_t n) {
    std::string got;
    const uint32_t start = now();
    while (got.size() < n && now() - start < 5000) {
      if (!msb_cloudtls_available(eng(), &IO, &wire)) continue;
      unsigned char buf[64];
      const int r = msb_cloudtls_read(eng(), &IO, &wire, buf, sizeof(buf));
      if (r <= 0) break;
      got.append(reinterpret_cast<char *>(buf), r);
    }
    return got;
  }
  void end() {
    msb_cloudtls_close(eng(), &IO, &wire, 500);
    close(wire.fd);
    wire.fd = -1;
  }
};

static std::string reversed(const std::string &line) {
  return std::string(line.rbegin() + 1, line.rend()) + "\n";  // line ends in '\n'
}

// ------------------------------------------------------------------ 1: the key
static void keys(const std::vector<uint8_t> &der) {
  msb_cloudtls_pin pin = {};
  expect(der.size() == 91 && msb_cloudtls_key(&pin, der.data(), der.size()) &&
             !memcmp(pin.point, der.data() + 26, 65) && pin.point[0] == 4,
         "the 91 byte DER gives its 65 byte point");
  expect(!msb_cloudtls_key(&pin, der.data(), 90), "a shorter key is refused");
  std::vector<uint8_t> bad = der;
  bad.push_back(0);
  expect(!msb_cloudtls_key(&pin, bad.data(), bad.size()), "a longer key is refused");
  bad = der;
  bad[0] ^= 1;
  expect(!msb_cloudtls_key(&pin, bad.data(), bad.size()), "a wrong prefix byte is refused");
  bad = der;
  bad[22] ^= 1;
  expect(!msb_cloudtls_key(&pin, bad.data(), bad.size()), "another curve is refused");
  bad = der;
  bad[26] = 2;
  expect(!msb_cloudtls_key(&pin, bad.data(), bad.size()), "a compressed point is refused");
}

// ------------------------------------------------------------------ 2: the server's signature
static void recorded() {
  msb_cloudtls_pin pin = {};
  const std::vector<uint8_t> der = bytes(SERVER_KEY), sig = bytes(SIGNATURE), client = bytes(CLIENT_RANDOM),
                             server = bytes(SERVER_RANDOM);
  std::vector<uint8_t> params = bytes(ECDH_PARAMS);
  expect(msb_cloudtls_key(&pin, der.data(), der.size()) == 1, "the server's key");
  const auto verify = [&](const unsigned char *point, size_t len) {
    br_sha256_context c;
    unsigned char hash[32];
    br_sha256_init(&c);
    br_sha256_update(&c, client.data(), client.size());
    br_sha256_update(&c, server.data(), server.size());
    br_sha256_update(&c, params.data(), params.size());
    br_sha256_out(&c, hash);
    br_ec_public_key key = {BR_EC_secp256r1, const_cast<unsigned char *>(point), len};
    return br_ecdsa_i15_vrfy_asn1(msb_ec_low_stack(), hash, sizeof(hash), &key, sig.data(), sig.size()) == 1;
  };
  expect(verify(pin.point, sizeof(pin.point)), "the signature of the server's ServerKeyExchange is accepted");
  expect(!verify(pin.point + 1, 64), "the point without its 04, as the core's decoder gives it, does not verify");
  params.back() ^= 1;
  expect(!verify(pin.point, sizeof(pin.point)), "changed parameters are refused");
}

// ------------------------------------------------------------------ 3: connections
static void connections(const std::vector<uint8_t> &key, const std::vector<uint8_t> &other, const char *suite,
                        uint16_t id) {
  Server server("main", suite);
  br_ssl_session_parameters session = {};
  size_t fullIn = 0;
  std::vector<uint8_t> first;
  {
    Link a;
    expect(a.open(server.port, key, &session), "the handshake with the key pinned");
    if (!a.up) {
      printf("  error %d\n", a.error);
      return;
    }
    br_ssl_session_parameters got;
    br_ssl_engine_get_session_parameters(a.eng(), &got);
    expect(got.version == BR_TLS12 && got.cipher_suite == id, "TLS 1.2 and the suite the server offers");
    expect(br_ssl_engine_get_mfln_negotiated(a.eng()) == 1, "512 byte fragments are granted");
    fullIn = a.wire.in;
    expect(msb_cloudtls_connected(a.eng(), &IO, &a.wire) == 1, "connected");
    expect(msb_cloudtls_available(a.eng(), &IO, &a.wire) == 0 && msb_cloudtls_peek(a.eng(), &IO, &a.wire) == -1,
           "nothing to read yet");
    unsigned char c;
    expect(msb_cloudtls_read(a.eng(), &IO, &a.wire, &c, 1) == 0, "read() of a quiet connection is 0");
    std::string line;
    for (int i = 0; i < 1999; i++) line += static_cast<char>('a' + i % 23);
    line += '\n';
    const int writes = a.wire.writes;
    expect(a.write(line) == line.size(), "2000 bytes are written");
    expect(a.wire.writes - writes >= 4, "in four records or more");
    expect(msb_cloudtls_flush(a.eng(), &IO, &a.wire, 5000) == 1, "flush with nothing held");
    expect(a.read(line.size()) == reversed(line), "all of them arrive, in order, and the echo is read whole");
    expect(a.write("abc\n") == 4, "a short write");
    const uint32_t start = now();
    int peeked = -1;
    while (peeked < 0 && now() - start < 5000) peeked = msb_cloudtls_peek(a.eng(), &IO, &a.wire);
    expect(peeked == 'c' && a.read(4) == "cba\n", "peek leaves the byte for read");
    expect(a.write("CLOSE\n") == 6, "the server is asked to close");
    const uint32_t asked = now();
    while (msb_cloudtls_connected(a.eng(), &IO, &a.wire) && now() - asked < 5000) usleep(1000);
    expect(!msb_cloudtls_connected(a.eng(), &IO, &a.wire), "a connection the server closed is seen to be closed");
    expect(msb_cloudtls_read(a.eng(), &IO, &a.wire, &c, 1) == -1, "read() of a closed connection is -1");
    expect(a.write("late\n") == 0, "nothing is written to it");
    br_ssl_engine_get_session_parameters(a.eng(), &session);
    first.assign(session.session_id, session.session_id + session.session_id_len);
    a.end();
    expect(br_ssl_engine_current_state(a.eng()) == BR_SSL_CLOSED, "closed");
  }
  {
    Link b;
    expect(b.open(server.port, key, &session), "a second connection with the kept session");
    br_ssl_session_parameters got;
    br_ssl_engine_get_session_parameters(b.eng(), &got);
    expect(!first.empty() && got.session_id_len == first.size() && !memcmp(got.session_id, first.data(), first.size()),
           "resumes it: the same session id");
    expect(b.wire.in < fullIn / 2, "without the certificate and the key exchange");
    expect(b.write("again\n") == 6 && b.read(6) == "niaga\n", "and carries data");
    b.end();
    expect(br_ssl_engine_current_state(b.eng()) == BR_SSL_CLOSED && !br_ssl_engine_last_error(b.eng()),
           "close ends in order, with the server's close_notify");
  }
  {
    Link c;
    expect(!c.open(server.port, other) && c.error == BR_ERR_BAD_SIGNATURE, "another key pinned: error 27");
  }
  {
    Link e;  // a transport that takes 7 bytes a write: records leave in parts
    e.wire.cap = 7;
    expect(e.open(server.port, key), "the handshake over 7 byte writes");
    std::string line;
    for (int i = 0; i < 1999; i++) line += static_cast<char>('A' + i % 25);
    line += '\n';
    expect(e.up && e.write(line) == line.size() && e.read(line.size()) == reversed(line),
           "2000 bytes written 7 at a time arrive whole");
    if (e.up) e.end();
  }
  {
    Link d;  // the yield hook's transport: nothing is delivered unless it ran
    d.wire.hooked = true;
    expect(d.open(server.port, key, nullptr, 5000), "the handshake yields");
    expect(d.up && d.write("yield\n") == 6, "written");
    const uint32_t start = now();
    while (d.up && !msb_cloudtls_available(d.eng(), &IO, &d.wire) && now() - start < 3000) {}
    expect(d.up && d.read(6) == "dleiy\n", "available() yields before it looks, so the answer comes in");
    if (d.up) {
      const int before = d.wire.yields;
      expect(msb_cloudtls_connected(d.eng(), &IO, &d.wire) == 1 && d.wire.yields > before, "connected() yields too");
      d.wire.writeFails = true;
      const uint32_t at = now();
      expect(d.write("lost\n") == 0 && now() - at < 1000, "a transport that takes nothing ends the write at once");
      expect(d.wire.fails >= 1, "and the connection is dropped");
      expect(!msb_cloudtls_connected(d.eng(), &IO, &d.wire), "connected() is 0 after a failed write");
      const int writes = d.wire.writes;
      const uint32_t again = now();
      expect(d.write("more\n") == 0 && msb_cloudtls_available(d.eng(), &IO, &d.wire) == 0 && d.wire.writes == writes &&
                 now() - again < 1000,
             "later calls send nothing and do not wait");
      d.wire.writeFails = false;
      d.end();
    }
  }
}

// ------------------------------------------------------------------ 4: servers that do not answer
static void failures(const std::vector<uint8_t> &key) {
  int port = 0;
  const int listener = listenAnywhere(port);
  const pid_t pid = fork();
  if (!pid) {  // takes the first flight and closes
    const int fd = accept(listener, nullptr, nullptr);
    char buf[512];
    if (recv(fd, buf, sizeof(buf), 0) > 0) close(fd);
    _exit(0);
  }
  {
    Link a;
    a.error = 99;
    const uint32_t start = now();
    expect(!a.open(port, key) && a.error == 0, "a server that closes during the handshake: no error number");
    expect(now() - start < 3000, "and it is not waited out");
  }
  waitpid(pid, nullptr, 0);
  {
    Link b;  // nobody accepts: the connection stands in the listener's queue and no answer comes
    b.error = 99;
    const uint32_t start = now();
    expect(!b.open(port, key, nullptr, 300) && b.error == 0, "a server that says nothing: the time limit, no number");
    expect(now() - start >= 300 && now() - start < 2000, "after the limit");
  }
  close(listener);
}

int main() {
  signal(SIGPIPE, SIG_IGN);
  const char *tmp = getenv("TMPDIR");
  std::string pattern = std::string(tmp ? tmp : "/tmp") + "/msb_cloudtls.XXXXXX";
  if (!mkdtemp(&pattern[0])) {
    perror("mkdtemp");
    return 2;
  }
  dir = pattern;
  const std::vector<uint8_t> key = makeKey("main"), other = makeKey("other");
  keys(key);
  recorded();
  connections(key, other, "ECDHE-ECDSA-CHACHA20-POLY1305", BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256);
  connections(key, other, "ECDHE-ECDSA-AES128-GCM-SHA256", BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256);
  failures(key);
  if (!fails) system(("rm -rf '" + dir + "'").c_str());
  else printf("scratch files kept in %s\n", dir.c_str());
  printf("cloud TLS: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
