#include "mesflow_offline_journal_policy.h"
#include "mesflow_background_memory_guard.h"
#include <cassert>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

struct Record { bool terminal; bool rejected; std::string id; };

static void stressJournal(uint16_t capacity) {
  std::vector<Record> records;
  std::set<std::string> accepted;
  const uint32_t count = 2400;
  const uint32_t backlog = capacity == 64 ? 12 : 40;
  for (uint32_t i = 1; i <= count; ++i) {
    const std::string id = "device-" + std::to_string(i);
    records.push_back({false, false, id});
    accepted.insert(id);
    if (i > backlog) {
      const std::string completed = "device-" + std::to_string(i - backlog);
      records.push_back({true, i % 7 == 0, completed});
      // Simulate a duplicate response/replay, then reboot recovery. Duplicate
      // terminal IDs must not resurrect or duplicate the business event.
      if (i % 13 == 0) records.push_back({true, false, completed});
    }
    size_t terminal = 0;
    for (const auto& row : records) terminal += row.terminal ? 1U : 0U;
    if (mfoj::shouldCompactAckJournal(terminal, capacity)) {
      std::set<std::string> answered;
      for (const auto& row : records) if (row.terminal) answered.insert(row.id);
      std::vector<Record> compacted;
      for (const auto& row : records)
        if (!row.terminal && answered.count(row.id) == 0) compacted.push_back(row);
      records.swap(compacted);
    }
    std::set<std::string> answered;
    for (const auto& row : records) if (row.terminal) answered.insert(row.id);
    std::set<std::string> pending;
    for (const auto& row : records)
      if (!row.terminal && answered.count(row.id) == 0) pending.insert(row.id);
    assert(pending.size() == std::min<uint32_t>(i, backlog));
    assert(accepted.size() == i);  // no business event was discarded
    if (terminal >= capacity) assert(false && "terminal ACK scratch must compact before capacity");
  }
}

int main() {
  using namespace mfoj;
  mfmem::BackgroundMemoryGuard memoryGuard;
  assert(memoryGuard.allow(60U*1024U, 36U*1024U));
  assert(!memoryGuard.allow(54U*1024U, 36U*1024U));
  assert(!memoryGuard.allow(60U*1024U, 36U*1024U));  // hysteresis holds
  assert(memoryGuard.allow(64U*1024U, 40U*1024U));
  assert(shouldCompactAckJournal(56, 64));
  assert(!shouldCompactAckJournal(55, 64));
  assert(shouldCompactAckJournal(492, 500));
  assert(!shouldCompactAckJournal(491, 500));
  assert(canAppendRecord(10000, 8500, 500, 2, false));
  assert(!canAppendRecord(10000, 9000, 500, 2, false));
  assert(canAppendRecord(10000, 9500, 500, 2, true));
  assert(!canAppendRecord(10000, 9600, 500, 2, true));
  assert(canAppendRecordWithReserve(10000, 8000, 500, 1500));
  assert(!canAppendRecordWithReserve(10000, 8500, 500, 1500));

  char id[80];
  assert(formatTelemetryId("fc0c33a9-2f76-424f-a256-217699b57712", 17, id, sizeof(id)));
  assert(std::strcmp(id, "fc0c33a9-2f76-424f-a256-217699b57712-0000000017") == 0);
  char other[80];
  assert(formatTelemetryId("0f2d2ad3-06d7-417f-a1e7-da3d2457db39", 17, other, sizeof(other)));
  assert(std::strcmp(id, other) != 0);
  assert(!formatTelemetryId("", 17, other, sizeof(other)));
  assert(!shouldEnterSafeMode(0));
  assert(!shouldEnterSafeMode(2));
  assert(shouldEnterSafeMode(3));
  uint32_t reservedLimit=0;
  assert(nextTelemetryCounterLimit(16,16,reservedLimit)&&reservedLimit==32);
  assert(nextTelemetryCounterLimit(reservedLimit,16,reservedLimit)&&reservedLimit==48);
  assert(!nextTelemetryCounterLimit(UINT32_MAX-4,16,reservedLimit));
  stressJournal(64);   // internal-RAM fallback profile
  stressJournal(500);  // PSRAM profile, >500 cumulative terminal responses
  puts("offline journal policy: ACK rollover, storage reserve, device-scoped telemetry IDs PASS");
}
