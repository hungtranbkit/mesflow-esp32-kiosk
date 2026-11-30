#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace mfoj {

// Compact before the bounded ACK scratch can saturate. Keeping a small reserve
// lets the journal finish a response batch before compaction is needed.
constexpr uint16_t ackReserve(uint16_t capacity) {
  return capacity < 8 ? 1 : 8;
}

constexpr bool shouldCompactAckJournal(uint32_t terminalRecords, uint16_t capacity) {
  return capacity > 0 && terminalRecords >=
      static_cast<uint32_t>(capacity - ackReserve(capacity));
}

constexpr bool shouldEnterSafeMode(uint8_t abnormalBootStreak) {
  return abnormalBootStreak >= 3;
}

constexpr bool nextTelemetryCounterLimit(uint32_t currentLimit,
                                         uint32_t blockSize,
                                         uint32_t& nextLimit) {
  if (blockSize == 0 || currentLimit > UINT32_MAX - blockSize) return false;
  nextLimit = currentLimit + blockSize;
  return true;
}

// EVENT records preserve room for durable ACK/REJECT records when flash is
// nearly full. Terminal records may use the reserve but not exceed capacity.
constexpr bool canAppendRecord(size_t totalBytes, size_t usedBytes,
                               size_t recordBytes, uint8_t ackReserveRecords,
                               bool terminal) {
  if (recordBytes == 0 || usedBytes > totalBytes) return false;
  const size_t reserve = terminal ? 0 : recordBytes * ackReserveRecords;
  return recordBytes <= totalBytes - usedBytes &&
         reserve <= totalBytes - usedBytes - recordBytes;
}

// Require enough free space for the append and a later atomic rewrite of the
// bounded live journal. reserveBytes includes the compacted output and safety
// margin while the old journal still exists.
constexpr bool canAppendRecordWithReserve(size_t totalBytes, size_t usedBytes,
                                          size_t recordBytes,
                                          size_t reserveBytes) {
  if (recordBytes == 0 || usedBytes > totalBytes) return false;
  const size_t freeBytes = totalBytes - usedBytes;
  return recordBytes <= freeBytes && reserveBytes <= freeBytes - recordBytes;
}

constexpr size_t compactedJournalReserve(size_t liveRecords,
                                         size_t recordBytes,
                                         size_t marginBytes) {
  if (recordBytes && liveRecords > (SIZE_MAX - marginBytes) / recordBytes)
    return SIZE_MAX;
  return liveRecords * recordBytes + marginBytes;
}

inline bool formatTelemetryId(const char* deviceUuid, uint32_t counter,
                              char* out, size_t outSize) {
  if (!deviceUuid || !deviceUuid[0] || !out || outSize == 0) return false;
  const int written = std::snprintf(out, outSize, "%s-%010lu", deviceUuid,
                                    static_cast<unsigned long>(counter));
  return written > 0 && static_cast<size_t>(written) < outSize;
}

}  // namespace mfoj
