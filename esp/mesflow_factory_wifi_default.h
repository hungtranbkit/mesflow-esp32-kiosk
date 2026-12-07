#pragma once
// Optional factory Wi-Fi default for INTERNAL Kimex builds only: the shared
// password is given to the 4 Kimex factory SSID slots (mfwifi::FACTORY_LABELS)
// on a device whose NVS has never held Wi-Fi; stored Wi-Fi is never changed
// (mesflow_app.cpp, loadDeviceConfig / persistSeededWifiDefault).
//
// Public builds (the default, CI, OTA releases): MESFLOW_FACTORY_WIFI_DEFAULT
// is not defined, wifi_defaults.local.h is never included even if it exists
// on disk, and no password is compiled in.
//
// Internal build: scripts/build-ota-release.sh --serial-profile <id> (huge_app)
// or --private-usb-profile <id> (A/B, fresh USB flash) with
// MESFLOW_INTERNAL_WIFI_DEFAULT=1 defines MESFLOW_FACTORY_WIFI_DEFAULT=1 and
// tags the build id. The operator supplies esp/wifi_defaults.local.h
// (git-ignored; template: esp/wifi_defaults.local.h.template). Any missing or
// invalid value stops the compile (fail-closed). The password is readable in
// plain text from such a binary: see docs/FACTORY_WIFI_PROVISIONING.md.
#include "mesflow_wifi_failover_policy.h"

#if defined(MESFLOW_FACTORY_WIFI_DEFAULT) && MESFLOW_FACTORY_WIFI_DEFAULT
#if !defined(__has_include)
#error "MESFLOW_FACTORY_WIFI_DEFAULT needs __has_include"
#elif !__has_include("wifi_defaults.local.h")
#error "MESFLOW_FACTORY_WIFI_DEFAULT=1 but esp/wifi_defaults.local.h is missing (copy the .template locally)"
#else
#include "wifi_defaults.local.h"
#endif
#ifndef MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD
#error "wifi_defaults.local.h must define MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD"
#endif
#ifndef MESFLOW_BUILD_ID
#error "an internal factory-default build must carry a tagged MESFLOW_BUILD_ID (use scripts/build-ota-release.sh)"
#endif
static_assert(mfwifi::factoryDefaultPasswordValid(MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD),
              "MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD must be 8..63 printable ASCII and not the placeholder");
static_assert(mfwifi::cstrEndsWith(MESFLOW_BUILD_ID, mfwifi::FACTORY_DEFAULT_BUILD_TAG),
              "an internal factory-default build id must end with .kimex-wifi");
#define MESFLOW_HAS_FACTORY_WIFI_DEFAULT 1
static const char* const FACTORY_WIFI_DEFAULT_PASSWORD = MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD;
// Lets the release tooling refuse this binary for OTA/shared distribution.
// Referenced from the boot log (FACTORY_WIFI_DEFAULT_NOTICE) so the linker's
// --gc-sections keeps it; scripts/build-ota-release.sh asserts it is present.
extern "C" __attribute__((used)) const char MESFLOW_PRIVATE_BUILD_MARKER[] =
    "MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT:do-not-distribute";
static const char* const FACTORY_WIFI_DEFAULT_NOTICE = MESFLOW_PRIVATE_BUILD_MARKER;
#else
#define MESFLOW_HAS_FACTORY_WIFI_DEFAULT 0
static const char* const FACTORY_WIFI_DEFAULT_PASSWORD = nullptr;
static const char* const FACTORY_WIFI_DEFAULT_NOTICE = "";
#endif
