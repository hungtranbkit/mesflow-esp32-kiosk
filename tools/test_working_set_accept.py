"""Behavioural test of the REAL working-set acceptance code on REAL JSON.

Extracts acceptCatalogOperations() + validateWorkingSetReplace() verbatim
from esp/mesflow_app.cpp and compiles them on the host against the pinned
ArduinoJson (7.4.3) with minimal stubs. Each payload is deserialized exactly
as the catalog job does; a rejected payload must return false, remove the
download temp file and fail the job, so nothing is staged and the previous
cache, journal and sessions stay (publish is covered by
test_catalog_background_job `ws_invalid`). Synthetic data only.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()


def arduinojson_src():
    for cand in (os.environ.get("ARDUINOJSON_SRC"), str(Path.home() / "Arduino/libraries/ArduinoJson/src")):
        if cand and (Path(cand) / "ArduinoJson.h").exists():
            return cand
    return None


def extract():
    a = SOURCE.index("bool validateWorkingSetReplace(const CatalogJobInput&, CatalogJobOutput&, JsonDocument&, JsonObject,")
    b = SOURCE.index("static mfcatjob::Owner catalogJobOwner;")
    return SOURCE[a:b]


HARNESS = r"""
#include <ArduinoJson.h>
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "mesflow_operation_cache.h"
#include "mesflow_working_set.h"
using CachedOperation = mfoc::Operation;
struct CatalogJobInput { char stationCode[16] = "CUT"; uint16_t operationCapacity = 3; uint32_t allocCaps = 0;
                         char lastGeneratedAt[40] = ""; };
struct CatalogJobOutput { std::string stage; char generatedAt[40] = ""; };
static void catalogJobFail(CatalogJobOutput& o, const char* st, const char*) { o.stage = st; }
static void catalogJobLog(CatalogJobOutput&, const char*, ...) {}
static int removes = 0;
static struct { bool remove(const char*) { ++removes; return true; } } LittleFS;
static void* heap_caps_malloc(size_t n, uint32_t) { return std::malloc(n); }
static void heap_caps_free(void* p) { std::free(p); }
static void safeCopy(char* d, size_t n, const char* s) { std::snprintf(d, n, "%s", s ? s : ""); }
@@EXTRACT@@
static const char* TS = "2026-12-05T03:00:00.123456+00:00";
static std::string row(int id, const char* extra = "", const char* alias = "\"alias_flags\":0") {
  char b[256]; std::snprintf(b, sizeof b, "{\"id\":%d,\"qr\":\"WF|OP|S-%d\",\"code\":\"S-%d\",\"station_code\":\"CUT\",%s%s}",
                             id, id, id, alias, extra); return b; }
static std::string ws(const std::string& rows, int selected, const char* cap = "3", const char* mode = "REPLACE",
                      const char* ts = TS, const char* seq = "null", const char* eligible = "1185") {
  return std::string("{\"generated_at\":\"") + ts + "\",\"employees\":[],\"working_set\":{\"schema\":1,\"mode\":\"" + mode +
         "\",\"revision\":\"r1\",\"capacity\":" + cap + ",\"selected_total\":" + std::to_string(selected) +
         ",\"seq\":" + seq + ",\"eligible_total\":" + eligible + ",\"upserts\":[" + rows + "]}}";
}
static size_t lastRows = 0;
static bool accept(const std::string& body, CatalogJobInput in, std::string* stage = nullptr, std::string* gen = nullptr) {
  JsonDocument doc; assert(!deserializeJson(doc, body));
  CatalogJobOutput out; JsonArray ops; const int before = removes;
  const bool ok = acceptCatalogOperations(in, out, doc, "/tmp-download", ops);
  assert(ok == (removes == before));                 // reject <=> temp removed, nothing kept
  assert(ok == out.stage.empty());
  if (stage) *stage = out.stage;
  if (gen) *gen = out.generatedAt;
  lastRows = ok ? ops.size() : 0;
  return ok;
}
int main() {
  CatalogJobInput in;
  const std::string three = row(1) + "," + row(2) + "," + row(3);
  std::string st, gen;
  assert(accept(ws(three, 3), in, &st, &gen) && lastRows == 3 && gen == TS);
  assert(accept(ws("", 0), in) && lastRows == 0);                                  // valid empty / zero eligible
  // old server: no working_set key -> legacy operations array
  assert(accept("{\"employees\":[],\"operations\":[{\"id\":7}]}", in) && lastRows == 1);
  // malformed shapes are NOT an old server
  for (const char* v : {"[]", "null", "7", "\"x\"", "true"}) {
    assert(!accept(std::string("{\"generated_at\":\"") + TS + "\",\"operations\":[{\"id\":7}],\"working_set\":" + v + "}", in, &st));
    assert(st == "fail-working-set-invalid");
  }
  assert(!accept(ws(three, 3, "3", "DELTA"), in, &st) && st == "fail-working-set-mode");
  std::string four = three + "," + row(4);
  assert(!accept(ws(four, 4), in, &st) && st == "fail-working-set-invalid");        // oversize
  assert(!accept(ws(three, 4), in));                                                // truncated body
  assert(!accept(ws(three, 3, "320"), in));                                         // capacity mismatch
  assert(!accept(ws(three, 3, "3.5"), in) && !accept(ws(three, 3, "\"3\""), in));   // non-integer capacity
  assert(!accept(ws(row(1) + "," + row(1) + "," + row(2), 3), in));                 // duplicate id
  assert(!accept(ws(row(1) + "," + row(2, "", "\"x\":1") + "," + row(3), 3), in)); // missing alias_flags
  assert(!accept(ws(row(1) + "," + row(2, "", "\"alias_flags\":8") + "," + row(3), 3), in));
  assert(!accept(ws(row(1) + "," + row(2, "", "\"alias_flags\":1.5") + "," + row(3), 3), in));
  assert(!accept(ws(three, 3, "3", "REPLACE", "garbage"), in));
  assert(!accept(ws(three, 3, "3", "REPLACE", "2026-99-99T88:88:88+00:00"), in));
  assert(!accept(ws(three, 3, "3", "REPLACE", "2026-02-31T03:00:00+00:00"), in));
  assert(accept(ws(three, 3, "3", "REPLACE", TS, "12"), in));                       // DELTA-capable server seq
  for (const char* seq : {"0", "-1", "1.5", "\"7\""}) assert(!accept(ws(three, 3, "3", "REPLACE", TS, seq), in));
  {  // seq key missing entirely (not null) is rejected
    std::string body = ws(three, 3);
    const std::string key = "\"seq\":null,";
    body.erase(body.find(key), key.size());
    assert(!accept(body, in));
  }
  for (const char* el : {"2", "\"9\"", "3.5", "null"}) assert(!accept(ws(three, 3, "3", "REPLACE", TS, "null", el), in));
  std::snprintf(in.lastGeneratedAt, sizeof in.lastGeneratedAt, "%s", "2026-12-05T04:00:00+00:00");
  assert(!accept(ws(three, 3), in, &st) && st == "fail-working-set-invalid");       // stale
  std::snprintf(in.lastGeneratedAt, sizeof in.lastGeneratedAt, "%s", "2026-12-05T02:00:00+00:00");
  assert(accept(ws(three, 3), in));
  std::puts("working set acceptance on real JSON: PASS");
}
"""


class WorkingSetAcceptTest(unittest.TestCase):
    def test_real_acceptance_code_on_real_json(self):
        src = arduinojson_src()
        if not src:
            self.skipTest("ArduinoJson not found (set ARDUINOJSON_SRC)")
        with tempfile.TemporaryDirectory() as tmp:
            cpp = Path(tmp) / "accept.cpp"
            cpp.write_text(HARNESS.replace("@@EXTRACT@@", extract()))
            exe = Path(tmp) / "accept"
            subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-I", src,
                            "-I", str(ROOT / "esp"), str(cpp), "-o", str(exe)], check=True)
            out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(out.returncode, 0, out.stderr)
            self.assertIn("PASS", out.stdout)


if __name__ == "__main__":
    unittest.main()
