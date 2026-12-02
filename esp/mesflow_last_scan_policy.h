#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace mfls {

enum class Kind : uint8_t { NONE, EMPLOYEE, LEGACY_OPERATION, OPID, OTHER, OVERSIZE };
enum class Source : uint8_t { UART, USB_VIRTUAL, USB_SERIAL, KEYPAD };
enum class Result : uint8_t { NONE, LOOKUP, SUCCESS, NOT_FOUND, API_ERROR, REJECTED, REST, UNKNOWN, FRAME_ERROR, DUPLICATE, SAFE_MODE };

struct Summary {
  Kind kind = Kind::NONE;
  char preview[16] = {};
};

// Caller metadata must be snapshotted before the current frame overwrites
// Last Scan state. During scanner dispatch, the frame source is authoritative;
// otherwise the input flags belong to the current direct caller.
struct InputContext {
  Source source = Source::USB_SERIAL;
};

inline InputContext captureInputContext(bool scannerDispatchInProgress,
                                        bool lastInputWasVirtual,
                                        bool lastInputWasKeypad,
                                        Source currentFrameSource) {
  if (scannerDispatchInProgress) return {currentFrameSource};
  if (lastInputWasVirtual) return {Source::USB_VIRTUAL};
  if (lastInputWasKeypad) return {Source::KEYPAD};
  return {Source::USB_SERIAL};
}

inline void applyAcceptedInputMetadata(const InputContext& context,
                                       const Summary& currentSummary,
                                       bool& lastInputWasVirtual,
                                       bool& lastInputWasKeypad,
                                       char* preview, size_t previewCapacity) {
  lastInputWasVirtual = context.source == Source::USB_VIRTUAL;
  lastInputWasKeypad = context.source == Source::KEYPAD;
  if (!preview || !previewCapacity) return;
  std::snprintf(preview, previewCapacity, "%s", currentSummary.preview);
}

struct WorkflowOutcome {
  bool accepted = false;
  void begin() { accepted = false; }
  void markAccepted() { accepted = true; }
};

inline bool recordWorkflowOutcome(WorkflowOutcome& outcome, bool accepted) {
  if (accepted) outcome.markAccepted();
  return accepted;
}

template <typename Lookup>
bool recordWorkflowLookup(WorkflowOutcome& outcome, Lookup lookup) {
  return recordWorkflowOutcome(outcome, lookup());
}

inline bool startsWith(const uint8_t* bytes, size_t length, const char* prefix) {
  const size_t n = std::strlen(prefix);
  return bytes && length >= n && std::memcmp(bytes, prefix, n) == 0;
}

inline bool safeIdChar(uint8_t c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
         (c >= 'a' && c <= 'z') || c == '_' || c == '-';
}

inline Summary summarize(const uint8_t* bytes, size_t length, size_t maxFrameBytes) {
  Summary out;
  if (!bytes || !length) { std::strcpy(out.preview, "NO SCAN"); return out; }
  if (length > maxFrameBytes) { out.kind = Kind::OVERSIZE; std::strcpy(out.preview, "FRAME LARGE"); return out; }
  while (length && (bytes[length - 1] == '\r' || bytes[length - 1] == '\n')) --length;

  if (startsWith(bytes, length, "WF|EMP|")) {
    out.kind = Kind::EMPLOYEE;
    size_t end = length;
    size_t start = end;
    while (start > 7 && safeIdChar(bytes[start - 1])) --start;
    const size_t available = end - start;
    const size_t visible = available > 2 ? 2 : available;
    const char* mask = available > visible ? "**" : "";
    if (!visible) std::snprintf(out.preview, sizeof(out.preview), "EMP **");
    else std::snprintf(out.preview, sizeof(out.preview), "EMP %s%.*s", mask,
                       static_cast<int>(visible), reinterpret_cast<const char*>(bytes + end - visible));
    return out;
  }

  if (startsWith(bytes, length, "WF|OPID|")) {
    out.kind = Kind::OPID;
    size_t start = 8;
    bool numeric = start < length;
    for (size_t i = start; i < length; ++i) numeric = numeric && bytes[i] >= '0' && bytes[i] <= '9';
    if (numeric && length - start <= 7)
      std::snprintf(out.preview, sizeof(out.preview), "OPID %.*s", static_cast<int>(length - start), reinterpret_cast<const char*>(bytes + start));
    else std::strcpy(out.preview, "OPID INVALID");
    return out;
  }

  if (startsWith(bytes, length, "WF|OP|")) {
    out.kind = Kind::LEGACY_OPERATION;
    // Legacy labels can contain UTF-8 or damaged NUL bytes in their name.
    // Show only the terminal operation code, never the free-text product name.
    for (size_t i = 6; i + 4 <= length; ++i) {
      if (bytes[i] != '-' || bytes[i + 1] != 'O' || bytes[i + 2] != 'P') continue;
      size_t end = i + 3;
      while (end < length && bytes[end] >= '0' && bytes[end] <= '9') ++end;
      if (end == length && end > i + 3 && end - (i + 3) <= 4) {
        std::snprintf(out.preview, sizeof(out.preview), "OP%.*s", static_cast<int>(end - (i + 3)), reinterpret_cast<const char*>(bytes + i + 3));
        return out;
      }
    }
    std::strcpy(out.preview, "OP LEGACY");
    return out;
  }

  out.kind = Kind::OTHER;
  std::strcpy(out.preview, "OTHER QR");
  return out;
}

inline Result lookupResult(int httpStatus, bool accepted, bool attempted) {
  if (accepted) return Result::SUCCESS;
  if (httpStatus == 404) return Result::NOT_FOUND;
  if (!attempted) return Result::REJECTED;
  if (httpStatus <= 0 || httpStatus >= 500) return Result::API_ERROR;
  return Result::REJECTED;
}

inline Result scanCompletionResult(int httpStatus, bool requestAttempted,
                                   bool workflowAccepted, bool errorScreen) {
  if (requestAttempted) {
    if (httpStatus == 404) return Result::NOT_FOUND;
    if (httpStatus >= 200 && httpStatus < 300 && !errorScreen)
      return Result::SUCCESS;
    if (httpStatus <= 0 || httpStatus >= 500) return Result::API_ERROR;
    return Result::REJECTED;
  }
  return workflowAccepted ? Result::SUCCESS : Result::REJECTED;
}

inline const char* resultName(Result result) {
  switch (result) {
    case Result::LOOKUP: return "LOOKUP";
    case Result::SUCCESS: return "SUCCESS";
    case Result::NOT_FOUND: return "NOT_FOUND";
    case Result::API_ERROR: return "API_ERROR";
    case Result::REJECTED: return "REJECTED";
    case Result::REST: return "REST_SUPPRESSED";
    case Result::UNKNOWN: return "UNKNOWN_QR";
    case Result::FRAME_ERROR: return "FRAME_ERROR";
    case Result::DUPLICATE: return "DUPLICATE";
    case Result::SAFE_MODE: return "SAFE_MODE";
    default: return "NONE";
  }
}

inline const char* kindName(Kind kind) {
  switch (kind) {
    case Kind::EMPLOYEE: return "EMP";
    case Kind::LEGACY_OPERATION: return "LEGACY_OP";
    case Kind::OPID: return "OPID";
    case Kind::OTHER: return "OTHER";
    case Kind::OVERSIZE: return "OVERSIZE";
    default: return "NONE";
  }
}

inline const char* sourceName(Source source) {
  switch (source) {
    case Source::UART: return "UART";
    case Source::USB_VIRTUAL: return "USB_VIRTUAL";
    case Source::USB_SERIAL: return "USB_SERIAL";
    case Source::KEYPAD: return "KEYPAD";
  }
  return "UNKNOWN";
}

inline void formatUnknownStatusRow(char* output, size_t capacity, Source source,
                                   uint16_t byteCount, uint32_t ageSeconds) {
  if (!output || !capacity) return;
  std::snprintf(output, capacity, "%s OTHER QR %uB UNKNOWN_QR %lus",
                sourceName(source), static_cast<unsigned>(byteCount),
                static_cast<unsigned long>(ageSeconds));
}

// READY detail is rendered from this privacy-safe snapshot after every frame,
// every result transition, and once per second for age/privacy expiry.
// `safePreview` must come from summarize(); raw QR bytes never reach this API.
inline void formatReadyDetailRow(char* output, size_t capacity, bool hasFrame,
                                 bool suppressed, uint32_t cumulativeBytes,
                                 uint32_t idleAgeSeconds, Source source,
                                 Result result,
                                 const char* safePreview, uint16_t frameBytes,
                                 uint32_t frameAgeSeconds) {
  if (!output || !capacity) return;
  if (!hasFrame) {
    if (suppressed)
      std::snprintf(output, capacity, "TAM NGHI QUET · UART %luB",
                    static_cast<unsigned long>(cumulativeBytes));
    else if (cumulativeBytes)
      std::snprintf(output, capacity, "UART %luB · CHUA NHAN FRAME · %lus",
                    static_cast<unsigned long>(cumulativeBytes),
                    static_cast<unsigned long>(idleAgeSeconds));
    else
      std::snprintf(output, capacity, "UART: 0 BYTE · CHUA NHAN MA");
    return;
  }

  const char* sourceLabel = sourceName(source);
  const char* resultLabel = resultName(result);
  const bool privacyExpired = frameAgeSeconds >= 60UL;
  if (result == Result::UNKNOWN && !suppressed) {
    formatUnknownStatusRow(output, capacity, source, frameBytes,
                           frameAgeSeconds);
  } else if (!privacyExpired && safePreview && safePreview[0]) {
    std::snprintf(output, capacity, "%s · %s · %s · %lus", sourceLabel,
                  safePreview, resultLabel,
                  static_cast<unsigned long>(frameAgeSeconds));
  } else {
    std::snprintf(output, capacity, "%s LAST %uB %s %lus", sourceLabel,
                  static_cast<unsigned>(frameBytes), resultLabel,
                  static_cast<unsigned long>(frameAgeSeconds));
  }
}

}  // namespace mfls
