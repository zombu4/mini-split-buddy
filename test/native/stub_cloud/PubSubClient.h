// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// PubSubClient.h stub for the host-side test of the cloud link: the calls cloud.cpp makes of knolleary/PubSubClient
// 2.8, against a broker model that records what reaches it. The test sets how the broker answers and queues messages.
#pragma once
#include <Client.h>
#include <string>
#include <vector>

#define MQTT_CONNECT_FAILED -2
#define MQTT_CONNECT_BAD_CREDENTIALS 4
#define MQTT_CONNECT_UNAUTHORIZED 5

struct FakeBroker {
  int answer = 0;       // of the next connects: 0 accepts, else the state the client reports
  bool alive = true;    // false: the connection has ended
  int connects = 0;
  std::string user, pass, willTopic, willMessage, filter;
  uint16_t keepAlive = 0, socketTimeout = 0, buffer = 0;
  std::vector<std::string> published;                         // "topic payload"
  std::vector<std::string> kept;                              // "topic payload" of those published retained
  bool takesRetain = true;  // false: retained messages are switched off, a retained will ends the connect
  bool forbidsRetainedWill = false;  // true: a rule against it, answered "not authorized"
  bool noBuffer = false;             // true: the client's buffer cannot be allocated
  bool willRetain = false;  // of the last connect
  std::vector<bool> wills;  // of every connect: whether its will was retained
  void (*onConnect)(bool retained) = nullptr;  // told of every CONNECT as it leaves
  std::vector<std::pair<std::string, std::string>> incoming;  // topic, payload: taken one a loop()
  std::string topic, payload;                                 // the client's buffer
};
inline FakeBroker broker;

class PubSubClient {
 public:
  typedef void (*Callback)(char *, uint8_t *, unsigned int);
  explicit PubSubClient(Client &) {}
  void setCallback(Callback c) { callback_ = c; }
  void setKeepAlive(uint16_t s) { broker.keepAlive = s; }
  void setSocketTimeout(uint16_t s) { broker.socketTimeout = s; }
  bool setBufferSize(uint16_t n) { broker.buffer = n; return !broker.noBuffer; }
  bool connect(const char *id, const char *user, const char *pass, const char *willTopic, uint8_t willQos,
               bool willRetain, const char *willMessage) {
    broker.connects++;
    if (broker.onConnect) broker.onConnect(willRetain);
    broker.user = user;
    broker.pass = pass;
    broker.willTopic = willTopic;
    broker.willMessage = willMessage;
    broker.willRetain = willRetain;
    broker.wills.push_back(willRetain);
    const bool unwanted = willRetain && !broker.takesRetain && broker.answer == 0;
    const bool forbidden = willRetain && broker.forbidsRetainedWill && broker.answer == 0;
    up_ = broker.answer == 0 && !unwanted && !forbidden && !willQos && broker.user == id;
    state_ = unwanted ? MQTT_CONNECT_FAILED : forbidden ? MQTT_CONNECT_UNAUTHORIZED : broker.answer;
    broker.alive = true;
    return up_;
  }
  int state() const { return state_; }
  bool subscribe(const char *filter) { broker.filter = filter; return true; }
  bool loop() {
    if (!up_ || !broker.alive) return false;
    if (!broker.incoming.empty()) {
      broker.topic = broker.incoming.front().first;
      broker.payload = broker.incoming.front().second;
      broker.incoming.erase(broker.incoming.begin());
      callback_(&broker.topic[0], reinterpret_cast<uint8_t *>(&broker.payload[0]),
                static_cast<unsigned>(broker.payload.size()));
    }
    return true;
  }
  bool beginPublish(const char *topic, unsigned int length, bool retained) {
    if (!up_ || !broker.alive || (retained && !broker.takesRetain)) return false;
    broker.published.push_back(std::string(topic) + " ");
    retained_ = retained;
    length_ = length;
    return true;
  }
  size_t write(const uint8_t *data, size_t n) {
    broker.published.back().append(reinterpret_cast<const char *>(data), n);
    return n;
  }
  int endPublish() {
    if (retained_) broker.kept.push_back(broker.published.back());
    return 1;
  }

 private:
  Callback callback_ = nullptr;
  bool up_ = false;
  int state_ = -1;
  bool retained_ = false;
  unsigned length_ = 0;
};
