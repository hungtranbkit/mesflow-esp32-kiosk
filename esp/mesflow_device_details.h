#pragma once
// Kiosk-management device details carried by the EXISTING authenticated
// heartbeat (POST <SERVER_BASE>/api/station/heartbeat, X-Kiosk-Token), contract
// `device_details_version` 1. Pure helpers, host tested in
// tests/host/test_device_details.cpp.
//
// Rules: only the connected network's name (never a password or scan list),
// identifiers the kiosk already shows on its maintenance page, and the origin
// the request itself goes to. Every string is bounded and sanitised here; the
// whole set is optional and dropped for a beat that would not fit the bounded
// heartbeat buffer, so the heartbeat itself never fails because of it.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "mesflow_ota_policy.h"

namespace mfdetails {

constexpr int kVersion = 1;
constexpr size_t kSsidMaxBytes = 32;      // IEEE 802.11 SSID limit
constexpr size_t kSsidCap = kSsidMaxBytes + 1;
constexpr size_t kOriginCap = 200;

// The keys this contract adds to the heartbeat. Fields the heartbeat already
// carried (wifi_rssi, ip, device_id, device_name, firmware_version,
// firmware_build, uptime_seconds, boot_id, boot_reason) are reused, not repeated.
static const char* const kAddedKeys[] = {
    "device_details_version", "wifi_ssid", "mac_address", "device_uuid",
    "server_origin", "boot_count", "reset_reason", "abnormal_boot_streak",
};
constexpr size_t kAddedKeyCount = sizeof(kAddedKeys) / sizeof(kAddedKeys[0]);

// Copy an SSID (raw bytes, not necessarily text) as valid, printable UTF-8 of at
// most kSsidMaxBytes bytes. Control bytes, DEL and every byte of an invalid or
// truncated UTF-8 sequence become '?'. Returns the output length.
inline size_t sanitizeSsid(const char* in, size_t inLen, char* out, size_t cap) {
  if (!out || cap == 0) return 0;
  size_t o = 0;
  if (!in) { out[0] = '\0'; return 0; }
  if (inLen > kSsidMaxBytes) inLen = kSsidMaxBytes;
  size_t i = 0;
  while (i < inLen && o + 1 < cap) {
    const uint8_t c = static_cast<uint8_t>(in[i]);
    if (c == 0) break;
    if (c < 0x20 || c == 0x7F) { out[o++] = '?'; ++i; continue; }
    if (c < 0x80) { out[o++] = static_cast<char>(c); ++i; continue; }
    size_t n = 0; uint32_t cp = 0;
    if (c >= 0xC2 && c <= 0xDF) { n = 2; cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { n = 3; cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { n = 4; cp = c & 0x07; }
    bool ok = n != 0 && i + n <= inLen;
    for (size_t k = 1; ok && k < n; ++k) {
      const uint8_t cc = static_cast<uint8_t>(in[i + k]);
      if ((cc & 0xC0) != 0x80) ok = false; else cp = (cp << 6) | (cc & 0x3F);
    }
    // reject overlongs, surrogates, > U+10FFFF and C1 controls
    if (ok && ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
               (cp >= 0xD800 && cp <= 0xDFFF) || (cp >= 0x80 && cp <= 0x9F))) ok = false;
    if (!ok) { out[o++] = '?'; ++i; continue; }
    if (o + n >= cap) break;           // never cut a character in half
    memcpy(out + o, in + i, n); o += n; i += n;
  }
  out[o] = '\0';
  return o;
}

// "https://host[:port]" (lower case) of the server the heartbeat is sent to.
// False for anything without a scheme/host or with userinfo.
inline bool serverOrigin(const char* serverBase, char* out, size_t cap) {
  if (!mfota::originOf(serverBase, out, cap)) { if (out && cap) out[0] = '\0'; return false; }
  return strncmp(out, "https://", 8) == 0 || strncmp(out, "http://", 7) == 0;
}

}  // namespace mfdetails
