// QR diagnostic ring: what the scanner actually sent, safe to show an operator.
//
// RAM only (never NVS, LittleFS, journal or telemetry), bounded to CAPACITY
// frames, lost on reboot. Badge IDs are always masked to their last 2 chars.
// Anything that looks like a credential (token/password/secret/Wi-Fi QR) is
// never stored. A full non-sensitive operation QR is kept only so the explicit
// local debug view can show it; the normal view shows the masked preview.
// Pure logic, host-tested.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace mfqrdiag {

constexpr uint8_t CAPACITY = 8;
constexpr size_t TEXT = 40;          // LCD line budget incl. NUL
constexpr uint32_t IDLE_EXIT_MS = 120000;

enum class Validity : uint8_t {
  OK = 0,       // a well-formed WF|EMP| / WF|OPID| / WF|OP| QR
  EMPTY,        // only terminators
  TOO_SHORT,    // WF| prefix with no id, or under 6 data bytes
  TRUNCATED,    // longer than the frame buffer: never dispatched
  BAD_BYTES,    // NUL / control bytes inside the payload
  MALFORMED,    // WF| prefix but wrong structure (e.g. OPID not numeric)
  NOT_MESFLOW,  // no WF| prefix (another barcode, a URL, ...)
  SECRET,       // looks like a credential: content not stored
};

inline const char* validityName(Validity v) {
  switch (v) {
    case Validity::OK: return "OK";
    case Validity::EMPTY: return "EMPTY";
    case Validity::TOO_SHORT: return "TOO_SHORT";
    case Validity::TRUNCATED: return "TRUNCATED";
    case Validity::BAD_BYTES: return "BAD_BYTES";
    case Validity::MALFORMED: return "MALFORMED";
    case Validity::NOT_MESFLOW: return "NOT_MESFLOW";
    case Validity::SECRET: return "SECRET_HIDDEN";
  }
  return "?";
}

struct Entry {
  uint32_t seq = 0;          // 0 = empty slot
  uint32_t atMs = 0;
  uint16_t bytes = 0;        // observed on the wire (incl. terminators/overflow)
  uint16_t dataBytes = 0;    // payload after stripping trailing CR/LF
  bool cr = false, lf = false;
  bool truncated = false;
  uint8_t nonAscii = 0;      // bytes >= 0x80 (UTF-8 multibyte)
  uint8_t controls = 0;      // NUL / control bytes inside the payload
  bool employee = false;
  Validity validity = Validity::EMPTY;
  char masked[TEXT] = {};    // always safe to show
  char full[TEXT] = {};      // debug view only; empty for badges/secrets/other
  char frameReason[12] = {}; // why the frame ended (CR, LF, IDLE...)
  bool diagOnly = false;     // captured while the diagnostic screen was open (not dispatched)
  bool finished = false;
  char result[14] = {};      // workflow result name (SUCCESS, NOT_FOUND, DUPLICATE...)
  int http = 0;
  uint32_t lookupMs = 0;
};

inline bool ieq(uint8_t a, char b) {
  if (a >= 'A' && a <= 'Z') a = static_cast<uint8_t>(a + 32);
  return a == static_cast<uint8_t>(b);
}

inline bool containsNoCase(const uint8_t* s, size_t n, const char* needle) {
  const size_t m = std::strlen(needle);
  for (size_t i = 0; i + m <= n; ++i) {
    size_t j = 0;
    while (j < m && ieq(s[i + j], needle[j])) ++j;
    if (j == m) return true;
  }
  return false;
}

inline bool looksSecret(const uint8_t* s, size_t n) {
  static const char* const words[] = {"token", "password", "passwd", "secret", "apikey",
                                      "api_key", "bearer", "wifi:", "psk", "kiosk_token"};
  for (const char* w : words) if (containsNoCase(s, n, w)) return true;
  return false;
}

// Printable ASCII is kept; anything else becomes '.' (control) or '~' (UTF-8).
inline void printable(const uint8_t* s, size_t n, char* out, size_t cap) {
  size_t o = 0;
  const size_t keep = n > cap - 1 ? cap - 4 : n;   // room for "+.."
  for (size_t i = 0; i < keep && o + 1 < cap; ++i) {
    const uint8_t c = s[i];
    out[o++] = (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : (c >= 0x80 ? '~' : '.');
  }
  if (keep < n && o + 3 < cap) { out[o++] = '+'; out[o++] = '.'; out[o++] = '.'; }
  out[o] = '\0';
}

// Builds a ring entry from the raw frame. `stored` bytes are in the buffer
// (at most the frame capacity); `observed` counts everything that arrived.
inline Entry inspect(const uint8_t* frame, size_t stored, uint32_t observed, bool overflow,
                     const char* frameReason, uint32_t now) {
  Entry e;
  e.atMs = now;
  e.bytes = observed > 0xFFFF ? 0xFFFF : static_cast<uint16_t>(observed);
  e.truncated = overflow;
  std::snprintf(e.frameReason, sizeof(e.frameReason), "%s", frameReason ? frameReason : "");
  size_t n = frame ? stored : 0;
  while (n && (frame[n - 1] == '\r' || frame[n - 1] == '\n')) {
    if (frame[n - 1] == '\r') e.cr = true; else e.lf = true;
    --n;
  }
  e.dataBytes = static_cast<uint16_t>(n);
  for (size_t i = 0; i < n; ++i) {
    if (frame[i] >= 0x80) { if (e.nonAscii < 255) ++e.nonAscii; }
    else if (frame[i] < 0x20 || frame[i] == 0x7F) { if (e.controls < 255) ++e.controls; }
  }
  auto starts = [&](const char* p) {
    const size_t m = std::strlen(p);
    return n >= m && std::memcmp(frame, p, m) == 0;
  };
  e.employee = starts("WF|EMP|");

  if (n && looksSecret(frame, n)) {
    e.validity = Validity::SECRET;
    std::snprintf(e.masked, sizeof(e.masked), "[NỘI DUNG BẢO MẬT %u B]", static_cast<unsigned>(n));
    return e;
  }
  if (overflow) e.validity = Validity::TRUNCATED;
  else if (!n) e.validity = Validity::EMPTY;
  else if (e.controls) e.validity = Validity::BAD_BYTES;
  else if (e.employee) e.validity = n > 7 ? Validity::OK : Validity::TOO_SHORT;
  else if (starts("WF|OPID|")) {
    bool numeric = n > 8;
    for (size_t i = 8; i < n; ++i) numeric = numeric && frame[i] >= '0' && frame[i] <= '9';
    e.validity = n == 8 ? Validity::TOO_SHORT : (numeric && n - 8 <= 7 ? Validity::OK : Validity::MALFORMED);
  } else if (starts("WF|OP|")) {
    e.validity = n > 6 ? Validity::OK : Validity::TOO_SHORT;
  } else if (starts("WF|")) {
    e.validity = n <= 3 ? Validity::TOO_SHORT : Validity::MALFORMED;
  } else {
    e.validity = n < 6 ? Validity::TOO_SHORT : Validity::NOT_MESFLOW;
  }

  if (e.employee) {
    // Badge: never stored beyond the last 2 id characters, not even for debug.
    const size_t id = n > 7 ? n - 7 : 0;
    if (id > 2) std::snprintf(e.masked, sizeof(e.masked), "WF|EMP|**%.2s", reinterpret_cast<const char*>(frame + n - 2));
    else std::snprintf(e.masked, sizeof(e.masked), "WF|EMP|**");
    return e;
  }
  if (starts("WF|OP")) {
    // Operation QR: not personal data. Normal view shows the prefix and tail,
    // the debug view the whole printable text.
    printable(frame, n, e.full, sizeof(e.full));
    // Never the whole payload outside debug, however short: prefix, "**" and
    // at most the last 6 chars (the operation code tail used to tell labels apart).
    const size_t prefix = starts("WF|OPID|") ? 8 : 6;
    const size_t rest = n > prefix ? n - prefix : 0;
    const size_t tailLen = rest <= 4 ? 0 : (rest / 2 < 6 ? rest / 2 : 6);
    char head[12], tail[10];
    printable(frame, prefix, head, sizeof(head));
    printable(frame + n - tailLen, tailLen, tail, sizeof(tail));
    std::snprintf(e.masked, sizeof(e.masked), "%s**%s", head, tailLen ? tail : "");
    return e;
  }
  // Unknown content may be anything (URL, personal barcode): length/class only.
  std::snprintf(e.masked, sizeof(e.masked), "[KHÁC %u B]", static_cast<unsigned>(n));
  return e;
}

class Ring {
 public:
  uint32_t record(Entry e) {
    e.seq = ++seq_;
    slots_[head_] = e;
    head_ = static_cast<uint8_t>((head_ + 1) % CAPACITY);
    if (count_ < CAPACITY) ++count_;
    return e.seq;
  }
  // Attach the workflow outcome to the entry `seq` (if it is still in the ring).
  void finish(uint32_t seq, const char* result, int http, uint32_t lookupMs, bool diagOnly) {
    for (Entry& e : slots_) {
      if (e.seq != seq || !seq) continue;
      std::snprintf(e.result, sizeof(e.result), "%s", result ? result : "");
      e.http = http; e.lookupMs = lookupMs; e.diagOnly = diagOnly; e.finished = true;
    }
  }
  uint8_t count() const { return count_; }
  // age 0 = newest
  const Entry* at(uint8_t age) const {
    if (age >= count_) return nullptr;
    return &slots_[(head_ + CAPACITY - 1 - age) % CAPACITY];
  }
  void clear() { *this = Ring(); }
 private:
  Entry slots_[CAPACITY];
  uint8_t head_ = 0, count_ = 0;
  uint32_t seq_ = 0;
};

// The diagnostic screen: temporary, local, read-only.
struct Screen {
  bool active = false;
  bool debug = false;      // full operation QR; always off when (re)opened
  uint8_t age = 0;
  uint32_t lastActivity = 0;

  void open(uint32_t now) { active = true; debug = false; age = 0; lastActivity = now; }
  void close() { active = false; debug = false; age = 0; }
  bool idleExpired(uint32_t now) const { return active && now - lastActivity >= IDLE_EXIT_MS; }
  // Returns false when the key closes the screen.
  bool key(char k, uint8_t ringCount, uint32_t now) {
    lastActivity = now;
    if (k == '#' || k == '*') { close(); return false; }
    if (k == '1' && age + 1 < ringCount) ++age;      // older
    else if (k == '3' && age > 0) --age;             // newer
    else if (k == '0') debug = !debug;               // explicit local debug toggle
    return true;
  }
};

}  // namespace mfqrdiag
