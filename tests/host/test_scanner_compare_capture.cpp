#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>

#include "mesflow_scanner_compare_capture.h"

using namespace mfscancap;

static void compareOneObservedFrameWithoutDispatch() {
  Capture capture;
  Guards clear{};
  assert(capture.arm(100, clear));
  const std::string frame = "WF|EMP|QA-TEST-000001\r\n";
  uint32_t at = 100;
  for (unsigned char byte : frame) capture.push(byte, at++);
  assert(capture.state() == State::ARMED);
  assert(capture.poll(at + 48, clear) == Poll::WAITING);
  assert(capture.poll(at + 49, clear) == Poll::COMPLETE);
  const auto* result = capture.result();
  assert(result && result->currentFirst.kind == mfframecmp::Kind::EMPLOYEE);
  assert(result->archivedFirst.kind == mfframecmp::Kind::EMPLOYEE);
  assert(!result->businessDispatchPerformed);
  assert(capture.bufferCleared());
}

static void guardChangeAbortsAndDiscardsPartialFrame() {
  Capture capture;
  Guards clear{};
  Guards initiallyBusy{}; initiallyBusy.transactionPending = true;
  assert(!capture.arm(5, initiallyBusy));
  assert(capture.state() == State::IDLE && capture.bufferCleared());
  assert(capture.arm(10, clear));
  for (unsigned char byte : std::string("WF|EMP|QA")) capture.push(byte, 20);
  Guards nowRest{}; nowRest.restSuppressed = true;
  assert(capture.poll(30, nowRest) == Poll::ABORTED);
  assert(capture.state() == State::ABORTED);
  assert(capture.result() == nullptr);
  assert(capture.bufferCleared());
}

static void timeoutAndOverflowAreBounded() {
  Capture empty;
  assert(empty.arm(100, Guards{}));
  assert(empty.poll(Capture::kMaxArmMs, Guards{}) == Poll::WAITING);
  assert(empty.poll(100 + Capture::kMaxArmMs, Guards{}) == Poll::EXPIRED);
  assert(empty.bufferCleared());

  Capture over;
  assert(over.arm(0, Guards{}));
  for (size_t i = 0; i < mfframecmp::kMaxInputBytes + 8; ++i)
    over.push('A', static_cast<uint32_t>(i));
  assert(over.poll(600, Guards{}) == Poll::COMPLETE);
  assert(over.result() && over.result()->inputOversize);
  assert(!over.result()->businessDispatchPerformed);
  assert(over.bufferCleared());
}

int main() {
  compareOneObservedFrameWithoutDispatch();
  guardChangeAbortsAndDiscardsPartialFrame();
  timeoutAndOverflowAreBounded();
  std::puts("one-shot scanner compare capture: PASS");
}
