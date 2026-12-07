#pragma once

#include <stdint.h>
#include <string.h>

namespace mfwifi {

constexpr int32_t GOOD_RSSI_DBM = -70;

// Eight Wi-Fi slots. Slot 0 is the primary ("wifi_ssid"/"wifi_pass", written by
// the phone portal and USB provisioning); slots 1-2 keep their legacy NVS keys
// ("wifi_ssid2/3"); slots 3-7 are new ("wifi_ssid4..8"). Older firmware reads
// only slots 0-2, so labels are never placed there: a rollback sees exactly
// the networks a person configured.
constexpr int8_t SLOT_COUNT = 8;
constexpr int8_t LEGACY_SLOT_COUNT = 3;
constexpr uint8_t SLOT_SCHEMA_VERSION = 2;
constexpr size_t SSID_CAP = 33;
constexpr size_t PASS_CAP = 65;

// Public SSID labels only. Never put a password here: a label slot stays
// UNPROVISIONED (never joined) until a person enters its password locally.
constexpr int8_t FACTORY_LABEL_COUNT = 4;
constexpr const char* FACTORY_LABELS[FACTORY_LABEL_COUNT] = {
    "KIMEXVN-OFFICE", "KIMEX VN", "Kimex - Viet Nam", "KIMEX-FACTORY"};
// Optional existing test network, offered as a label on fresh devices only.
constexpr const char* TEST_NETWORK_LABEL = "panda";

// Slots 0-2 only ever hold person-entered networks (old firmware writes them
// too), so a set SSID there is usable. Slots 3-7 need bit k of `provisioned`:
// a person-entered password or an explicit open-network choice.
inline bool slotUsable(const char* ssid, uint8_t provisioned, int8_t k) {
  return k >= 0 && k < SLOT_COUNT && ssid && ssid[0] &&
         (k < LEGACY_SLOT_COUNT || (provisioned & (1u << k)));
}

inline int8_t findSsid(const char (*ssid)[SSID_CAP], const char* name) {
  for (int8_t k = 0; k < SLOT_COUNT; ++k)
    if (ssid[k][0] && !strncmp(ssid[k], name, SSID_CAP)) return k;
  return -1;
}

// Places each missing label into the first EMPTY slot >= 3, unprovisioned and
// with an empty password. Never overwrites an occupied slot. Returns #added.
inline int8_t addLabels(char (*ssid)[SSID_CAP], char (*pass)[PASS_CAP], uint8_t& provisioned,
                        const char* const* labels, int8_t count) {
  int8_t added = 0;
  for (int8_t i = 0; i < count; ++i) {
    if (findSsid(ssid, labels[i]) >= 0) continue;
    for (int8_t k = LEGACY_SLOT_COUNT; k < SLOT_COUNT; ++k) {
      if (ssid[k][0]) continue;
      strncpy(ssid[k], labels[i], SSID_CAP - 1); ssid[k][SSID_CAP - 1] = '\0';
      pass[k][0] = '\0';
      provisioned &= static_cast<uint8_t>(~(1u << k));
      ++added;
      break;
    }
  }
  return added;
}

// Fresh device (no stored Wi-Fi): primary empty (setup portal), factory labels
// then the test-network label, none provisioned.
inline void freshDefaults(char (*ssid)[SSID_CAP], char (*pass)[PASS_CAP], uint8_t& provisioned) {
  for (int8_t k = 0; k < SLOT_COUNT; ++k) ssid[k][0] = pass[k][0] = '\0';
  provisioned = 0;
  addLabels(ssid, pass, provisioned, FACTORY_LABELS, FACTORY_LABEL_COUNT);
  addLabels(ssid, pass, provisioned, &TEST_NETWORK_LABEL, 1);
}

// Legacy -> v2 migration, in RAM: keeps slots 0-2 (and their passwords)
// untouched and appends the factory labels in slots 3+ (unprovisioned).
inline void migrateLegacy(char (*ssid)[SSID_CAP], char (*pass)[PASS_CAP], uint8_t& provisioned) {
  for (int8_t k = LEGACY_SLOT_COUNT; k < SLOT_COUNT; ++k) ssid[k][0] = pass[k][0] = '\0';
  provisioned = 0;
  addLabels(ssid, pass, provisioned, FACTORY_LABELS, FACTORY_LABEL_COUNT);
}

// ---- Optional factory default (private internal builds only) --------------
// Public/CI/OTA builds have no default (see mesflow_factory_wifi_default.h). An
// opted-in internal build gives the locally supplied shared password to the 4
// Kimex factory label slots (FACTORY_LABELS, slots 4-7), ONLY on a device whose
// NVS has never held Wi-Fi (no "wifi_ssid" key: first boot after a fresh or
// erased flash). Every intentional clear stores an empty "wifi_ssid", so a
// cleared/reset device is never re-seeded; stored Wi-Fi (incl. a wrong password
// or an absent AP) is never touched. The primary slot stays empty; the normal
// multi-SSID selection (chooseKnownNetwork) and the driver's strongest-AP
// choice per SSID apply.
constexpr const char* FACTORY_DEFAULT_PLACEHOLDER = "REPLACE_WITH_LOCAL_PASSWORD";
constexpr const char* FACTORY_DEFAULT_BUILD_TAG = ".kimex-wifi";

constexpr size_t cstrLen(const char* s) { size_t n = 0; while (s[n]) ++n; return n; }
constexpr bool cstrContains(const char* s, const char* needle) {
  const size_t n = cstrLen(s), m = cstrLen(needle);
  for (size_t i = 0; i + m <= n; ++i) {
    size_t j = 0;
    while (j < m && s[i + j] == needle[j]) ++j;
    if (j == m) return true;
  }
  return false;
}
constexpr bool cstrEndsWith(const char* s, const char* tail) {
  const size_t n = cstrLen(s), m = cstrLen(tail);
  if (m > n) return false;
  for (size_t j = 0; j < m; ++j) if (s[n - m + j] != tail[j]) return false;
  return true;
}
// WPA2 passphrase: 8..63 printable ASCII; never the template placeholder.
constexpr bool factoryDefaultPasswordValid(const char* pw) {
  if (!pw) return false;
  const size_t n = cstrLen(pw);
  if (n < 8 || n > 63) return false;
  for (size_t i = 0; i < n; ++i) if (pw[i] < 0x20 || pw[i] > 0x7E) return false;
  return !cstrContains(pw, FACTORY_DEFAULT_PLACEHOLDER);
}

// Call only for a fresh device, after freshDefaults(). Fills each factory
// label slot (slot >= 3, exact label SSID, not provisioned, empty password);
// returns the mask of slots filled (0 for an invalid password).
inline uint8_t seedFactoryLabels(char (*ssid)[SSID_CAP], char (*pass)[PASS_CAP], uint8_t& provisioned,
                                 const char* password) {
  if (!factoryDefaultPasswordValid(password)) return 0;
  uint8_t changed = 0;
  for (int8_t i = 0; i < FACTORY_LABEL_COUNT; ++i) {
    const int8_t k = findSsid(ssid, FACTORY_LABELS[i]);
    if (k < LEGACY_SLOT_COUNT) continue;
    const uint8_t bit = static_cast<uint8_t>(1u << k);
    if ((provisioned & bit) || pass[k][0]) continue;
    strncpy(pass[k], password, PASS_CAP - 1); pass[k][PASS_CAP - 1] = '\0';
    provisioned |= bit;
    changed |= bit;
  }
  return changed;
}

inline int8_t chooseKnownNetwork(const bool configured[SLOT_COUNT], const int32_t strongestRssi[SLOT_COUNT]) {
  for (int8_t i = 0; i < SLOT_COUNT; ++i)
    if (configured[i] && strongestRssi[i] >= GOOD_RSSI_DBM) return i;
  int8_t best = -1;
  for (int8_t i = 0; i < SLOT_COUNT; ++i)
    if (configured[i] && strongestRssi[i] > -127 &&
        (best < 0 || strongestRssi[i] > strongestRssi[best])) best = i;
  return best;
}

inline int8_t nextConfiguredNetwork(const bool configured[SLOT_COUNT], int8_t current) {
  if (current < 0 || current >= SLOT_COUNT) current = 0;
  for (int8_t step = 1; step <= SLOT_COUNT; ++step) {
    const int8_t candidate = static_cast<int8_t>((current + step) % SLOT_COUNT);
    if (configured[candidate]) return candidate;
  }
  return -1;
}

}  // namespace mfwifi
