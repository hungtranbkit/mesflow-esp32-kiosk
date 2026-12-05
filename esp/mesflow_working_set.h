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
};

inline const char* name(Verdict v) {
  switch (v) {
    case Verdict::OK: return "OK";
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
};

// `lastGeneratedAt`: generated_at of the payload applied last (empty = none).
inline Verdict checkMeta(const Meta& m, uint16_t localCapacity, const char* lastGeneratedAt) {
  if (!m.mode || std::strcmp(m.mode, "REPLACE") != 0) return Verdict::BAD_MODE;
  if (m.schema != 1) return Verdict::BAD_SCHEMA;
  if (!m.revision || !m.revision[0] || std::strlen(m.revision) > 64) return Verdict::BAD_REVISION;
  if (m.capacity != static_cast<long>(localCapacity)) return Verdict::CAPACITY_MISMATCH;
  if (m.rows > localCapacity) return Verdict::OVER_CAPACITY;
  if (m.selectedTotal < 0 || static_cast<size_t>(m.selectedTotal) != m.rows) return Verdict::COUNT_MISMATCH;
  // Same server, same fixed-width ISO format => lexical order is time order.
  if (m.generatedAt && lastGeneratedAt && lastGeneratedAt[0] &&
      std::strlen(m.generatedAt) == std::strlen(lastGeneratedAt) &&
      std::strcmp(m.generatedAt, lastGeneratedAt) < 0)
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

// Online learn (/api/lookup): never cache a terminal operation, nor one whose
// PO is not running. Missing fields (older server) keep legacy behaviour.
inline bool learnable(const char* opStatus, const char* poStatus) {
  if (opStatus && (!std::strcmp(opStatus, "COMPLETED") || !std::strcmp(opStatus, "CANCELLED"))) return false;
  if (poStatus && poStatus[0] && std::strcmp(poStatus, "IN_PROGRESS") != 0) return false;
  return true;
}

}  // namespace mfws
