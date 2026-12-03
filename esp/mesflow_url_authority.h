#pragma once
// Strict URL authority parser shared by EVERY kiosk URL check (server policy,
// credential labels, Agent pairing, data/Agent origins, the transport gate).
//
// #63 review: the old helpers ended the host at '?' or '#', while Arduino's
// HTTPClient takes everything up to the first '/' as the authority and strips
// userinfo at '@'. "https://good.example?@evil.example/" was therefore checked
// as good.example but connected to evil.example. This parser accepts only
// authorities on which both readings agree:
//   scheme  "http" | "https" (any case)
//   host    [A-Za-z0-9.-]+ (lower-cased; no userinfo, IPv6 literal, '%', '\\',
//           '?', '#', whitespace or any other byte)
//   port    optional ":" 1..65535, decimal, no leading zero
// The authority ends at the first '/' or at the end of the string, exactly
// where HTTPClient ends it. Host tests: tests/host/test_url_authority.cpp.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace mfurl {

constexpr size_t kHostCap = 128;

struct Authority {
  bool https = false;
  char host[kHostCap] = "";
  uint16_t port = 0;           // effective port (default 80 / 443 applied)
  bool explicitPort = false;
  const char* rest = "";       // path/query after the authority ("" or starts with '/')
};

inline bool parse(const char* url, Authority& a) {
  a = Authority{};
  if (!url) return false;
  size_t schemeLen = 0;
  if ((url[0] | 0x20) == 'h' && (url[1] | 0x20) == 't' && (url[2] | 0x20) == 't' && (url[3] | 0x20) == 'p') {
    if (url[4] == ':' ) { schemeLen = 4; a.https = false; }
    else if ((url[4] | 0x20) == 's' && url[5] == ':') { schemeLen = 5; a.https = true; }
  }
  if (!schemeLen || url[schemeLen] != ':' || url[schemeLen + 1] != '/' || url[schemeLen + 2] != '/') return false;
  const char* h = url + schemeLen + 3;
  const char* end = h;
  while (*end && *end != '/') ++end;           // HTTPClient: authority ends at the first '/'
  const char* colon = nullptr;
  size_t hostLen = 0;
  for (const char* q = h; q < end; ++q) {
    const char c = *q;
    if (c == ':') { if (colon) return false; colon = q; continue; }
    if (colon) { if (c < '0' || c > '9') return false; continue; }
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
    if (!ok) return false;                     // '@', '?', '#', '\\', '[', '%', space, controls, 8-bit
    ++hostLen;
  }
  if (hostLen == 0 || hostLen >= kHostCap) return false;
  if (h[0] == '.' || h[0] == '-' || h[hostLen - 1] == '.' || h[hostLen - 1] == '-') return false;
  for (size_t i = 0; i < hostLen; ++i) {
    char c = h[i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    a.host[i] = c;
  }
  a.host[hostLen] = '\0';
  if (colon) {
    const size_t digits = static_cast<size_t>(end - colon - 1);
    if (digits == 0 || digits > 5 || colon[1] == '0') return false;
    uint32_t p = 0;
    for (const char* q = colon + 1; q < end; ++q) p = p * 10 + static_cast<uint32_t>(*q - '0');
    if (p == 0 || p > 65535) return false;
    a.port = static_cast<uint16_t>(p);
    a.explicitPort = true;
  } else {
    a.port = a.https ? 443 : 80;
  }
  for (const char* q = end; *q; ++q)           // path: no whitespace / control bytes
    if (static_cast<unsigned char>(*q) <= 0x20 || *q == 0x7F) return false;
  a.rest = end;
  return true;
}

// Same scheme, host and effective port.
inline bool sameOrigin(const Authority& x, const Authority& y) {
  return x.https == y.https && x.port == y.port && strcmp(x.host, y.host) == 0;
}

// Canonical "scheme://host[:port]" (lower case; the port only when it is not
// the scheme's default), so equal origins always format identically.
inline bool formatOrigin(const Authority& a, char* out, size_t cap) {
  if (!out || cap == 0) return false;
  char port[8] = "";
  if (a.port != (a.https ? 443 : 80)) {
    unsigned v = a.port; char tmp[6]; int n = 0;
    do { tmp[n++] = static_cast<char>('0' + v % 10); v /= 10; } while (v && n < 5);
    port[0] = ':';
    for (int i = 0; i < n; ++i) port[1 + i] = tmp[n - 1 - i];
    port[1 + n] = '\0';
  }
  const char* scheme = a.https ? "https://" : "http://";
  const size_t need = strlen(scheme) + strlen(a.host) + strlen(port);
  if (need + 1 > cap) { out[0] = '\0'; return false; }
  strcpy(out, scheme); strcat(out, a.host); strcat(out, port);
  return true;
}

}  // namespace mfurl
