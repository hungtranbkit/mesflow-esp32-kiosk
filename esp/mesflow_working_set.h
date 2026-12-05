#pragma once
// Validation of a server-owned working-set REPLACE (MESFlow kiosk_working_set).
// Pure C++ (no Arduino), so the host tests exercise exactly this code.
//
// Contract: the device is a thin bounded consumer. A REPLACE is applied whole
// or not at all; any doubt rejects the payload and the previous cache stays.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mfws {

enum class Verdict : uint8_t {
  OK = 0,
  BAD_SHAPE,          // `working_set` present but not an object (null/array/scalar)
  BAD_GENERATED_AT,   // generated_at missing or not ISO-8601 UTC
  BAD_MODE,           // not "REPLACE" (this firmware never presents a base)
  BAD_SCHEMA,         // schema != 1
  BAD_REVISION,       // missing/oversize revision
  CAPACITY_MISMATCH,  // server sized it for another capacity
  OVER_CAPACITY,      // more rows than we can hold
  COUNT_MISMATCH,     // selected_total != rows received (truncated body)
  STALE,              // generated before the payload we already applied
  BAD_ID,             // id missing / <= 0
  BAD_QR,             // qr missing or does not fit the cache identity field
  BAD_CODE,           // code does not fit the cache identity field
  BAD_STATION,        // row for another station
  BAD_ALIAS,          // alias_flags missing or outside 0..7
  DUPLICATE_ID,
  BAD_COUNTERS,       // seq not null/positive integer, or eligible_total < selected_total
};

inline const char* name(Verdict v) {
  switch (v) {
    case Verdict::OK: return "OK";
    case Verdict::BAD_SHAPE: return "BAD_SHAPE";
    case Verdict::BAD_GENERATED_AT: return "BAD_GENERATED_AT";
    case Verdict::BAD_MODE: return "BAD_MODE";
    case Verdict::BAD_SCHEMA: return "BAD_SCHEMA";
    case Verdict::BAD_REVISION: return "BAD_REVISION";
    case Verdict::CAPACITY_MISMATCH: return "CAPACITY_MISMATCH";
    case Verdict::OVER_CAPACITY: return "OVER_CAPACITY";
    case Verdict::COUNT_MISMATCH: return "COUNT_MISMATCH";
    case Verdict::STALE: return "STALE";
    case Verdict::BAD_ID: return "BAD_ID";
    case Verdict::BAD_QR: return "BAD_QR";
    case Verdict::BAD_CODE: return "BAD_CODE";
    case Verdict::BAD_STATION: return "BAD_STATION";
    case Verdict::BAD_ALIAS: return "BAD_ALIAS";
    case Verdict::DUPLICATE_ID: return "DUPLICATE_ID";
    case Verdict::BAD_COUNTERS: return "BAD_COUNTERS";
  }
  return "?";
}

struct Meta {
  const char* mode = nullptr;
  long schema = 0;
  const char* revision = nullptr;
  long capacity = -1;
  long selectedTotal = -1;
  size_t rows = 0;
  const char* generatedAt = nullptr;  // ISO-8601 UTC from the same server clock
  bool seqValid = true;               // null (REPLACE-only client) or a positive integer
  long eligibleTotal = -1;            // integer >= selected_total
};

// A server that was asked for a working set and answers with the key must
// answer with an object; only a server that omits the key is "old".
inline Verdict shapeVerdict(bool keyPresent, bool isObject) {
  return keyPresent && !isObject ? Verdict::BAD_SHAPE : Verdict::OK;
}

inline bool digits(const char* p, size_t n) {
  for (size_t i = 0; i < n; ++i) if (p[i] < '0' || p[i] > '9') return false;
  return true;
}
// Python datetime.isoformat() in UTC: YYYY-MM-DDTHH:MM:SS[.ffffff]+00:00
// (microseconds are omitted when zero, so the length varies). On success
// writes a fixed-width sortable key "YYYY-MM-DDTHH:MM:SS.ffffff".
inline bool isoUtcKey(const char* t, char (&key)[27]) {
  if (!t) return false;
  const size_t n = std::strlen(t);
  if (n < 25 || !digits(t, 4) || t[4] != '-' || !digits(t + 5, 2) || t[7] != '-' || !digits(t + 8, 2) ||
      t[10] != 'T' || !digits(t + 11, 2) || t[13] != ':' || !digits(t + 14, 2) || t[16] != ':' ||
      !digits(t + 17, 2) || std::strcmp(t + n - 6, "+00:00") != 0)
    return false;
  auto num2 = [t](size_t at) { return (t[at] - '0') * 10 + (t[at + 1] - '0'); };
  const int year = num2(0) * 100 + num2(2), month = num2(5), day = num2(8);
  if (year < 1 || month < 1 || month > 12 || day < 1 || num2(11) > 23 || num2(14) > 59 || num2(17) > 59)
    return false;  // year 0000 is not a datetime
  static const uint8_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
  if (day > kDays[month - 1] + (month == 2 && leap ? 1 : 0)) return false;
  const size_t fracLen = n - 6 - 19;  // chars between seconds and offset
  char frac[7] = "000000";
  if (fracLen) {
    if (t[19] != '.' || fracLen < 2 || fracLen > 7 || !digits(t + 20, fracLen - 1)) return false;
    std::memcpy(frac, t + 20, fracLen - 1);
  }
  std::memcpy(key, t, 19);
  key[19] = '.';
  std::memcpy(key + 20, frac, 6);
  key[26] = '\0';
  return true;
}

// `lastGeneratedAt`: generated_at of the payload applied last (empty = none).
inline Verdict checkMeta(const Meta& m, uint16_t localCapacity, const char* lastGeneratedAt) {
  if (!m.mode || std::strcmp(m.mode, "REPLACE") != 0) return Verdict::BAD_MODE;
  if (m.schema != 1) return Verdict::BAD_SCHEMA;
  if (!m.revision || !m.revision[0] || std::strlen(m.revision) > 64) return Verdict::BAD_REVISION;
  if (m.capacity != static_cast<long>(localCapacity)) return Verdict::CAPACITY_MISMATCH;
  if (m.rows > localCapacity) return Verdict::OVER_CAPACITY;
  if (m.selectedTotal < 0 || static_cast<size_t>(m.selectedTotal) != m.rows) return Verdict::COUNT_MISMATCH;
  if (!m.seqValid || m.eligibleTotal < m.selectedTotal) return Verdict::BAD_COUNTERS;
  char now[27], last[27];
  if (!isoUtcKey(m.generatedAt, now)) return Verdict::BAD_GENERATED_AT;
  // Only payloads we validated are remembered, so `last` parses; if it ever
  // does not (e.g. first boot), there is nothing to be stale against.
  if (lastGeneratedAt && lastGeneratedAt[0] && isoUtcKey(lastGeneratedAt, last) &&
      std::strcmp(now, last) < 0)
    return Verdict::STALE;
  return Verdict::OK;
}

struct Row {
  long id = 0;
  const char* qr = nullptr;
  const char* code = nullptr;
  const char* station = nullptr;
  bool hasAlias = false;
  long alias = 0;
};

// `identityCap`: size of the cache identity fields (qr/code), incl. NUL.
inline Verdict checkRow(const Row& r, const char* station, size_t identityCap) {
  if (r.id <= 0 || r.id > INT32_MAX) return Verdict::BAD_ID;
  if (!r.qr || !r.qr[0] || std::strlen(r.qr) >= identityCap) return Verdict::BAD_QR;
  if (r.code && std::strlen(r.code) >= identityCap) return Verdict::BAD_CODE;
  if (!r.station || !station || std::strcmp(r.station, station) != 0) return Verdict::BAD_STATION;
  if (!r.hasAlias || r.alias < 0 || r.alias > 7) return Verdict::BAD_ALIAS;
  return Verdict::OK;
}

// Sorts `ids` in place (caller's scratch copy).
inline bool hasDuplicate(int32_t* ids, size_t n) {
  std::sort(ids, ids + n);
  return std::adjacent_find(ids, ids + n) != ids + n;
}

// Online learn (/api/lookup). `cacheable` is the SERVER's verdict (same rule
// as its working set): 1 / 0, or -1 when an older server omits it. Then the
// statuses decide: never a terminal op, nor one whose PO is not running.
// No fields at all (oldest server): legacy behaviour.
inline bool learnable(const char* opStatus, const char* poStatus, int cacheable = -1) {
  if (cacheable >= 0) return cacheable == 1;
  if (opStatus && (!std::strcmp(opStatus, "COMPLETED") || !std::strcmp(opStatus, "CANCELLED"))) return false;
  if (poStatus && poStatus[0] && std::strcmp(poStatus, "IN_PROGRESS") != 0) return false;
  return true;
}

}  // namespace mfws
