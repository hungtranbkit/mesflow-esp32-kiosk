#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "mesflow_scanner_framer_compare.h"

using namespace mfframecmp;

static std::vector<TimedByte> bytes(const std::string& input, uint32_t start = 0) {
  std::vector<TimedByte> out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size(); ++i)
    out.push_back({static_cast<uint8_t>(input[i]), start + static_cast<uint32_t>(i)});
  return out;
}

static void strictAsciiAndUtf8PrefixTests() {
  auto employee = bytes("WF|EMP|QA-01\r\n");
  auto c = compare(employee.data(), employee.size(), true);
  assert(c.currentSegmentCount == 1 && c.archivedSegmentCount == 1);
  assert(c.currentFirst.end == End::CR_LF);
  assert(c.archivedFirst.end == End::QUIET_GAP);
  assert(c.currentFirst.kind == Kind::EMPLOYEE && c.archivedFirst.kind == Kind::EMPLOYEE);
  assert(c.currentFirst.strictPrefix && c.archivedFirst.strictPrefix);
  assert(c.currentKindMask == kindBit(Kind::EMPLOYEE));
  assert(c.archivedKindMask == kindBit(Kind::EMPLOYEE));
  assert(!c.businessDispatchPerformed);

  auto operation = bytes(u8"WF|OP|QA-CAFÉ-OP01\r");
  c = compare(operation.data(), operation.size(), true);
  assert(c.currentFirst.kind == Kind::LEGACY_OPERATION);
  assert(c.archivedFirst.kind == Kind::LEGACY_OPERATION);
  assert(c.currentFirst.strictPrefix && c.archivedFirst.strictPrefix);
  assert(c.highByteCount == 2); // UTF-8 bytes are observed, never rewritten.
  assert(static_cast<size_t>(c.currentFirst.dataBytes) + 1 == operation.size()); // CR excluded from text.

  auto opid = bytes("WF|OPID|42");
  c = compare(opid.data(), opid.size(), false);
  assert(c.currentFirst.end == End::INCOMPLETE && c.archivedFirst.end == End::INCOMPLETE);
  c = compare(opid.data(), opid.size(), true);
  assert(c.currentFirst.end == End::QUIET_GAP && c.archivedFirst.end == End::QUIET_GAP);
  assert(c.currentFirst.kind == Kind::OPID && c.archivedFirst.kind == Kind::OPID);

  auto unknown = bytes("XWF|EMP|QA-01\r");
  c = compare(unknown.data(), unknown.size(), true);
  assert(c.currentFirst.kind == Kind::OTHER && !c.currentFirst.strictPrefix);
  assert(c.archivedFirst.kind == Kind::OTHER && !c.archivedFirst.strictPrefix);

  auto padded = bytes("  WF|EMP|QA-03\r");
  c = compare(padded.data(), padded.size(), true);
  assert(c.currentFirst.strictPrefix && c.archivedFirst.strictPrefix);

  // The legacy decoder removes embedded controls before classification;
  // current CR/LF framing ends the first frame at the delimiter.
  auto embeddedControl = bytes("WF|\r\nEMP|QA-04");
  c = compare(embeddedControl.data(), embeddedControl.size(), true);
  assert(c.currentFirst.kind == Kind::OTHER && !c.currentFirst.strictPrefix);
  assert(c.archivedFirst.kind == Kind::EMPLOYEE && c.archivedFirst.strictPrefix);

  auto bom = bytes(std::string("  \xef\xbb\xbfWF|EMP|QA-01\r", 18));
  c = compare(bom.data(), bom.size(), true);
  assert(c.leadingUtf8Bom);
  assert(!c.currentFirst.strictPrefix && c.currentFirst.kind == Kind::OTHER);
  assert(!c.archivedFirst.strictPrefix && c.archivedFirst.kind == Kind::OTHER);
}

static void timingAndSegmentAggregationTests() {
  auto fragmented = bytes("WF|EMP|QA\r");
  auto tail = bytes("WF|OPID|42\r", 100);
  fragmented.insert(fragmented.end(), tail.begin(), tail.end());
  auto c = compare(fragmented.data(), fragmented.size(), true);
  assert(c.currentSegmentCount == 2 && c.archivedSegmentCount == 2);
  const uint8_t mask = kindBit(Kind::EMPLOYEE) | kindBit(Kind::OPID);
  assert(c.currentKindMask == mask && c.archivedKindMask == mask);
  assert(c.currentFirst.kind == Kind::EMPLOYEE && c.archivedFirst.kind == Kind::EMPLOYEE);
  assert(c.currentFirst.end == End::CR_LF && c.archivedFirst.end == End::QUIET_GAP);
  assert(c.currentEndReason == End::CR_LF && c.archivedEndReason == End::QUIET_GAP);
  assert(!c.businessDispatchPerformed);

  // A quiet gap at exactly 50 ms splits the same stream under both policies.
  auto exactGap = bytes("WF|EMP|A");
  auto next = bytes("WF|OP|B\r", 58); // first byte at 0, gap is exactly 50 ms.
  exactGap.insert(exactGap.end(), next.begin(), next.end());
  c = compare(exactGap.data(), exactGap.size(), true);
  assert(c.currentSegmentCount == 2 && c.archivedSegmentCount == 2);
  assert(c.currentFirst.end == End::QUIET_GAP && c.archivedFirst.end == End::QUIET_GAP);
  assert(c.currentKindMask == (kindBit(Kind::EMPLOYEE) | kindBit(Kind::LEGACY_OPERATION)));
}

static void boundedInputAndGuardTests() {
  std::string tooLong = "WF|EMP|" + std::string(kMaxFrameBytes, 'A');
  auto over = bytes(tooLong);
  auto c = compare(over.data(), over.size(), true);
  assert(c.currentFirst.overflow && c.currentFirst.end == End::OVERFLOW);
  assert(c.archivedFirst.end == End::BUFFER_FULL);
  assert(c.archivedSegmentCount == 2);
  assert(!c.businessDispatchPerformed);

  auto oversized = bytes(std::string(kMaxInputBytes + 1, 'A'));
  c = compare(oversized.data(), oversized.size(), true);
  assert(c.inputOversize && c.inputTruncated && c.capturedBytes == kMaxInputBytes);
  assert(c.currentFirst.overflow);
  assert(!c.businessDispatchPerformed);

  auto malformed = bytes(std::string("WF|EMP|A\0B\t\r\n", 13));
  c = compare(malformed.data(), malformed.size(), true);
  assert(c.nulCount == 1 && c.crCount == 1 && c.lfCount == 1);
  assert(c.controlCount >= 3);
  assert(!c.businessDispatchPerformed);

  const Guards guardCases[] = {
      {true, false, false, false},  // scanner rest window
      {false, true, false, false},  // safe mode
      {false, false, true, false},  // OTA install
      {false, false, false, true},  // unresolved transaction context
  };
  auto valid = bytes("WF|EMP|QA-02\r");
  for (const Guards& guard : guardCases) {
    c = compare(valid.data(), valid.size(), true, guard);
    assert(c.currentFirst.strictPrefix && c.archivedFirst.strictPrefix);
    assert(c.guardsBlockDispatch);
    assert(!c.businessDispatchPerformed);
  }
  const Guards clear{};
  c = compare(valid.data(), valid.size(), true, clear);
  assert(!c.guardsBlockDispatch);
  assert(!c.businessDispatchPerformed); // comparison never calls handlers.
}

int main() {
  strictAsciiAndUtf8PrefixTests();
  timingAndSegmentAggregationTests();
  boundedInputAndGuardTests();
  std::puts("bounded scanner framer comparison: PASS (metadata only; no dispatch)");
}
