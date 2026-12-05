#include "mesflow_wifi_failover_policy.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

using namespace mfwifi;

static char ss[SLOT_COUNT][SSID_CAP];
static char pp[SLOT_COUNT][PASS_CAP];

static void setRow(int k, const char* s, const char* p) {
  strcpy(ss[k], s);
  strcpy(pp[k], p);
}

int main() {
  static_assert(SLOT_COUNT >= 5, "at least five network slots");
  static_assert(SLOT_COUNT <= 8, "provisioned mask is 8 bits");

  // --- Failover choice across all slots (unchanged rules, more slots). ---
  bool all[SLOT_COUNT] = {true, true, true, true, true, true, true, true};
  int32_t goodPriority[SLOT_COUNT] = {-65, -48, -35, -40, -127, -127, -127, -127};
  assert(chooseKnownNetwork(all, goodPriority) == 0);
  int32_t strongest[SLOT_COUNT] = {-92, -75, -71, -127, -127, -73, -127, -127};
  assert(chooseKnownNetwork(all, strongest) == 2);
  int32_t onlyHigh[SLOT_COUNT] = {-127, -127, -127, -127, -127, -127, -60, -127};
  assert(chooseKnownNetwork(all, onlyHigh) == 6);
  int32_t noneVisible[SLOT_COUNT] = {-127, -127, -127, -127, -127, -127, -127, -127};
  assert(chooseKnownNetwork(all, noneVisible) == -1);

  // 4+ configured profiles: a visible but unprovisioned slot is never chosen.
  bool sparse[SLOT_COUNT] = {true, false, true, true, false, true, true, false};
  int32_t unprovisionedStrongest[SLOT_COUNT] = {-127, -30, -127, -127, -20, -85, -127, -127};
  assert(chooseKnownNetwork(sparse, unprovisionedStrongest) == 5);
  assert(nextConfiguredNetwork(sparse, 0) == 2);
  assert(nextConfiguredNetwork(sparse, 3) == 5);
  assert(nextConfiguredNetwork(sparse, 6) == 0);   // wraps around all 8 slots
  assert(nextConfiguredNetwork(sparse, 99) == 2);  // out-of-range current -> from 0
  bool empty[SLOT_COUNT] = {};
  assert(chooseKnownNetwork(empty, strongest) == -1);
  assert(nextConfiguredNetwork(empty, 0) == -1);

  // --- Fresh device: labels only, no password anywhere, nothing usable. ---
  uint8_t prov = 0xFF;
  freshDefaults(ss, pp, prov);
  assert(prov == 0);
  assert(ss[0][0] == '\0');  // primary empty -> setup portal
  assert(!strcmp(ss[3], "KIMEXVN-OFFICE") && !strcmp(ss[4], "KIMEX VN"));
  assert(!strcmp(ss[5], "Kimex - Viet Nam") && !strcmp(ss[6], "KIMEX-FACTORY"));
  assert(!strcmp(ss[7], TEST_NETWORK_LABEL));
  assert(ss[1][0] == '\0' && ss[2][0] == '\0');  // labels never in legacy slots
  for (int k = 0; k < SLOT_COUNT; ++k) {
    assert(pp[k][0] == '\0');
    assert(!slotUsable(ss[k], prov, k));  // unprovisioned labels are skipped
  }

  // --- Legacy 3-slot migration (Máy 2 shape): slots 0-2 kept byte-exact. ---
  memset(ss, 0, sizeof(ss)); memset(pp, 0, sizeof(pp));
  setRow(0, "fixture-primary", "fixture-pass-1");
  setRow(1, "fixture-fallback", "fixture-pass-2");
  setRow(5, "stale-junk", "stale-pass");  // pre-v2 keys never existed; must be cleared
  prov = 0xFF;
  migrateLegacy(ss, pp, prov);
  assert(!strcmp(ss[0], "fixture-primary") && !strcmp(pp[0], "fixture-pass-1"));
  assert(!strcmp(ss[1], "fixture-fallback") && !strcmp(pp[1], "fixture-pass-2"));
  assert(ss[2][0] == '\0' && pp[2][0] == '\0');
  assert(!strcmp(ss[3], "KIMEXVN-OFFICE") && !strcmp(ss[6], "KIMEX-FACTORY"));
  assert(ss[7][0] == '\0');  // test label is only a fresh-device default
  assert(prov == 0);
  assert(slotUsable(ss[0], prov, 0) && slotUsable(ss[1], prov, 1));
  assert(!slotUsable(ss[2], prov, 2));
  for (int k = 3; k < SLOT_COUNT; ++k) assert(!slotUsable(ss[k], prov, k) && pp[k][0] == '\0');

  // A label already configured by a person (with its password) is not duplicated.
  memset(ss, 0, sizeof(ss)); memset(pp, 0, sizeof(pp));
  setRow(0, "KIMEX VN", "fixture-entered");
  setRow(1, "a", "x"); setRow(2, "b", "y");
  migrateLegacy(ss, pp, prov);
  assert(findSsid(ss, "KIMEX VN") == 0 && !strcmp(pp[0], "fixture-entered"));
  assert(!strcmp(ss[3], "KIMEXVN-OFFICE") && !strcmp(ss[4], "Kimex - Viet Nam") && !strcmp(ss[5], "KIMEX-FACTORY"));
  assert(ss[6][0] == '\0' && ss[7][0] == '\0');
  // Idempotent: running the label step again adds nothing.
  assert(addLabels(ss, pp, prov, FACTORY_LABELS, FACTORY_LABEL_COUNT) == 0);

  // --- Provisioning a label slot (password entered locally) makes it usable. ---
  prov |= static_cast<uint8_t>(1u << 4);
  assert(slotUsable(ss[4], prov, 4));
  assert(!slotUsable(ss[3], prov, 3));
  assert(!slotUsable(ss[4], prov, SLOT_COUNT));
  assert(!slotUsable(ss[4], prov, -1));

  // Labels never overwrite an occupied slot even when slots 3+ are full.
  memset(ss, 0, sizeof(ss)); memset(pp, 0, sizeof(pp));
  for (int k = 0; k < SLOT_COUNT; ++k) { snprintf(ss[k], SSID_CAP, "user-%d", k); strcpy(pp[k], "fixture-pw"); }
  prov = 0xF8;
  assert(addLabels(ss, pp, prov, FACTORY_LABELS, FACTORY_LABEL_COUNT) == 0);
  for (int k = 0; k < SLOT_COUNT; ++k) assert(!strcmp(pp[k], "fixture-pw"));
  assert(prov == 0xF8);

  // --- Optional internal factory default (synthetic dummy password only). ---
  static_assert(factoryDefaultPasswordValid("dummy-test-pass-0000"), "dummy is valid");
  static_assert(!factoryDefaultPasswordValid(FACTORY_DEFAULT_PLACEHOLDER), "placeholder refused");
  static_assert(!factoryDefaultPasswordValid("x-REPLACE_WITH_LOCAL_PASSWORD-x"), "placeholder refused");
  static_assert(!factoryDefaultPasswordValid("short7c"), "< 8 refused");
  static_assert(!factoryDefaultPasswordValid(
      "1234567890123456789012345678901234567890123456789012345678901234"), "64 refused (hex PSK form)");
  static_assert(!factoryDefaultPasswordValid("tab\tinside-pass"), "control char refused");
  static_assert(!factoryDefaultPasswordValid(nullptr), "null refused");
  static_assert(cstrEndsWith("20261128.0007.gabc.kimex-wifi", FACTORY_DEFAULT_BUILD_TAG), "tag");
  static_assert(!cstrEndsWith("20261128.0007.gabc", FACTORY_DEFAULT_BUILD_TAG), "no tag");
  const char* DUMMY = "dummy-test-pass-0000";

  // Fresh device: the 4 labels get the default; primary and test label do not.
  freshDefaults(ss, pp, prov);
  assert(applyFactoryDefault(ss, pp, prov, DUMMY) == 0x78);
  assert(prov == 0x78);
  for (int k = 3; k <= 6; ++k) assert(!strcmp(pp[k], DUMMY) && slotUsable(ss[k], prov, k));
  assert(pp[0][0] == '\0' && pp[7][0] == '\0' && !slotUsable(ss[7], prov, 7));
  // Idempotent: a second pass changes nothing.
  assert(applyFactoryDefault(ss, pp, prov, DUMMY) == 0 && prov == 0x78);

  // Invalid/placeholder password: nothing applied.
  freshDefaults(ss, pp, prov);
  assert(applyFactoryDefault(ss, pp, prov, FACTORY_DEFAULT_PLACEHOLDER) == 0 && prov == 0);
  assert(applyFactoryDefault(ss, pp, prov, "short") == 0 && prov == 0);
  assert(applyFactoryDefault(ss, pp, prov, nullptr) == 0 && prov == 0);

  // Legacy migrated device: slots 0-2 untouched, labels filled.
  memset(ss, 0, sizeof(ss)); memset(pp, 0, sizeof(pp));
  setRow(0, "fixture-primary", "fixture-pass-1"); setRow(1, "KIMEX VN", "fixture-person");
  prov = 0;
  migrateLegacy(ss, pp, prov);
  const uint8_t legacyChanged = applyFactoryDefault(ss, pp, prov, DUMMY);
  assert(!strcmp(pp[0], "fixture-pass-1") && !strcmp(pp[1], "fixture-person"));  // label in slot 1 is the person's
  assert(findSsid(ss, "KIMEX VN") == 1);
  assert(legacyChanged == (prov & 0xF8) && legacyChanged != 0);
  for (int k = 3; k < SLOT_COUNT; ++k)
    if (legacyChanged & (1u << k)) assert(!strcmp(pp[k], DUMMY));

  // Person choices win: provisioned password, open network, cleared, renamed.
  freshDefaults(ss, pp, prov);
  strcpy(pp[3], "fixture-own-pw"); prov |= 1u << 3;   // KIMEXVN-OFFICE: person password
  prov |= 1u << 4;                                    // KIMEX VN: explicit open choice
  ss[5][0] = '\0';                                    // Kimex - Viet Nam: cleared by a person
  strcpy(ss[6], "fixture-renamed");                   // KIMEX-FACTORY slot reused
  assert(applyFactoryDefault(ss, pp, prov, DUMMY) == 0);
  assert(!strcmp(pp[3], "fixture-own-pw") && pp[4][0] == '\0' && pp[5][0] == '\0' && pp[6][0] == '\0');
  // An unprovisioned slot with a stray password is not overwritten either.
  freshDefaults(ss, pp, prov);
  strcpy(pp[6], "fixture-stray");
  assert(applyFactoryDefault(ss, pp, prov, DUMMY) == 0x38 && !strcmp(pp[6], "fixture-stray"));

  puts("wifi failover policy (8 slots, labels, legacy migration, factory default): PASS");
}
