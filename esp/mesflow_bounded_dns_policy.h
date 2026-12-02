#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mfdns {

inline bool hostEqualsIgnoreCase(const char* left, const char* right) {
  if (!left || !right) return false;
  while (*left && *right) {
    char a = *left++;
    char b = *right++;
    if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
    if (a != b) return false;
  }
  return *left == '\0' && *right == '\0';
}

template <typename Driver>
class RequestAdmission {
 public:
  explicit RequestAdmission(Driver& driver) : driver_(driver) {}
  RequestAdmission(const RequestAdmission&) = delete;
  RequestAdmission& operator=(const RequestAdmission&) = delete;
  ~RequestAdmission() { driver_.release(); }

 private:
  Driver& driver_;
};

// The same foreground resolver policy is used by firmware and the deterministic
// host harness. Driver supplies the FreeRTOS queue/semaphore/clock/DNS boundary.
// Resolver admission (#50 follow-up). One lookup runs at a time on the
// mesflow-dns worker. loopTask callers get driver.admissionWaitMs() == 0 and
// fail fast exactly as before (loop() never blocks on another caller). The
// background tasks (catalog job, OTA check) run 20-30 s jobs; a lost race
// against a ~50 ms heartbeat lookup used to fail the whole job, so they may
// wait for the slot and for an in-flight (possibly timed-out) lookup to
// finish. The wait is bounded and separate from the resolve deadline: worst
// case for a background caller is kMaxAdmissionWaitMs + timeoutMs.
constexpr uint32_t kMaxAdmissionWaitMs = 2500;
constexpr uint32_t kAdmissionPollMs = 10;

template <typename Driver, typename Address>
bool resolveHostWithDeadline(const char* host, uint32_t timeoutMs, Driver& driver,
                             Address& address) {
  if (!host || !*host || std::strlen(host) >= driver.hostCapacity()) return false;
  Address literal{};
  if (driver.parseLiteral(host, literal)) {
    address = literal;
    return true;
  }
  if (!driver.workerReady()) {
    driver.markFailure();
    return false;
  }
  uint32_t admissionWaitMs = driver.admissionWaitMs();
  if (admissionWaitMs > kMaxAdmissionWaitMs) admissionWaitMs = kMaxAdmissionWaitMs;
  const uint32_t admissionStartedAt = driver.nowMs();
  if (!driver.tryAcquire(admissionWaitMs)) {
    driver.markFailure();
    return false;
  }
  RequestAdmission<Driver> admission(driver);
  while (driver.workerBusy()) {
    if (static_cast<uint32_t>(driver.nowMs() - admissionStartedAt) >= admissionWaitMs) {
      driver.markFailure();
      return false;
    }
    driver.pauseMs(kAdmissionPollMs);
  }
  driver.drainResults();
  uint32_t requestSequence = driver.nextSequence();
  if (!requestSequence) requestSequence = driver.nextSequence();
  if (!driver.sendRequest(requestSequence, host)) {
    driver.markFailure();
    return false;
  }

  driver.markWait();
  const uint32_t startedAt = driver.nowMs();
  bool completed = false;
  typename Driver::Result result{};
  while (true) {
    const uint32_t elapsed = driver.nowMs() - startedAt;
    if (elapsed >= timeoutMs) break;
    const uint32_t remaining = timeoutMs - elapsed;
    if (!driver.receiveResult(result, remaining)) break;
    if (driver.resultSequence(result) == requestSequence) {
      completed = true;
      break;
    }
  }
  driver.recordDuration(driver.nowMs() - startedAt);
  if (!completed || !driver.resultSucceeded(result)) {
    driver.markFailure();
    return false;
  }
  address = driver.resultAddress(result);
  driver.markReady();
  return true;
}

// Called by both plain and TLS NetworkClient adapters. A redirect hostname
// differs from the original resolved host and therefore must pass through the
// same bounded resolver before connecting. Connector receives the hostname
// separately so TLS SNI/CA identity is never replaced by the resolved IP.
template <typename Address, typename Resolver, typename Connector>
int connectResolvedEndpoint(const char* host, uint16_t port, int32_t timeoutMs,
                            const char* resolvedHost, const Address& cachedAddress,
                            Resolver&& resolve, Connector&& connect) {
  (void)resolvedHost;
  if (!host || !*host) return 0;
  Address address{};
  if (hostEqualsIgnoreCase(host, resolvedHost)) {
    address = cachedAddress;
  } else if (!resolve(host, address)) {
    return 0;
  }
  return connect(address, port, timeoutMs, host);
}

template <typename SecureClient>
bool configureVerifiedTls(SecureClient& client, const char* rootCaPem,
                          uint16_t requestTimeoutMs) {
  if (!rootCaPem || !*rootCaPem) return false;
  client.setCACert(rootCaPem);
  const unsigned long configuredSeconds = static_cast<unsigned long>(requestTimeoutMs / 1000U);
  const unsigned long handshakeSeconds = configuredSeconds < 3UL ? 3UL
                                      : (configuredSeconds > 10UL ? 10UL : configuredSeconds);
  client.setHandshakeTimeout(handshakeSeconds);
  return true;
}

template <typename HttpClient, typename Client, typename Url>
bool beginAtOriginalUrl(HttpClient& http, Client& client, const Url& originalUrl) {
  (void)originalUrl;
  return http.begin(client, originalUrl);
}

template <typename HttpClient, typename RedirectMode>
void configureRedirects(HttpClient& http, bool followRedirects, RedirectMode strictMode) {
  if (followRedirects) http.setFollowRedirects(strictMode);
}

}  // namespace mfdns
