#pragma once
// Same-SSID AP selection and conservative roaming (host-testable, no Arduino).
//
// Arduino-ESP32 3.3.11 (ESP-IDF 5.5.5) defaults to WIFI_FAST_SCAN: the driver
// joins the FIRST matching AP it hears. The firmware switches the driver to
// WIFI_ALL_CHANNEL_SCAN + WIFI_CONNECT_AP_BY_SIGNAL with failure_retry_cnt, so
// every (re)connect -- including the driver's own auto-reconnect -- picks the
// strongest AP of the configured SSID and moves to the next one when auth or
// association fails. No BSSID is ever stored in NVS or pinned permanently.
//
// What this header adds on top of the driver:
//  * RoamTracker: while CONNECTED, roam only after RSSI stayed below
//    ROAM_RSSI_DBM for ROAM_WEAK_MS (any stronger sample or a sampling gap
//    restarts the window), at most one scan / one switch per ROAM_COOLDOWN_MS,
//    and only to a candidate at least ROAM_MARGIN_DB stronger. The cooldown
//    never applies to reconnecting after a real disconnect.
//  * NoIpTracker: associated but no IP (DHCP failure) on two consecutive
//    reconnect checks -> try the next AP of the same SSID once.
//  * pickSameSsidCandidate(): strongest compatible AP of the CURRENT SSID that
//    is not the excluded BSSID. Unknown SSIDs are never candidates.
#include <stdint.h>
#include <string.h>

namespace mfroam {

constexpr int32_t ROAM_RSSI_DBM = -75;          // weak when strictly below
constexpr uint32_t ROAM_WEAK_MS = 30000;        // continuously weak this long
constexpr int32_t ROAM_MARGIN_DB = 15;          // candidate must be this much stronger
constexpr uint32_t ROAM_COOLDOWN_MS = 120000;   // between roam scans and between proactive switches
constexpr uint32_t ROAM_SAMPLE_GAP_MS = 5000;   // a longer gap between samples is not "continuous"
constexpr uint8_t AP_FAILURE_RETRY_CNT = 2;     // IDF sta.failure_retry_cnt before the next AP
constexpr uint8_t NO_IP_STRIKES = 2;            // consecutive reconnect checks associated without IP
constexpr uint32_t SCAN_TIMEOUT_MS = 15000;     // an async scan older than this is abandoned

inline bool elapsed(uint32_t now, uint32_t since, uint32_t ms) { return static_cast<uint32_t>(now - since) >= ms; }

struct RoamTracker {
  uint32_t weakSince = 0;     // 0 = not weak
  uint32_t lastSampleAt = 0;
  bool sampled = false;
  uint32_t lastScanAt = 0;
  bool scanned = false;
  uint32_t lastSwitchAt = 0;
  bool switched = false;

  // Feed one RSSI sample taken while CONNECTED.
  void observe(uint32_t now, int32_t rssi) {
    const bool gap = !sampled || elapsed(now, lastSampleAt, ROAM_SAMPLE_GAP_MS);
    if (rssi >= ROAM_RSSI_DBM) weakSince = 0;
    else if (!weakSince || gap) weakSince = now ? now : 1;
    lastSampleAt = now;
    sampled = true;
  }
  // Link lost or a new association: the weak window starts over.
  void reset() { weakSince = 0; sampled = false; }
  bool weakLongEnough(uint32_t now) const { return weakSince && elapsed(now, weakSince, ROAM_WEAK_MS); }
  bool cooledDown(uint32_t now) const {
    return (!scanned || elapsed(now, lastScanAt, ROAM_COOLDOWN_MS)) &&
           (!switched || elapsed(now, lastSwitchAt, ROAM_COOLDOWN_MS));
  }
  // Caller adds the "kiosk idle / nothing in flight" condition.
  bool scanDue(uint32_t now) const { return weakLongEnough(now) && cooledDown(now); }
  void noteScan(uint32_t now) { lastScanAt = now; scanned = true; }
  // Decide on scan results. Re-checks weakness (the link may have recovered
  // during the scan) and the switch cooldown.
  bool shouldSwitch(uint32_t now, int32_t currentRssi, bool haveCandidate, int32_t candidateRssi) const {
    if (!haveCandidate || currentRssi >= ROAM_RSSI_DBM) return false;
    if (switched && !elapsed(now, lastSwitchAt, ROAM_COOLDOWN_MS)) return false;
    return candidateRssi - currentRssi >= ROAM_MARGIN_DB;
  }
  void noteSwitch(uint32_t now) { lastSwitchAt = now; switched = true; weakSince = 0; sampled = false; }
};

struct NoIpTracker {
  uint8_t strikes = 0;
  // One call per reconnect check while the kiosk has no IP. Returns true when
  // the next AP should be tried (and clears the count).
  bool check(bool associatedWithoutIp) {
    if (!associatedWithoutIp) { strikes = 0; return false; }
    if (++strikes < NO_IP_STRIKES) return false;
    strikes = 0;
    return true;
  }
  void reset() { strikes = 0; }
};

// IDF 5.5 wifi_auth_mode_t values (static_asserted against the SDK in the app).
constexpr uint8_t AUTH_OPEN = 0, AUTH_WPA2_PSK = 3, AUTH_WPA_WPA2_PSK = 4, AUTH_WPA3_PSK = 6,
                  AUTH_WPA2_WPA3_PSK = 7, AUTH_WPA3_EXT_PSK = 11, AUTH_WPA3_EXT_PSK_MIXED = 12;
// A same-SSID AP is compatible with the stored credential. Password networks:
// only the PSK modes the driver accepts at its WPA2 threshold (never open,
// WEP, WPA1-only, enterprise, OWE, WAPI, DPP). Open networks: only open.
inline bool authCompatible(uint8_t auth, bool hasPassword) {
  if (!hasPassword) return auth == AUTH_OPEN;
  return auth == AUTH_WPA2_PSK || auth == AUTH_WPA_WPA2_PSK || auth == AUTH_WPA3_PSK ||
         auth == AUTH_WPA2_WPA3_PSK || auth == AUTH_WPA3_EXT_PSK || auth == AUTH_WPA3_EXT_PSK_MIXED;
}

struct ScanAp {
  const char* ssid;
  const uint8_t* bssid;
  int32_t rssi;
  uint8_t auth;
};

// Same SSID (exact), compatible auth, BSSID present and not `exclude`.
inline bool candidateEligible(const ScanAp& ap, const char* ssid, bool hasPassword, const uint8_t* exclude) {
  if (!ssid || !ssid[0] || !ap.ssid || strncmp(ap.ssid, ssid, 33) != 0 || !ap.bssid) return false;
  if (exclude && !memcmp(ap.bssid, exclude, 6)) return false;
  return authCompatible(ap.auth, hasPassword);
}

// Index of the strongest eligible AP; -1 if none.
inline int pickSameSsidCandidate(const ScanAp* aps, int n, const char* ssid, bool hasPassword,
                                 const uint8_t* exclude) {
  int best = -1;
  for (int i = 0; i < n; ++i)
    if (candidateEligible(aps[i], ssid, hasPassword, exclude) && (best < 0 || aps[i].rssi > aps[best].rssi)) best = i;
  return best;
}

}  // namespace mfroam
