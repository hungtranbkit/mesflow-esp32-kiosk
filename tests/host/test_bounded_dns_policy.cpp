#include "mesflow_bounded_dns_policy.h"

#include <cassert>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace {

struct DnsResult {
  uint32_t sequence = 0;
  bool ok = false;
  std::string address;
};

struct ScheduledResult {
  uint32_t delayMs = 0;
  uint32_t sequence = 0;
  bool useRequestSequence = false;
  bool ok = false;
  std::string address;
};

struct FakeDnsDriver {
  using Result = DnsResult;
  static constexpr size_t kHostCapacity = 128;

  struct TimedResult { uint32_t readyAt; DnsResult result; };

  uint32_t now = 100;
  uint32_t sequence = 0;
  uint32_t duration = 0;
  bool ready = true;
  bool lockAvailable = true;
  bool workerBusyFlag = false;
  bool sendAllowed = true;
  unsigned lockCount = 0;
  unsigned unlockCount = 0;
  unsigned sendCount = 0;
  unsigned drainCount = 0;
  unsigned failureCount = 0;
  unsigned readyCount = 0;
  std::string requestedHost;
  std::vector<uint32_t> waits;
  std::deque<DnsResult> staleResults;
  std::deque<ScheduledResult> resultsOnSend;
  std::deque<TimedResult> inFlightResults;

  size_t hostCapacity() const { return kHostCapacity; }
  bool parseLiteral(const char* host, std::string& address) {
    if (std::string(host) != "192.0.2.9") return false;
    address = "192.0.2.9";
    return true;
  }
  bool workerReady() const { return ready; }
  bool tryAcquire() { if (!lockAvailable) return false; ++lockCount; return true; }
  void release() { ++unlockCount; }
  bool workerBusy() const { return workerBusyFlag; }
  void drainResults() { ++drainCount; staleResults.clear(); }
  uint32_t nextSequence() { ++sequence; if (!sequence) ++sequence; return sequence; }
  bool sendRequest(uint32_t requestSequence, const char* host) {
    ++sendCount;
    requestedHost = host;
    if (!sendAllowed) return false;
    while (!resultsOnSend.empty()) {
      auto scheduled = resultsOnSend.front();
      resultsOnSend.pop_front();
      DnsResult result{};
      result.sequence = scheduled.useRequestSequence ? requestSequence : scheduled.sequence;
      result.ok = scheduled.ok;
      result.address = scheduled.address;
      inFlightResults.push_back({now + scheduled.delayMs, std::move(result)});
    }
    return true;
  }
  uint32_t nowMs() const { return now; }
  bool receiveResult(Result& result, uint32_t waitMs) {
    waits.push_back(waitMs);
    if (!staleResults.empty()) {
      result = staleResults.front();
      staleResults.pop_front();
      return true;
    }
    if (!inFlightResults.empty() && inFlightResults.front().readyAt - now <= waitMs) {
      now = inFlightResults.front().readyAt;
      result = inFlightResults.front().result;
      inFlightResults.pop_front();
      return true;
    }
    now += waitMs;
    return false;
  }
  uint32_t resultSequence(const Result& result) const { return result.sequence; }
  bool resultSucceeded(const Result& result) const { return result.ok; }
  std::string resultAddress(const Result& result) const { return result.address; }
  void markWait() {}
  void markFailure() { ++failureCount; }
  void markReady() { ++readyCount; }
  void recordDuration(uint32_t elapsed) { duration = elapsed; }
};

struct FakeResolver {
  std::vector<std::string> queried;
  bool succeed = true;
  std::string address = "198.51.100.23";
  bool operator()(const char* host, std::string& out) {
    queried.emplace_back(host);
    if (!succeed) return false;
    out = address;
    return true;
  }
};

struct RecordingConnector {
  unsigned calls = 0;
  std::string address;
  std::string hostname;
  uint16_t port = 0;
  int32_t timeoutMs = 0;
  int result = 1;
  int connect(const std::string& ip, uint16_t requestedPort, int32_t timeout,
              const char* tlsHostname) {
    ++calls;
    address = ip;
    hostname = tlsHostname ? tlsHostname : "";
    port = requestedPort;
    timeoutMs = timeout;
    return result;
  }
};

struct RecordingSecureClient {
  std::string ca;
  unsigned long handshakeSeconds = 0;
  bool setCaCalled = false;
  bool setInsecureCalled = false;
  RecordingConnector connector;
  void setCACert(const char* value) { setCaCalled = true; ca = value ? value : ""; }
  void setHandshakeTimeout(unsigned long seconds) { handshakeSeconds = seconds; }
  void setInsecure() { setInsecureCalled = true; }
};

struct RecordingHttp {
  enum RedirectMode { NONE = 0, STRICT = 2 };
  std::string originalUrl;
  RedirectMode redirectMode = NONE;
  bool beginCalled = false;
  template <typename Client>
  bool begin(Client&, const std::string& url) {
    beginCalled = true;
    originalUrl = url;
    return true;
  }
  void setFollowRedirects(RedirectMode mode) { redirectMode = mode; }
};

void testResolveBeforeDeadlineIgnoresWrongSequence() {
  FakeDnsDriver driver;
  driver.resultsOnSend.push_back({10, 777, false, true, "203.0.113.77"});
  driver.resultsOnSend.push_back({20, 0, true, true, "203.0.113.9"});
  std::string address = "unchanged";
  assert(mfdns::resolveHostWithDeadline("api.dev.example", 1200, driver, address));
  assert(address == "203.0.113.9");
  assert(driver.requestedHost == "api.dev.example");
  assert(driver.now == 120);
  assert(driver.duration == 20);
  assert(driver.readyCount == 1);
  assert(driver.unlockCount == 1);
}

void testDeadlineAndLateResultAreBoundedAndDrained() {
  FakeDnsDriver driver;
  std::string address = "unchanged";
  assert(!mfdns::resolveHostWithDeadline("slow.dev.example", 1200, driver, address));
  assert(address == "unchanged");
  assert(driver.duration == 1200);
  assert(driver.now == 1300);
  assert(driver.failureCount == 1);
  assert(driver.unlockCount == 1);
  uint32_t waited = 0;
  for (uint32_t wait : driver.waits) waited += wait;
  assert(waited <= 1200);

  // Model a timed-out worker completing late into the one-item result queue.
  driver.staleResults.push_back({1, true, "203.0.113.1"});
  driver.resultsOnSend.push_back({5, 0, true, true, "203.0.113.5"});
  assert(mfdns::resolveHostWithDeadline("next.dev.example", 1200, driver, address));
  assert(address == "203.0.113.5");
  assert(driver.drainCount == 2);
}

void testFailureAndBusyAdmissionFailClosed() {
  FakeDnsDriver failed;
  failed.resultsOnSend.push_back({3, 0, true, false, ""});
  std::string address = "unchanged";
  assert(!mfdns::resolveHostWithDeadline("failed.dev.example", 1200, failed, address));
  assert(address == "unchanged");
  assert(failed.failureCount == 1);
  assert(failed.unlockCount == 1);

  FakeDnsDriver concurrent;
  concurrent.lockAvailable = false; // another foreground caller owns the request gate
  assert(!mfdns::resolveHostWithDeadline("busy.dev.example", 1200, concurrent, address));
  assert(concurrent.sendCount == 0);
  assert(concurrent.unlockCount == 0);

  FakeDnsDriver workerBusy;
  workerBusy.workerBusyFlag = true;
  assert(!mfdns::resolveHostWithDeadline("active.dev.example", 1200, workerBusy, address));
  assert(workerBusy.sendCount == 0);
  assert(workerBusy.unlockCount == 1);

  FakeDnsDriver queueFailure;
  queueFailure.sendAllowed = false;
  assert(!mfdns::resolveHostWithDeadline("queue.dev.example", 1200, queueFailure, address));
  assert(queueFailure.unlockCount == 1);
}

void testLiteralAndUnavailableWorker() {
  FakeDnsDriver literal;
  std::string address;
  assert(mfdns::resolveHostWithDeadline("192.0.2.9", 1200, literal, address));
  assert(address == "192.0.2.9");
  assert(literal.sendCount == 0);

  FakeDnsDriver unavailable;
  unavailable.ready = false;
  assert(!mfdns::resolveHostWithDeadline("api.dev.example", 1200, unavailable, address));
  assert(unavailable.failureCount == 1);
  assert(unavailable.sendCount == 0);
}

void testResolvedIpTlsIdentityCaHostAndRedirects() {
  constexpr const char* kRootCa = "-----BEGIN CERTIFICATE-----test-root-----END CERTIFICATE-----";
  RecordingSecureClient secure;
  assert(mfdns::configureVerifiedTls(secure, kRootCa, 6000));
  assert(secure.setCaCalled && secure.ca == kRootCa);
  assert(secure.handshakeSeconds == 6);
  assert(!secure.setInsecureCalled);

  FakeResolver resolver;
  resolver.address = "203.0.113.42";
  int connected = mfdns::connectResolvedEndpoint(
      "api.dev.example", 443, 6000, "api.dev.example", std::string("203.0.113.42"),
      resolver, [&secure](const std::string& ip, uint16_t port, int32_t timeout, const char* host) {
        return secure.connector.connect(ip, port, timeout, host);
      });
  assert(connected == 1);
  assert(secure.connector.address == "203.0.113.42");
  assert(secure.connector.hostname == "api.dev.example");
  assert(secure.connector.port == 443 && secure.connector.timeoutMs == 6000);
  assert(resolver.queried.empty()); // initial URL uses the pre-resolved IP

  RecordingHttp http;
  const std::string originalUrl = "https://api.dev.example/api/health?probe=1";
  assert(mfdns::beginAtOriginalUrl(http, secure, originalUrl));
  assert(http.beginCalled && http.originalUrl == originalUrl); // HTTP Host comes from original URL
  mfdns::configureRedirects(http, true, RecordingHttp::STRICT);
  assert(http.redirectMode == RecordingHttp::STRICT);

  resolver.address = "198.51.100.88";
  connected = mfdns::connectResolvedEndpoint(
      "cdn.dev.example", 443, 6000, "api.dev.example", std::string("203.0.113.42"),
      resolver, [&secure](const std::string& ip, uint16_t port, int32_t timeout, const char* host) {
        return secure.connector.connect(ip, port, timeout, host);
      });
  assert(connected == 1);
  assert(resolver.queried.size() == 1 && resolver.queried[0] == "cdn.dev.example");
  assert(secure.connector.address == "198.51.100.88");
  assert(secure.connector.hostname == "cdn.dev.example"); // redirect SNI/CA identity stays hostname

  const unsigned previousConnects = secure.connector.calls;
  resolver.succeed = false;
  connected = mfdns::connectResolvedEndpoint(
      "bad.dev.example", 443, 6000, "api.dev.example", std::string("203.0.113.42"),
      resolver, [&secure](const std::string& ip, uint16_t port, int32_t timeout, const char* host) {
        return secure.connector.connect(ip, port, timeout, host);
      });
  assert(connected == 0);
  assert(secure.connector.calls == previousConnects); // no connect after failed resolution

  RecordingSecureClient noCa;
  assert(!mfdns::configureVerifiedTls(noCa, "", 6000));
  assert(!noCa.setCaCalled);
  assert(mfdns::configureVerifiedTls(noCa, kRootCa, 15000));
  assert(noCa.handshakeSeconds == 10); // retain configured handshake cap
}

}  // namespace

int main() {
  testResolveBeforeDeadlineIgnoresWrongSequence();
  testDeadlineAndLateResultAreBoundedAndDrained();
  testFailureAndBusyAdmissionFailClosed();
  testLiteralAndUnavailableWorker();
  testResolvedIpTlsIdentityCaHostAndRedirects();
}
