#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "mesflow_scanner_qr_policy.h"

// Stateless, bounded comparison of the archived 50 ms quiet-gap framer and
// current CR/LF-or-quiet-gap framer. Capture-only: no logging, persistence,
// networking, or business handler calls. Callers keep raw bytes only in their
// existing protected diagnostic buffer and discard them after this returns.
namespace mfframecmp {

constexpr size_t kMaxInputBytes = 512;
constexpr size_t kMaxFrameBytes = 256;
constexpr uint32_t kQuietGapMs = 50;

struct TimedByte { uint8_t value = 0; uint32_t atMs = 0; };

enum class End : uint8_t { INCOMPLETE, CR_LF, QUIET_GAP, BUFFER_FULL, OVERFLOW };
enum class Kind : uint8_t { OTHER = 0, EMPLOYEE = 1, LEGACY_OPERATION = 2, OPID = 3 };

struct Guards {
  bool restSuppressed = false;
  bool safeMode = false;
  bool otaInstalling = false;
  bool transactionPending = false;
};

struct Frame {
  uint16_t inputBytes = 0;
  uint16_t dataBytes = 0;
  End end = End::INCOMPLETE;
  Kind kind = Kind::OTHER;
  bool strictPrefix = false;
  bool overflow = false;
};

struct Comparison {
  Frame currentFirst;
  Frame archivedFirst;
  End currentEndReason = End::INCOMPLETE;
  End archivedEndReason = End::INCOMPLETE;
  uint16_t capturedBytes = 0;
  uint16_t asciiPrintableCount = 0;
  uint16_t highByteCount = 0;
  uint16_t controlCount = 0;
  uint16_t nulCount = 0;
  uint16_t crCount = 0;
  uint16_t lfCount = 0;
  uint8_t currentSegmentCount = 0;
  uint8_t archivedSegmentCount = 0;
  uint8_t currentKindMask = 0;
  uint8_t archivedKindMask = 0;
  bool leadingUtf8Bom = false;
  bool inputOversize = false;
  bool inputTruncated = false;
  bool guardsBlockDispatch = false;
  // Always false: this report compares framing only and never dispatches work.
  bool businessDispatchPerformed = false;
  Guards guards;
};

inline bool dataByte(uint8_t value) {
  return value >= 0x20 && value != 0x7f;
}

inline bool prefixAt(const TimedByte* bytes, size_t begin, size_t end,
                     const char* prefix, size_t prefixLength) {
  size_t matched = 0;
  bool leadingTrimComplete = false;
  for (size_t i = begin; i < end && matched < prefixLength; ++i) {
    const uint8_t value = bytes[i].value;
    // The old decoder and the current decoder both remove control bytes
    // before strict prefix classification. Framing boundaries are modeled
    // separately by compare(); a CR/LF inside an archived frame is data to
    // the framer, but not data to the decoder.
    if (!dataByte(value)) continue;
    if (!leadingTrimComplete && value == ' ') continue; // String.trim() leading space.
    leadingTrimComplete = true;
    if (value != static_cast<uint8_t>(prefix[matched])) return false;
    ++matched;
  }
  return matched == prefixLength;
}

inline Kind classify(const TimedByte* bytes, size_t begin, size_t end,
                     bool& strictPrefix) {
  strictPrefix = false;
  // Do not strip BOM. It is data before the prefix and must fail strict match.
  if (prefixAt(bytes, begin, end, "WF|EMP|", 7)) {
    strictPrefix = true; return Kind::EMPLOYEE;
  }
  if (prefixAt(bytes, begin, end, "WF|OPID|", 8)) {
    strictPrefix = true; return Kind::OPID;
  }
  if (prefixAt(bytes, begin, end, "WF|OP|", 6)) {
    strictPrefix = true; return Kind::LEGACY_OPERATION;
  }
  return Kind::OTHER;
}

inline uint8_t kindBit(Kind kind) {
  return kind == Kind::OTHER ? 0 : static_cast<uint8_t>(1u << static_cast<uint8_t>(kind));
}

inline void record(Frame& first, End& lastReason, uint8_t& count, uint8_t& mask,
                   const TimedByte* bytes, size_t begin, size_t end,
                   End reason, bool overflow) {
  Frame value;
  value.end = reason;
  value.overflow = overflow;
  size_t dataEnd = end;
  while (dataEnd > begin && (bytes[dataEnd - 1].value == '\r' ||
                             bytes[dataEnd - 1].value == '\n')) --dataEnd;
  value.inputBytes = static_cast<uint16_t>(end - begin);
  value.dataBytes = static_cast<uint16_t>(dataEnd - begin);
  value.kind = classify(bytes, begin, dataEnd, value.strictPrefix);
  if (count == 0) first = value;
  lastReason = reason;
  if (count < UINT8_MAX) ++count;
  mask |= kindBit(value.kind);
}

inline bool dispatchBlocked(const Guards& guards) {
  return guards.restSuppressed || guards.safeMode || guards.otaInstalling ||
         guards.transactionPending;
}

// `quietGapFinalized` is supplied by the caller after it has actually observed
// a 50 ms quiet interval; the last byte alone has no timestamped successor.
inline Comparison compare(const TimedByte* input, size_t count,
                          bool quietGapFinalized, const Guards& guards = {}) {
  Comparison out;
  out.guards = guards;
  out.guardsBlockDispatch = dispatchBlocked(guards);
  if (!input || count == 0) return out;
  out.inputOversize = count > kMaxInputBytes;
  out.inputTruncated = out.inputOversize;
  if (count > kMaxInputBytes) count = kMaxInputBytes;
  out.capturedBytes = static_cast<uint16_t>(count);

  for (size_t i = 0; i < count; ++i) {
    const uint8_t value = input[i].value;
    if (value >= 0x20 && value <= 0x7e) ++out.asciiPrintableCount;
    else if (value >= 0x80) ++out.highByteCount;
    else if (value < 0x20 || value == 0x7f) ++out.controlCount;
    if (value == 0) ++out.nulCount;
    if (value == '\r') ++out.crCount;
    if (value == '\n') ++out.lfCount;
  }
  size_t firstData = 0;
  while (firstData < count &&
         (input[firstData].value == ' ' || !dataByte(input[firstData].value)))
    ++firstData;
  out.leadingUtf8Bom = firstData + 2 < count && input[firstData].value == 0xef &&
                       input[firstData + 1].value == 0xbb && input[firstData + 2].value == 0xbf;

  // Current policy. A second LF immediately following CR is swallowed as the
  // second half of CRLF, matching readScannerCommands().
  size_t begin = 0, length = 0;
  bool overflow = out.inputOversize;
  bool skipLfAfterCr = false;
  for (size_t i = 0; i < count; ++i) {
    if (skipLfAfterCr && input[i].value == '\n') {
      skipLfAfterCr = false; begin = i + 1; continue;
    }
    skipLfAfterCr = false;
    if (length && input[i].atMs - input[i - 1].atMs >= kQuietGapMs) {
      record(out.currentFirst, out.currentEndReason, out.currentSegmentCount, out.currentKindMask,
             input, begin, i, overflow ? End::OVERFLOW : End::QUIET_GAP, overflow);
      begin = i; length = 0; overflow = false;
    }
    ++length;
    if (length > kMaxFrameBytes) overflow = true;
    if (input[i].value == '\r' || input[i].value == '\n') {
      record(out.currentFirst, out.currentEndReason, out.currentSegmentCount, out.currentKindMask,
             input, begin, i + 1, overflow ? End::OVERFLOW : End::CR_LF, overflow);
      begin = i + 1; length = 0; overflow = false;
      skipLfAfterCr = input[i].value == '\r';
    }
  }
  if (length) {
    const bool complete = quietGapFinalized;
    record(out.currentFirst, out.currentEndReason, out.currentSegmentCount, out.currentKindMask,
           input, begin, count,
           overflow ? End::OVERFLOW : (complete ? End::QUIET_GAP : End::INCOMPLETE),
           overflow);
  }

  // Archived policy: CR/LF are bytes; frame on 50 ms quiet gap or a full
  // 256-byte buffer, then start a new frame with the next byte.
  begin = 0; length = 0; overflow = out.inputOversize;
  for (size_t i = 0; i < count; ++i) {
    if (length && input[i].atMs - input[i - 1].atMs >= kQuietGapMs) {
      record(out.archivedFirst, out.archivedEndReason, out.archivedSegmentCount, out.archivedKindMask,
             input, begin, i, End::QUIET_GAP, overflow);
      begin = i; length = 0; overflow = false;
    }
    if (length == kMaxFrameBytes) {
      record(out.archivedFirst, out.archivedEndReason, out.archivedSegmentCount, out.archivedKindMask,
             input, begin, i, End::BUFFER_FULL, false);
      begin = i; length = 0;
    }
    ++length;
  }
  if (length) {
    record(out.archivedFirst, out.archivedEndReason, out.archivedSegmentCount, out.archivedKindMask,
           input, begin, count,
           quietGapFinalized ? End::QUIET_GAP : End::INCOMPLETE, overflow);
  }
  return out;
}

}  // namespace mfframecmp
