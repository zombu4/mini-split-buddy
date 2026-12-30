// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the request parser of the project's web server copy, lib/MsbWebServer (Parsing-impl.h). The server
// class, the String, the connection and the clock are those of test/native/stub_webserver/. Built with -fsanitize=address (run.sh), so a byte read or written outside a
// buffer, or a second delete, ends the run.
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

#include <ESP8266WebServer.h>
#include "Parsing-impl.h"
struct Types { using ClientType = WiFiClient; };
using Server = esp8266webserver::ESP8266WebServerTemplate<Types>;
static const char *const COPY = "esp8266";

// What is allocated and not freed.
static long live = 0;
void *operator new(size_t n) {
  void *p = malloc(n ? n : 1);
  if (!p) abort();
  live++;
  return p;
}
void *operator new[](size_t n) { return operator new(n); }
void operator delete(void *p) noexcept {
  if (p) live--;
  free(p);
}
void operator delete[](void *p) noexcept { operator delete(p); }
void operator delete(void *p, size_t) noexcept { operator delete(p); }
void operator delete[](void *p, size_t) noexcept { operator delete(p); }

static int fails = 0, checks = 0;
static void expect(bool ok, const std::string &what) {
  checks++;
  if (!ok) {
    fails++;
    printf("FAIL (%s): %s\n", COPY, what.c_str());
  }
}

// ---------------------------------------------------------------- one server with its upload handler
struct Unit {
  Server server;
  std::string file;
  int started = 0, ended = 0, aborted = 0;
  bool accept = false;  // the handler accepts the file: msbLongUpload()
  explicit Unit() : server({String("Authorization"), String("Origin"), String("Host")}) {
    server.handler.onUpload = [this](auto &s, HTTPUpload &u) {
      if (u.status == UPLOAD_FILE_START) {
        started++;
        file.clear();
        if (accept) s.msbLongUpload();
      } else if (u.status == UPLOAD_FILE_WRITE) {
        file.append(reinterpret_cast<const char *>(u.buf), u.currentSize);
      } else if (u.status == UPLOAD_FILE_END) {
        ended++;
      } else {
        aborted++;
      }
    };
  }
  bool parse(WiFiClient &client) { return server.parse(client); }
  // A request whose bytes are all there at once, the peer staying.
  bool take(const std::string &request) {
    WiFiClient client;
    fake_ms = 0;
    client.send(request);
    return parse(client);
  }
};

// ---------------------------------------------------------------- requests
static std::string post(const std::string &type, const std::string &body, const std::string &url = "/update",
                        long length = -1) {
  return "POST " + url + " HTTP/1.1\r\nHost: 192.0.2.5\r\nContent-Type: " + type + "\r\nContent-Length: " +
         std::to_string(length < 0 ? static_cast<long>(body.size()) : length) + "\r\n\r\n" + body;
}
static std::string field(const std::string &b, const std::string &name, const std::string &value) {
  return "--" + b + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n" + value + "\r\n";
}
static std::string fileHead(const std::string &b) {
  return "--" + b +
         "\r\nContent-Disposition: form-data; name=\"firmware\"; filename=\"a.bin\"\r\n"
         "Content-Type: application/octet-stream\r\n\r\n";
}
static std::string filePart(const std::string &b, const std::string &data) { return fileHead(b) + data + "\r\n"; }
static std::string closing(const std::string &b) { return "--" + b + "--\r\n"; }
static std::string multipart(const std::string &b, const std::string &parts) {
  return post("multipart/form-data; boundary=" + b, parts);
}
static std::string fields(const std::string &b, int n) {
  std::string parts;
  for (int i = 0; i < n; i++) parts += field(b, "f" + std::to_string(i), "v");
  return parts;
}
static std::string arguments(int n) {
  std::string a;
  for (int i = 0; i < n; i++) a += (i ? "&a" : "a") + std::to_string(i) + "=" + std::to_string(i);
  return a;
}

static const std::string B = "XyZ";
static const std::string URLENCODED = "application/x-www-form-urlencoded";

// ---------------------------------------------------------------- the cases
// MAX_FIELDS is 32 by default; run.sh also builds the ESP8266 copy with the 4 of platformio.ini.
static void testFieldCount() {
  const int MAX_FIELDS = WEBSERVER_MAX_POST_ARGS;
  {
    Unit u;
    expect(u.take(multipart(B, fields(B, MAX_FIELDS) + closing(B))) && u.server.args() == MAX_FIELDS,
           "as many fields as the array has are taken");
  }
  {
    Unit u;
    expect(!u.take(multipart(B, fields(B, MAX_FIELDS + 1) + closing(B))), "one field more refused");
  }
  {
    Unit u;
    expect(!u.take(multipart(B, filePart(B, "data") + fields(B, MAX_FIELDS + 1) + closing(B))) && u.ended == 1 &&
               u.aborted == 1,
           "one field more after a finished file: one abort");
  }
}

static void testBoundary() {
  const std::string long70(70, 'b'), data = std::string("12\r\n34\r\n--x\r\n-", 14) + std::string(3000, '\r');
  {
    Unit u;
    u.accept = true;
    expect(u.take(multipart(long70, filePart(long70, data) + closing(long70))) && u.file == data && u.ended == 1,
           "a boundary of 70: the file arrives byte for byte");
  }
  for (const size_t n : {size_t(71), size_t(5000), size_t(0)}) {
    Unit u;
    const std::string b(n, 'b');
    expect(!u.take(multipart(b, filePart(b, "data") + closing(b))) && u.started == 0,
           "a boundary of " + std::to_string(n) + " refused");
  }
}

// The request stops after what is sent: the peer leaves, or it stays silent.
static void testStops() {
  const struct { std::string body; bool file; const char *where; } cases[] = {
      {"--" + B + "\r\n", false, "after the first boundary"},
      {"--" + B + "\r\nContent-Dispo", false, "inside a part header"},
      {"--" + B + "\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\nval", false, "inside a field value"},
      {fileHead(B) + "0123456789", true, "inside a file"},
      {filePart(B, "data") + "--" + B, true, "after the closing boundary, before the two dashes"},
  };
  for (const auto &c : cases) {
    for (const bool leaves : {true, false}) {
      Unit u;
      WiFiClient client;
      fake_ms = 0;
      client.send(post("multipart/form-data; boundary=" + B, c.body, "/update", 100000));
      if (leaves) client.leftAt = 1;
      const std::string what = std::string(leaves ? "gone " : "silent ") + c.where;
      expect(!u.parse(client), what + ": refused");
      expect(fake_ms <= (leaves ? 2u : MSB_IDLE_MS + 1), what + ": within the limit");
      expect(u.aborted == (c.file ? 1 : 0), what + ": aborted once if a file began");
    }
  }
}

// One byte every four seconds after what is sent at once.
static uint32_t trickle(Unit &u, const std::string &atOnce, const std::string &slow, uint32_t every = 4000) {
  WiFiClient client;
  fake_ms = 0;
  client.send(atOnce);
  uint32_t when = 0;
  for (const char c : slow) client.send(std::string(1, c), when += every);
  expect(!u.parse(client), "a slow sender is cut");
  return fake_ms;
}
static bool about(uint32_t got, uint32_t limit) { return got >= limit && got <= limit + 1; }

static void testSlow() {
  const std::string slow(200, 'a');
  const std::string head = post("multipart/form-data; boundary=" + B, "", "/update", 100000);
  {
    Unit u;
    expect(about(trickle(u, "", slow), MSB_HEAD_MS), "request line");
  }
  {
    Unit u;
    expect(about(trickle(u, "POST /update HTTP/1.1\r\nX-A: ", slow), MSB_HEAD_MS), "header");
  }
  {
    Unit u;
    expect(about(trickle(u, head + "--" + B + "\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\n", slow),
                 MSB_HEAD_MS), "field value");
  }
  {
    Unit u;
    expect(about(trickle(u, head + fileHead(B), slow), MSB_FILE_MS) && u.aborted == 1, "a file not accepted");
  }
  // Junk lines without end, one each millisecond: in the headers and between the parts.
  for (const std::string &start : {std::string("POST /update HTTP/1.1\r\n"), head + "--" + B + "\r\n"}) {
    Unit u;
    WiFiClient client;
    fake_ms = 0;
    client.send(start);
    for (uint32_t ms = 1; ms < 12000; ms++) client.send("X-J: 1\r\n", ms);
    expect(!u.parse(client) && about(fake_ms, MSB_HEAD_MS), "an endless run of junk lines ends");
  }
  // Accepted: a pause of 20 s is taken, the whole upload has MSB_LONG_MS.
  {
    Unit u;
    u.accept = true;
    WiFiClient client;
    fake_ms = 0;
    const std::string request = multipart(B, filePart(B, "0123456789") + closing(B));
    const size_t cut = request.find("01234") + 5;
    client.send(request.substr(0, cut));
    client.send(request.substr(cut), 20000);
    expect(u.parse(client) && u.file == "0123456789", "a pause of 20 s inside an accepted file");
  }
  {
    Unit u;
    u.accept = true;
    expect(about(trickle(u, head + fileHead(B), std::string(40, 'a'), 20000), MSB_LONG_MS) && u.aborted == 1,
           "an accepted upload ends at its deadline");
  }
}

static void testCounts() {
  {
    Unit u;
    expect(u.take("GET /?" + arguments(64) + " HTTP/1.1\r\n\r\n") && u.server.args() == 64, "64 query arguments");
  }
  {
    Unit u;
    expect(!u.take("GET /?" + arguments(65) + " HTTP/1.1\r\n\r\n"), "65 query arguments refused");
  }
  {
    Unit u;
    expect(u.take(post(URLENCODED, arguments(64))) && u.server.arg("a63") == "63", "64 URL-encoded arguments");
  }
  {
    Unit u;
    expect(!u.take(post(URLENCODED, arguments(65))), "65 URL-encoded arguments refused");
  }
  // A refused request and then an ordinary one on the same server: nothing freed is used or freed again.
  {
    Unit u;
    expect(u.take(post(URLENCODED, "x=1")) && !u.take(post(URLENCODED, arguments(65))) &&
               u.take(post(URLENCODED, "x=2")) && u.server.arg("x") == "2",
           "65 arguments, then an ordinary request");
    expect(!u.take("GET /?" + arguments(65) + " HTTP/1.1\r\n\r\n") && u.take("GET /?x=3 HTTP/1.1\r\n\r\n") &&
               u.server.arg("x") == "3",
           "65 query arguments, then an ordinary request");
  }
  const long before = live;
  {
    Unit u;
    expect(!u.take(post(URLENCODED, arguments(65))), "65 arguments refused");
  }
  const bool balanced = live == before;  // before the message below is allocated
  expect(balanced, "nothing of a refused request stays allocated");
}

static void testSizes() {
  {
    Unit u;
    const std::string body(MSB_MAX_BODY, 'j');
    expect(u.take(post("application/json", body)) && u.server.arg("plain").length() == MSB_MAX_BODY,
           "a body of MSB_MAX_BODY");
  }
  {
    Unit u;
    expect(!u.take(post("application/json", std::string(MSB_MAX_BODY + 1, 'j'))), "one byte more refused");
  }
  {
    Unit u;
    const std::string most(2000, 'v');
    expect(!u.take(multipart(B, field(B, "a", most) + field(B, "b", most) +
                                    field(B, "c", std::string(97, 'v')) + closing(B))),
           "multipart field values past MSB_MAX_BODY together");
  }
  const std::string url(MSB_MAX_LINE - std::string("GET  HTTP/1.1").size(), 'u');
  {
    Unit u;
    expect(u.take("GET " + url + " HTTP/1.1\r\n\r\n"), "a request line of MSB_MAX_LINE");
  }
  {
    Unit u;
    expect(!u.take("GET " + url + "u HTTP/1.1\r\n\r\n"), "one longer refused");
  }
  {
    Unit u;
    expect(!u.take(multipart(B, field(B, "a", std::string(MSB_MAX_LINE + 1, 'v')) + closing(B))), "a longer part line");
  }
  const std::string big(3000, 'c');
  {
    Unit u;
    expect(u.take("POST /update HTTP/1.1\r\nCookie: " + big + "\r\nContent-Type: " + URLENCODED +
                  "\r\nContent-Length: 3\r\n\r\nx=1") &&
               u.server.arg("x") == "1",
           "an overlong header nothing uses is skipped");
  }
  for (const char *name : {"Host", "Content-Length", "Content-Type", "Authorization", "Origin"}) {
    Unit u;
    expect(!u.take(std::string("POST /update HTTP/1.1\r\n") + name + ": " + big + "\r\n\r\n"),
           std::string("an overlong ") + name + " refused");
  }
}

static void testStaleArguments() {
  Unit u;
  expect(u.take(post("application/json", "{\"a\":1}")) && u.server.arg("plain") == "{\"a\":1}", "a JSON body");
  expect(u.take(multipart(B, filePart(B, "data") + closing(B))), "then an upload");
  expect(!u.server.hasArg("testbuild") && u.server.arg("testbuild") == "", "which has no testbuild argument");
}

static void testOrdinary() {
  {
    Unit u;
    u.accept = true;
    std::string data;
    for (int i = 0; i < 5000; i++) data += static_cast<char>(i * 31);
    expect(u.take(multipart(B, filePart(B, data) + closing(B))) && u.file == data && u.started == 1 && u.ended == 1 &&
               u.aborted == 0,
           "an ordinary upload");
  }
  {
    Unit u;
    expect(u.take(post(URLENCODED, "_form=1&hostname=ac+one&wifi_pass=a%26b", "/api/config")) &&
               u.server.arg("hostname") == "ac one" && u.server.arg("wifi_pass") == "a&b" &&
               u.server.arg("_form") == "1",
           "a settings form");
  }
  {
    Unit u;
    expect(u.take(post("application/json", "{\"mode\":\"cool\"}", "/api/v1/command?x=1")) &&
               u.server.arg("plain") == "{\"mode\":\"cool\"}" && u.server.arg("x") == "1",
           "a JSON body with a query");
  }
}

int main() {
  testFieldCount();
  testBoundary();
  testStops();
  testSlow();
  testCounts();
  testSizes();
  testStaleArguments();
  testOrdinary();
  printf("web parser (%s): %d checks, %d failed\n", COPY, checks, fails);
  return fails ? 1 : 0;
}
