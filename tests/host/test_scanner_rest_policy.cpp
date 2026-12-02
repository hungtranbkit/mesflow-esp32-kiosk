#include <cassert>
#include <cstdio>
#include "mesflow_scanner_rest_policy.h"

int main() {
  using namespace mfscan;
  const Config c{true, 22 * 60, 6 * 60};
  assert(!suppressed(c, true, 21 * 60 + 59));
  assert(suppressed(c, true, 22 * 60));
  assert(suppressed(c, true, 23 * 60 + 59));
  assert(suppressed(c, true, 0));
  assert(suppressed(c, true, 5 * 60 + 59));
  assert(!suppressed(c, true, 6 * 60));
  assert(!suppressed(c, false, 23 * 60));
  assert(!suppressed(Config{false, 1320, 360}, true, 1380));
  assert(!suppressed(Config{true, 360, 360}, true, 360));
  assert(suppressed(Config{true, 480, 1020}, true, 600));
  assert(!suppressed(Config{true, 480, 1020}, true, 1020));
  assert(!suppressed(Config{true, 1440, 360}, true, 1380));
  assert(suppressed(c, true, 1380));
  assert(!suppressed(c, true, 600));
  assert(elapsed(0xfffffff0u, 0x00000020u, 40u));
  assert(!elapsed(0xfffffff0u, 0x00000010u, 40u));

  int failed = 0;
  int checked = 0;
  const auto check = [&](bool condition, const char* label) {
    ++checked;
    if (!condition) {
      ++failed;
      std::printf("FAIL %s\n", label);
    }
  };

  check(mfscan::leavingSuppressedWindow(true, false),
        "rest exit starts quiet-boundary discard");
  check(!mfscan::leavingSuppressedWindow(false, false),
        "normal active window has no boundary discard");
  check(mfscan::inputSuppressed(false, true),
        "queued bytes at rest boundary remain diagnostic-only");
  check(mfscan::inputSuppressed(true, false),
        "scheduled rest remains diagnostic-only");
  check(!mfscan::inputSuppressed(false, false),
        "dispatch may resume only after rest and boundary discard end");
  check(mfscan::suppressed({true, 22 * 60, 6 * 60}, true, 23 * 60),
        "configured overnight rest schedule is unchanged");
  check(!mfscan::suppressed({true, 22 * 60, 6 * 60}, true, 6 * 60),
        "configured rest end remains exclusive");

  std::printf("16 legacy schedule + %d/%d scanner rest-boundary checks passed\n",
              checked - failed, checked);
  return failed ? 1 : 0;
}
