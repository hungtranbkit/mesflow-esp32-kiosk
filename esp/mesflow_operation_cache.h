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
// Over-approximation of the server's upper(a) == upper(b) for UTF-8 text
// (PostgreSQL upper() also folds non-ASCII letters, e.g. Vietnamese, and may
// change their UTF-8 length). Both strings are read as tokens: an ASCII byte
// (case-folded); U+0131 'ı' and U+017F 'ſ' as 'I' / 'S' (the only simple
// uppercase mappings from non-ASCII into ASCII); and any other maximal run of
// non-ASCII bytes as ONE wildcard token. upper() keeps each character's class
// (ASCII / non-ASCII) apart from those two, so equal upper() implies equal
// token sequences. Used ONLY for collision evidence, where "maybe equal"
// fails closed (AMBIGUOUS -> the server decides). Matching never uses it.
inline int foldToken(const char*& p) {
  const unsigned char c = static_cast<unsigned char>(*p);
  if (!c) return 0;
  if (c < 0x80) { ++p; return foldAscii(static_cast<char>(c)); }
  auto asciiAlias = [](const char* q) -> int {
    if (static_cast<unsigned char>(q[0]) == 0xC4 && static_cast<unsigned char>(q[1]) == 0xB1) return 'I';
    if (static_cast<unsigned char>(q[0]) == 0xC5 && static_cast<unsigned char>(q[1]) == 0xBF) return 'S';
    return 0;
  };
  if (const int alias = asciiAlias(p)) { p += 2; return alias; }
  while (static_cast<unsigned char>(*p) >= 0x80 && !asciiAlias(p)) ++p;  // one run
  return 0x100;
}
inline bool mayFoldEqual(const char* a, const char* b) {
  if (!a || !b) return false;
  for (;;) {
    const int ta = foldToken(a), tb = foldToken(b);
    if (ta != tb) return false;
    if (!ta) return true;
  }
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
inline bool printableAscii(const char* s) {
  if (!s) return false;
  for (; *s; ++s) {
    const unsigned char c = static_cast<unsigned char>(*s);
    if (c < 0x20 || c > 0x7e) return false;
  }
  return true;
}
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
