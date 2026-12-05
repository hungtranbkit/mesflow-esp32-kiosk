#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <climits>

namespace mfoc {
constexpr uint32_t LEGACY_MAGIC = 0x4D464F46;
constexpr uint32_t CACHE_MAGIC = 0x4D464F32; // MFO2; only operations change format.
constexpr int NOT_FOUND = -1;
constexpr int AMBIGUOUS = -2;

// Frozen v1 disk layout. Sessions, events and their checksums remain v1 too.
struct LegacyOperation {
  uint32_t magic = LEGACY_MAGIC;
  char qr[96] = "";
  char name[72] = "";
  char po[40] = "";
  char part[40] = "";
  char station[32] = "";
  uint32_t cachedEpoch = 0;
  uint32_t checksum = 0;
};
struct Operation {
  uint32_t magic = CACHE_MAGIC;
  char qr[96] = "";
  char name[72] = "";
  char po[40] = "";
  char part[40] = "";
  char station[32] = "";
  uint32_t cachedEpoch = 0;
  int32_t operationId = 0;
  char code[96] = "";
  uint32_t ambiguousAliases = 0; // bit 0: stored QR; bit 1: code QR; bit 2: ASCII projection
  uint32_t checksum = 0;
};
static_assert(sizeof(LegacyOperation) == 292, "v1 cache ABI changed");
static_assert(offsetof(Operation, operationId) == offsetof(LegacyOperation, checksum),
              "migration prefix changed");

// Identity strings must never turn into a different valid QR by truncation.
template<size_t N> bool copyIdentity(char (&dst)[N], const char* src) {
  dst[0] = '\0';
  if (!src || std::strlen(src) >= N) return false;
  std::strcpy(dst, src);
  return true;
}

inline int operationId(const char* qr) {
  if (!qr || std::strncmp(qr, "WF|OPID|", 8)) return 0;
  const char* p = qr + 8;
  if (!*p) return 0;
  int id = 0;
  for (; *p; ++p) {
    if (*p < '0' || *p > '9' || id > (INT32_MAX - (*p - '0')) / 10) return 0;
    id = id * 10 + (*p - '0');
  }
  return id;
}
inline bool legacyQr(const char* qr) {
  return qr && !std::strncmp(qr, "WF|OP|", 6) && qr[6];
}
// The server compares QR and code case-insensitively (upper()); so do we.
inline char foldAscii(char c) { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c; }
inline bool equalsFold(const char* a, const char* b) {
  if (!a || !b) return false;
  for (; *a && *b; ++a, ++b)
    if (foldAscii(*a) != foldAscii(*b)) return false;
  return !*a && !*b;
}
inline bool printableAscii(const char* s) {
  if (!s) return false;
  for (; *s; ++s) {
    const unsigned char c = static_cast<unsigned char>(*s);
    if (c < 0x20 || c > 0x7e) return false;
  }
  return true;
}
// Could the server's upper(a) == upper(b) hold? Sound over-approximation for
// ANY locale whose upper() keeps ASCII in ASCII (not Turkish): ASCII letters
// fold; each maximal run of non-ASCII bytes is a wildcard that the server's
// upper() may turn into ANY text (ASCII, longer, shorter, empty -- e.g.
// 'ı'->'I', 'ǰ'->'J̌', 'ß'->'SS'). Equal iff the two wildcard patterns share an
// instance (product of two glob automata). Used ONLY for collision
// evidence, where "maybe" fails closed (AMBIGUOUS -> the server decides);
// matching never uses it. Pure-ASCII pairs take the exact fast path.
constexpr int kWildcard = 0x100;
template<size_t N> size_t foldTokens(const char* s, int16_t (&t)[N]) {
  size_t n = 0;
  while (*s && n < N) {
    const unsigned char c = static_cast<unsigned char>(*s);
    if (c < 0x80) { t[n++] = static_cast<int16_t>(foldAscii(*s)); ++s; continue; }
    t[n++] = kWildcard;
    while (static_cast<unsigned char>(*s) >= 0x80) ++s;
  }
  return *s ? N + 1 : n;  // N + 1 = did not fit
}
inline bool mayFoldEqual(const char* a, const char* b) {
  if (!a || !b) return false;
  // Common literal prefix in one pass: an ASCII mismatch before any
  // non-ASCII byte decides "no"; two ASCII-only strings decide here.
  for (;; ++a, ++b) {
    const unsigned char ca = static_cast<unsigned char>(*a), cb = static_cast<unsigned char>(*b);
    if (ca >= 0x80 || cb >= 0x80) break;
    if (!ca || !cb) return !ca && !cb;
    if (foldAscii(*a) != foldAscii(*b)) return false;
  }
  int16_t ta[100], tb[100];
  const size_t n = foldTokens(a, ta), m = foldTokens(b, tb);
  if (n > 100 || m > 100) return true;  // cannot decide -> fail closed
  // Cheap filters: literal prefix and suffix up to the first wildcard.
  for (size_t i = 0; i < n && i < m && ta[i] != kWildcard && tb[i] != kWildcard; ++i)
    if (ta[i] != tb[i]) return false;
  for (size_t i = n, j = m; i && j && ta[i - 1] != kWildcard && tb[j - 1] != kWildcard; --i, --j)
    if (ta[i - 1] != tb[j - 1]) return false;
  // ok[j]: suffixes a[i..], b[j..] share an instance; rows i+1 -> i.
  bool next[101], cur[101];
  for (size_t j = 0; j <= m; ++j) next[j] = false;
  for (size_t ii = n + 1; ii-- > 0;) {
    for (size_t jj = m + 1; jj-- > 0;) {
      bool v;
      if (ii == n && jj == m) v = true;
      else {
        v = false;
        const bool wa = ii < n && ta[ii] == kWildcard, wb = jj < m && tb[jj] == kWildcard;
        if (wa) v = next[jj] || (jj < m && cur[jj + 1]);          // run ends / absorbs b[jj]
        if (!v && wb) v = cur[jj + 1] || (ii < n && next[jj]);    // run ends / absorbs a[ii]
        if (!v && ii < n && jj < m && !wa && !wb) v = ta[ii] == tb[jj] && next[jj + 1];
      }
      cur[jj] = v;
    }
    for (size_t j = 0; j <= m; ++j) next[j] = cur[j];
  }
  return next[0];
}
inline bool codeMatches(const Operation& o, const char* qr) {
  return legacyQr(qr) && o.code[0] && equalsFold(o.code, qr + 6);
}
// Server parity with MESFlow qr_identity.resolve_operation_id (migration 0059):
// some GM65 configurations turn each UTF-8 multibyte character of a legacy
// label into control bytes, which the UART reader drops. What arrives is the
// printable-ASCII projection of the stored QR. The server accepts exactly that
// projection (bytes outside 0x20..0x7E removed, ASCII case folded) of a stored
// NON-ASCII `WF|OP|` QR, and fails closed on any collision. Never fuzzy.
// Projection of `a` equals projection of `b` (case-folded ASCII).
inline bool projectionsEqual(const char* a, const char* b) {
  if (!a || !b) return false;
  for (;;) {
    while (*a && (static_cast<unsigned char>(*a) < 0x20 || static_cast<unsigned char>(*a) > 0x7e)) ++a;
    while (*b && (static_cast<unsigned char>(*b) < 0x20 || static_cast<unsigned char>(*b) > 0x7e)) ++b;
    if (!*a || !*b) return !*a && !*b;
    if (foldAscii(*a) != foldAscii(*b)) return false;
    ++a; ++b;
  }
}
inline bool damagedLegacyQr(const char* qr) { return legacyQr(qr) && !printableAscii(qr); }
inline bool projectionMatches(const Operation& o, const char* qr) {
  return legacyQr(qr) && printableAscii(qr) && damagedLegacyQr(o.qr) && projectionsEqual(o.qr, qr);
}
inline bool aliasMatches(const Operation& o, const char* qr) {
  return legacyQr(qr) && (equalsFold(o.qr, qr) || codeMatches(o, qr) || projectionMatches(o, qr));
}
inline bool sameId(const Operation& a, const Operation& b) {
  return a.operationId > 0 && a.operationId == b.operationId;
}
// Printable-ASCII projection of `src` (bytes outside 0x20..0x7E removed).
template<size_t N> void projectInto(char (&dst)[N], const char* src) {
  size_t n = 0;
  for (; src && *src && n + 1 < N; ++src) {
    const unsigned char c = static_cast<unsigned char>(*src);
    if (c >= 0x20 && c <= 0x7e) dst[n++] = *src;
  }
  dst[n] = '\0';
}
// MIGHT the SERVER's legacy resolver (qr_identity.resolve_operation_id:
// exact QR, code alias, projection of a damaged QR -- all upper()-folded,
// including non-ASCII letters) return `o` for the scanned text `f`?
// Never false when the server would say yes.
inline bool serverCandidate(const Operation& o, const char* f) {
  if (!f || !f[0]) return false;
  if (o.qr[0] && mayFoldEqual(o.qr, f)) return true;
  if (legacyQr(f) && o.code[0] && mayFoldEqual(o.code, f + 6)) return true;
  return printableAscii(f) && legacyQr(f) && damagedLegacyQr(o.qr) && projectionsEqual(o.qr, f);
}
// Called for ALL snapshot rows, including those beyond the RAM capacity.
// Thus a truncated cache cannot make a known ambiguous legacy label unique.
// For every form the RETAINED row can be scanned as, ask whether the server
// would also return `other` for it. Folded (conservatively for UTF-8) on
// purpose: more ambiguity is the fail-closed direction. resolve() itself
// matches exactly (ASCII case-folded only); anything else defers to the server.
//   bit 0: its stored legacy QR   bit 1: `WF|OP|<code>`   bit 2: ASCII projection
inline void noteCollisions(Operation& retained, const Operation& other) {
  if (std::strcmp(retained.station, other.station) || sameId(retained, other)) return;
  if (legacyQr(retained.qr) && serverCandidate(other, retained.qr)) retained.ambiguousAliases |= 1;
  if (retained.code[0]) {
    char form[6 + sizeof(retained.code)];
    std::memcpy(form, "WF|OP|", 6);
    std::strcpy(form + 6, retained.code);
    if (serverCandidate(other, form)) retained.ambiguousAliases |= 2;
  }
  if (damagedLegacyQr(retained.qr)) {
    char form[sizeof(retained.qr)];
    projectInto(form, retained.qr);
    if (serverCandidate(other, form)) retained.ambiguousAliases |= 4;
  }
}
inline int resolve(const Operation* rows, size_t count, const char* station, const char* qr) {
  if (!station || !station[0] || !qr) return NOT_FOUND;
  const int id = operationId(qr);
  if (!id && !legacyQr(qr)) return NOT_FOUND;
  int found = NOT_FOUND;
  for (size_t i = 0; i < count; ++i) {
    const auto& o = rows[i];
    if (std::strcmp(o.station, station)) continue;
    if (id ? o.operationId != id : !aliasMatches(o, qr)) continue;
    if (!id && (((o.ambiguousAliases & 1) && equalsFold(o.qr, qr)) ||
                ((o.ambiguousAliases & 2) && codeMatches(o, qr)) ||
                ((o.ambiguousAliases & 4) && projectionMatches(o, qr)))) return AMBIGUOUS;
    if (found >= 0 && !sameId(rows[found], o)) return AMBIGUOUS;
    if (found < 0) found = static_cast<int>(i);
  }
  return found;
}
inline Operation migrate(const LegacyOperation& old) {
  Operation o{};
  std::memcpy(static_cast<void*>(&o), &old, offsetof(LegacyOperation, checksum));
  o.magic = CACHE_MAGIC;
  o.operationId = operationId(o.qr);
  // Legacy QR-only rows stay usable as before; only a server response may
  // supply their immutable ID. Never infer it from a name/code or a row index.
  return o;
}
} // namespace mfoc
