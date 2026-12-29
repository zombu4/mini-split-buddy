// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of hal/ambz2/bearclient.h against a TLS server on 127.0.0.1 (test_bearclient.py starts it).
// Use: test_bearclient <port> <input buffer size> <file name> <expected size> [late].
// late: from the answer on the socket behaves as LibreTiny's once connected() has seen the close: connected() false,
// available() 0, read() still handing out what arrived.
#include <arpa/inet.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "bearclient.h"

struct Sock {
  int fd = -1;
  bool closed = false, late = false;
  size_t write(const uint8_t *d, size_t n) {
    const ssize_t sent = ::send(fd, d, n, 0);
    return sent > 0 ? sent : 0;
  }
  int available() {
    if (late) return 0;
    int n = 0;
    ioctl(fd, FIONREAD, &n);
    if (!n) {
      pollfd p = {fd, POLLIN, 0};
      uint8_t c;
      if (poll(&p, 1, 0) > 0 && recv(fd, &c, 1, MSG_PEEK) == 0) closed = true;
    }
    return n;
  }
  int read(uint8_t *to, size_t n) { return static_cast<int>(recv(fd, to, n, 0)); }
  bool connected() { return !closed && !late; }
};
struct Clock {
  uint32_t now() {
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
  }
  void pause() { usleep(1000); }
};

int main(int argc, char **argv) {
  if (argc != 5 && !(argc == 6 && std::string(argv[5]) == "late")) return 2;
  Sock sock;
  sock.fd = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(atoi(argv[1]));
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  if (connect(sock.fd, reinterpret_cast<sockaddr *>(&a), sizeof(a))) return 2;
  Clock clock;
  std::vector<uint8_t> in(atoi(argv[2])), out(512 + 85);
  static msbtls::Client client;
  uint8_t seed[32];
  for (size_t i = 0; i < sizeof(seed); i++) seed[i] = static_cast<uint8_t>(i * 37 + clock.now());
  if (!client.start("localhost", in.data(), in.size(), out.data(), out.size(), seed, sizeof(seed)) ||
      !client.handshake(sock, clock, 10000)) {
    printf("handshake failed, error %d\n", br_ssl_engine_last_error(&client.ssl.eng));
    return 1;
  }
  const std::string request = std::string("GET /") + argv[3] + " HTTP/1.0\r\n\r\n";
  if (!client.write(sock, reinterpret_cast<const uint8_t *>(request.data()), request.size())) return 1;
  sock.late = argc == 6;
  size_t afterClose = 0;
  std::string answer;
  const uint32_t from = clock.now();
  while (clock.now() - from < 10000) {
    uint8_t buf[700];
    const int got = client.read(sock, buf, sizeof(buf));
    if (got < 0) break;
    if (!got) clock.pause();
    if (client.closeSeen) afterClose += got;
    answer.append(reinterpret_cast<char *>(buf), got);
  }
  if (client.tooLarge()) printf("a record did not fit the buffer\n");
  const size_t body = answer.find("\r\n\r\n");
  const size_t want = atoi(argv[4]);
  if (body == std::string::npos || answer.size() - body - 4 != want) {
    printf("got %zu bytes\n", answer.size());
    return 1;
  }
  for (size_t i = 0; i < want; i++)
    if (answer[body + 4 + i] != static_cast<char>('a' + i % 26)) return 1;
  return client.closeSeen && sock.late && afterClose != answer.size() ? 1 : sock.late && !client.closeSeen ? 1 : 0;
}
