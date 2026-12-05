// Behavioral tests for the working-set REPLACE validator (mesflow_working_set.h).
#include <cassert>
#include <cstdio>
#include <cstring>
#include "mesflow_working_set.h"
using mfws::Verdict;

static mfws::Meta good(size_t rows) {
  mfws::Meta m; m.mode = "REPLACE"; m.schema = 1; m.revision = "abc123"; m.capacity = 320;
  m.selectedTotal = static_cast<long>(rows); m.rows = rows; m.generatedAt = "2026-12-05T03:00:00.000000+00:00";
  m.eligibleTotal = static_cast<long>(rows) + 7;
  return m;
}
static mfws::Row row(long id) {
  mfws::Row r; r.id = id; r.qr = "WF|OPID|1"; r.code = "OP1"; r.station = "ST-1"; r.hasAlias = true; r.alias = 0; return r;
}
int main() {
  const char* last = "2026-12-05T02:00:00.000000+00:00";
  assert(mfws::checkMeta(good(320), 320, last) == Verdict::OK);
  assert(mfws::checkMeta(good(0), 320, last) == Verdict::OK);        // zero eligible = valid empty REPLACE
  assert(mfws::checkMeta(good(5), 320, "") == Verdict::OK);          // first payload after boot
  auto m = good(5); m.mode = "DELTA";        assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_MODE);
  m = good(5); m.seqValid = false;           assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_COUNTERS);
  m = good(5); m.eligibleTotal = 4;          assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_COUNTERS);
  m = good(5); m.eligibleTotal = -1;         assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_COUNTERS);   // missing/non-integer
  m = good(5); m.eligibleTotal = 5;          assert(mfws::checkMeta(m, 320, last) == Verdict::OK);
  m = good(5); m.generatedAt = "2028-02-29T03:00:00+00:00"; assert(mfws::checkMeta(m, 320, last) == Verdict::OK);  // leap day
  m = good(5); m.generatedAt = "2000-02-29T03:00:00+00:00"; assert(mfws::checkMeta(m, 320, "") == Verdict::OK);
  m = good(5); m.mode = nullptr;             assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_MODE);
  m = good(5); m.schema = 2;                 assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_SCHEMA);
  m = good(5); m.revision = "";              assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_REVISION);
  char longRev[80]; std::memset(longRev, 'r', 79); longRev[79] = 0;
  m = good(5); m.revision = longRev;         assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_REVISION);
  m = good(5); m.capacity = 120;             assert(mfws::checkMeta(m, 320, last) == Verdict::CAPACITY_MISMATCH);
  m = good(321); m.capacity = 320;           assert(mfws::checkMeta(m, 320, last) == Verdict::OVER_CAPACITY);
  m = good(5); m.selectedTotal = 6;          assert(mfws::checkMeta(m, 320, last) == Verdict::COUNT_MISMATCH);  // truncated body
  m = good(5); m.selectedTotal = -1;         assert(mfws::checkMeta(m, 320, last) == Verdict::COUNT_MISMATCH);  // field missing
  m = good(5); m.generatedAt = "2026-12-05T01:59:59.000000+00:00";
  assert(mfws::checkMeta(m, 320, last) == Verdict::STALE);
  m.generatedAt = last;                      assert(mfws::checkMeta(m, 320, last) == Verdict::OK);   // same payload again
  for (const char* bad : {"garbage", "", "2026-12-05T03:00:00", "2026-12-05T03:00:00+07:00",
                          "2026-12-05 03:00:00+00:00", "2026-12-05T03:00:00.+00:00", "2026-12-05T03:00:00.1234567+00:00",
                          "2026-12-05T03:0x:00+00:00", "2026-99-99T88:88:88+00:00", "2026-00-05T03:00:00+00:00",
                          "2026-12-00T03:00:00+00:00", "2026-12-32T03:00:00+00:00", "2026-12-05T24:00:00+00:00",
                          "2026-12-05T23:60:00+00:00", "2026-12-05T23:59:60+00:00", "2026-02-29T03:00:00+00:00",
                          "2026-02-31T03:00:00+00:00", "2026-04-31T03:00:00+00:00", "2100-02-29T03:00:00+00:00",
                          "0000-02-29T03:00:00+00:00", "0000-01-01T00:00:00+00:00"}) {
    m.generatedAt = bad;                     assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_GENERATED_AT);
  }
  m.generatedAt = nullptr;                   assert(mfws::checkMeta(m, 320, last) == Verdict::BAD_GENERATED_AT);   // missing
  // isoformat() drops zero microseconds: lengths differ, order must not.
  m.generatedAt = "2026-12-05T02:00:00+00:00";               assert(mfws::checkMeta(m, 320, last) == Verdict::OK);
  m.generatedAt = "2026-12-05T01:59:59.999999+00:00";        assert(mfws::checkMeta(m, 320, "2026-12-05T02:00:00+00:00") == Verdict::STALE);
  m.generatedAt = "2026-12-05T02:00:00.5+00:00";             assert(mfws::checkMeta(m, 320, "2026-12-05T02:00:00+00:00") == Verdict::OK);
  m.generatedAt = "2026-12-05T02:00:00+00:00";               assert(mfws::checkMeta(m, 320, "2026-12-05T02:00:00.000001+00:00") == Verdict::STALE);
  assert(mfws::shapeVerdict(false, false) == Verdict::OK);   // old server: key absent
  assert(mfws::shapeVerdict(true, true) == Verdict::OK);
  assert(mfws::shapeVerdict(true, false) == Verdict::BAD_SHAPE);   // [], null, 7, "x"

  assert(mfws::checkRow(row(7), "ST-1", 96) == Verdict::OK);
  auto r = row(0);                           assert(mfws::checkRow(r, "ST-1", 96) == Verdict::BAD_ID);
  r = row(-3);                               assert(mfws::checkRow(r, "ST-1", 96) == Verdict::BAD_ID);
  r = row(2147483648L);                      assert(mfws::checkRow(r, "ST-1", 96) == Verdict::BAD_ID);
  r = row(7); r.qr = "";                     assert(mfws::checkRow(r, "ST-1", 96) == Verdict::BAD_QR);
  char big[100]; std::memset(big, 'Q', 99); big[99] = 0;
  r = row(7); r.qr = big;                    assert(mfws::checkRow(r, "ST-1", 96) == Verdict::BAD_QR);  // would truncate
  r = row(7); r.code = big;                  assert(mfws::checkRow(r, "ST-1", 96) == Verdict::BAD_CODE);
  r = row(7); r.code = "";                   assert(mfws::checkRow(r, "ST-1", 96) == Verdict::OK);
  r = row(7); r.station = "ST-2";            assert(mfws::checkRow(r, "ST-1", 96) == Verdict::BAD_STATION);
  r = row(7); r.hasAlias = false;            assert(mfws::checkRow(r, "ST-1", 96) == Verdict::BAD_ALIAS);  // missing alias_flags
  r = row(7); r.alias = 8;                   assert(mfws::checkRow(r, "ST-1", 96) == Verdict::BAD_ALIAS);
  r = row(7); r.alias = 7;                   assert(mfws::checkRow(r, "ST-1", 96) == Verdict::OK);

  int32_t ids[] = {5, 3, 9, 3}; assert(mfws::hasDuplicate(ids, 4));
  int32_t uniq[] = {5, 3, 9};   assert(!mfws::hasDuplicate(uniq, 3));
  assert(!mfws::hasDuplicate(uniq, 0));

  assert(mfws::learnable("PLANNED", "IN_PROGRESS") && mfws::learnable("IN_PROGRESS", "IN_PROGRESS"));
  assert(!mfws::learnable("COMPLETED", "IN_PROGRESS") && !mfws::learnable("CANCELLED", "IN_PROGRESS"));
  assert(!mfws::learnable("PLANNED", "PAUSED"));
  assert(mfws::learnable(nullptr, nullptr));   // older server: legacy behaviour
  // Server verdict wins over any status reasoning (PAUSED, OPEN, future states).
  assert(!mfws::learnable("PAUSED", "IN_PROGRESS", 0) && !mfws::learnable("SOMETHING_NEW", "IN_PROGRESS", 0));
  assert(mfws::learnable("PLANNED", "IN_PROGRESS", 1) && !mfws::learnable(nullptr, nullptr, 0));
  std::puts("working set REPLACE validation: PASS");
}
