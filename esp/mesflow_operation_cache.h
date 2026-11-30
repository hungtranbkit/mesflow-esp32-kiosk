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
  uint32_t ambiguousAliases = 0; // bit 0: stored QR; bit 1: code QR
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
inline bool codeMatches(const Operation& o, const char* qr) {
  return legacyQr(qr) && o.code[0] && !std::strcmp(o.code, qr + 6);
}
inline bool aliasMatches(const Operation& o, const char* qr) {
  return legacyQr(qr) && (!std::strcmp(o.qr, qr) || codeMatches(o, qr));
}
inline bool sameId(const Operation& a, const Operation& b) {
  return a.operationId > 0 && a.operationId == b.operationId;
}
// Called for ALL snapshot rows, including those beyond the RAM capacity.
// Thus a truncated cache cannot make a known ambiguous legacy label unique.
inline void noteCollisions(Operation& retained, const Operation& other) {
  if (std::strcmp(retained.station, other.station) || sameId(retained, other)) return;
  if (aliasMatches(other, retained.qr)) retained.ambiguousAliases |= 1;
  if (retained.code[0] &&
      ((!std::strcmp(retained.code, other.code)) ||
       codeMatches(retained, other.qr)))
    retained.ambiguousAliases |= 2;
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
    if (!id && (((o.ambiguousAliases & 1) && !std::strcmp(o.qr, qr)) ||
                ((o.ambiguousAliases & 2) && codeMatches(o, qr)))) return AMBIGUOUS;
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
