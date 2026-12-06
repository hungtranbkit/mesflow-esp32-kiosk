// Host tests for esp/mesflow_wifi_roam_policy.h (pure logic, mock time/RSSI).
#include <cassert>
#include <cstdio>
#include "mesflow_wifi_roam_policy.h"
using namespace mfroam;

static const uint8_t A[6] = {0xAA, 1, 1, 1, 1, 1}, B[6] = {0xBB, 2, 2, 2, 2, 2}, C[6] = {0xCC, 3, 3, 3, 3, 3};

// Feed one sample per second from t0 for `secs` seconds; returns time after.
static uint32_t feed(RoamTracker& r, uint32_t t0, int secs, int32_t rssi) {
  for (int i = 0; i < secs; ++i) r.observe(t0 + i * 1000u, rssi);
  return t0 + secs * 1000u;
}

int main() {
  // --- Strong / threshold link: never due. ---
  { RoamTracker r; uint32_t t = feed(r, 1000, 120, -60); assert(!r.scanDue(t)); }
  { RoamTracker r; uint32_t t = feed(r, 1000, 120, ROAM_RSSI_DBM); assert(!r.scanDue(t)); }  // -75 is not weak

  // --- Weak AP for a long time: due only after 30 s continuous. ---
  { RoamTracker r;
    uint32_t t = feed(r, 1000, 30, -80);           // samples at 1..30 s, window started at 1000
    assert(!r.scanDue(t - 1000));                  // 29 s weak
    r.observe(t, -80); assert(r.scanDue(t));       // 30 s weak
  }
  // --- Fluctuating RSSI: one good sample restarts the window -> never due. ---
  { RoamTracker r; uint32_t t = 1000;
    for (int k = 0; k < 20; ++k) { t = feed(r, t, 20, -82); r.observe(t, -70); t += 1000; }
    assert(!r.scanDue(t));
  }
  // --- A sampling gap (loop busy / disconnected) is not "continuous". ---
  { RoamTracker r; uint32_t t = feed(r, 1000, 20, -80);
    r.observe(t + ROAM_SAMPLE_GAP_MS + 1000, -80);  // gap -> window restarts here
    assert(!r.scanDue(t + ROAM_SAMPLE_GAP_MS + 1000 + 20000));
  }
  // --- Scan cooldown: no continuous scanning on a permanently weak AP. ---
  { RoamTracker r; uint32_t t = feed(r, 1000, 31, -85);
    assert(r.scanDue(t)); r.noteScan(t);
    uint32_t t2 = feed(r, t, 60, -85); assert(!r.scanDue(t2));     // 60 s later: still cooling
    t2 = feed(r, t2, 60, -85); assert(r.scanDue(t2));              // 120 s later: due again
    // 2 AP, same SSID: candidate 15 dB stronger -> switch; 14 dB -> stay.
    assert(r.shouldSwitch(t2, -85, true, -70));
    assert(!r.shouldSwitch(t2, -85, true, -71));
    assert(!r.shouldSwitch(t2, -85, false, -40));                  // no candidate
    assert(!r.shouldSwitch(t2, -74, true, -40));                   // link recovered during the scan
    r.noteSwitch(t2);
    assert(!r.scanDue(t2) && !r.weakLongEnough(t2));
    // Switch cooldown 120 s even if weak again right away.
    uint32_t t3 = feed(r, t2 + 1000, 40, -85);
    assert(!r.shouldSwitch(t3, -85, true, -50) && !r.scanDue(t3));
    t3 = feed(r, t3, 90, -85);
    assert(r.scanDue(t3) && r.shouldSwitch(t3, -85, true, -50));
  }
  // --- Disconnect resets the weak window (reconnect is never blocked by it). ---
  { RoamTracker r; uint32_t t = feed(r, 1000, 31, -85); r.reset(); assert(!r.scanDue(t)); }
  // --- millis() wrap-around. ---
  { RoamTracker r; uint32_t t0 = 0xFFFFFFFFu - 10000u; uint32_t t = feed(r, t0, 31, -85); assert(r.scanDue(t)); }

  // --- DHCP failure: two consecutive associated-without-IP checks. ---
  { NoIpTracker n;
    assert(!n.check(true)); assert(n.check(true));          // 2nd strike -> try next AP
    assert(!n.check(true)); assert(!n.check(false)); assert(!n.check(true));  // reset by a non-associated check
    assert(n.check(true));
  }

  // --- Candidate selection: same SSID only, compatible auth, exclude current. ---
  const ScanAp aps[] = {
      {"mesflow", A, -80, AUTH_WPA2_PSK},      // current (weak)
      {"mesflow", B, -60, AUTH_WPA2_PSK},      // strongest valid
      {"mesflow-guest", C, -30, AUTH_WPA2_PSK},// unknown SSID: never
      {"mesflow", C, -40, AUTH_OPEN},          // same SSID but open (rogue/incompatible)
      {"MESFLOW", C, -35, AUTH_WPA2_PSK},      // case differs: different SSID
      {"mesflow", nullptr, -20, AUTH_WPA2_PSK},// malformed
  };
  const int n = sizeof(aps) / sizeof(aps[0]);
  assert(pickSameSsidCandidate(aps, n, "mesflow", true, A) == 1);
  assert(pickSameSsidCandidate(aps, n, "mesflow", true, nullptr) == 1);
  assert(pickSameSsidCandidate(aps, n, "mesflow", true, B) == 0);   // strongest excluded (DHCP failed) -> next
  assert(pickSameSsidCandidate(aps, n, "office", true, nullptr) == -1);
  assert(pickSameSsidCandidate(aps, n, "", true, nullptr) == -1);
  assert(pickSameSsidCandidate(aps, n, "mesflow", false, nullptr) == 3);  // open network only matches open
  const ScanAp only[] = {{"mesflow", A, -80, AUTH_WPA2_PSK}};
  assert(pickSameSsidCandidate(only, 1, "mesflow", true, A) == -1);     // AP absent / no alternative
  // Auth whitelist.
  assert(authCompatible(AUTH_WPA2_PSK, true) && authCompatible(AUTH_WPA2_WPA3_PSK, true) && authCompatible(AUTH_WPA3_PSK, true));
  assert(!authCompatible(0, true) && !authCompatible(1, true) && !authCompatible(2, true) && !authCompatible(5, true) &&
         !authCompatible(9, true) && !authCompatible(8, true));
  static_assert(AP_FAILURE_RETRY_CNT >= 1 && NO_IP_STRIKES >= 2, "retry knobs");
  puts("wifi roam policy (weak window, fluctuation, cooldown, margin, DHCP strikes, same-SSID candidates): PASS");
}
