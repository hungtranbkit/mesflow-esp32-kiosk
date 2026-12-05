// Host test: QR diagnostic ring (sanitizing, validation, bounds, screen).
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include "mesflow_qr_diag.h"
using namespace mfqrdiag;

static Entry in(const std::string& s, bool overflow = false, const char* why = "CR") {
  return inspect(reinterpret_cast<const uint8_t*>(s.data()), s.size(), static_cast<uint32_t>(s.size()) + (overflow ? 40 : 0),
                 overflow, why, 1000);
}
static bool has(const char* hay, const char* needle) { return std::strstr(hay, needle) != nullptr; }

int main() {
  // Normal flow: badge (masked, even in debug) and operation (full in debug only).
  Entry emp = in("WF|EMP|NV004321\r\n");
  assert(emp.employee && emp.validity == Validity::OK && emp.cr && emp.lf && emp.dataBytes == 15);
  assert(std::string(emp.masked) == "WF|EMP|**21" && !emp.full[0] && !has(emp.masked, "4321"));
  Entry op = in("WF|OPID|3584\r");
  assert(op.validity == Validity::OK && op.cr && !op.lf && std::string(op.full) == "WF|OPID|3584");
  Entry legacy = in("WF|OP|PO-2411-LASER-CUT-OP0012\n");
  assert(legacy.validity == Validity::OK && legacy.lf && std::string(legacy.full) == "WF|OP|PO-2411-LASER-CUT-OP0012");
  assert(std::string(legacy.masked) == "WF|OP|**OP0012");
  // Outside debug no operation payload is ever shown whole, however short.
  assert(std::string(op.masked) == "WF|OPID|**" && std::string(in("WF|OPID|1234567").masked) == "WF|OPID|**567");
  assert(std::string(in("WF|OP|A-OP01").masked) == "WF|OP|**P01" && std::string(in("WF|OP|X1").masked) == "WF|OP|**");
  for (const char* q : {"WF|OPID|3584", "WF|OPID|1234567", "WF|OP|A-OP01", "WF|OP|PO-2411-LASER-CUT-OP0012"}) {
    Entry e = in(q); assert(std::string(e.masked) != q && std::string(e.full) == q);
  }
  // Short / empty.
  assert(in("WF|EMP|").validity == Validity::TOO_SHORT && std::string(in("WF|EMP|").masked) == "WF|EMP|**");
  assert(in("WF|OPID|").validity == Validity::TOO_SHORT);
  assert(in("WF|").validity == Validity::TOO_SHORT && in("12").validity == Validity::TOO_SHORT);
  assert(in("\r\n").validity == Validity::EMPTY && in("\r\n").dataBytes == 0);
  // Malformed.
  assert(in("WF|OPID|35A4").validity == Validity::MALFORMED);
  assert(in("WF|OPID|123456789").validity == Validity::MALFORMED);
  assert(in("WF|XYZ|1").validity == Validity::MALFORMED);
  // Partial / truncated frame (scanner sent more than the buffer): flagged, never OK.
  Entry part = in("WF|OPID|35", true, "OVERFLOW");
  assert(part.truncated && part.validity == Validity::TRUNCATED && part.bytes == 10 + 40);
  // Control / NUL bytes inside payload.
  std::string nul("WF|OPID|35\0" "84", 13);
  Entry bad = in(nul);
  assert(bad.validity == Validity::BAD_BYTES && bad.controls == 1 && has(bad.full, "35.84"));
  // UTF-8 legacy label: counted, rendered with '~', never raw multibyte on the LCD.
  Entry utf = in("WF|OP|Cắt laser-OP0007\r\n");
  assert(utf.validity == Validity::OK && utf.nonAscii == 3 && has(utf.full, "C~~~t laser"));
  // Non-MESFlow barcode / URL: class and length only, no content.
  Entry url = in("https://example.invalid/person/123456");
  assert(url.validity == Validity::NOT_MESFLOW && !url.full[0] && has(url.masked, "37 B"));
  // Credentials are never stored, whatever the case.
  for (const char* s : {"WIFI:S:KIMEX;T:WPA;P:dummy-synthetic;;", "WF|OP|x?token=abc", "Bearer abc.def", "PASSWORD=dummy"}) {
    Entry sec = in(s);
    assert(sec.validity == Validity::SECRET && !sec.full[0] && !has(sec.masked, "dummy") && !has(sec.masked, "abc"));
  }
  // Long payload is bounded with a visible "+.." marker.
  std::string longOp = "WF|OP|" + std::string(80, 'A') + "-OP0001";
  Entry lo = in(longOp);
  assert(std::strlen(lo.full) < TEXT && has(lo.full, "+.."));

  // Ring: bounded, newest first, duplicates kept as separate frames with their result.
  Ring r;
  uint32_t first = r.record(in("WF|OPID|1"));
  for (int i = 0; i < 10; ++i) r.record(in("WF|OPID|" + std::to_string(100 + i)));
  assert(r.count() == CAPACITY && std::string(r.at(0)->full) == "WF|OPID|109");
  assert(std::string(r.at(CAPACITY - 1)->full) == "WF|OPID|102" && !r.at(CAPACITY));
  r.finish(first, "SUCCESS", 200, 10, false);                 // evicted: no effect, no crash
  uint32_t a = r.record(in("WF|OPID|3584")), b = r.record(in("WF|OPID|3584"));
  r.finish(a, "SUCCESS", 200, 2539, false); r.finish(b, "DUPLICATE", 0, 0, false);
  assert(std::string(r.at(0)->result) == "DUPLICATE" && std::string(r.at(1)->result) == "SUCCESS" && r.at(1)->http == 200);
  uint32_t d = r.record(in("WF|OPID|7")); r.finish(d, "DIAG_ONLY", 0, 0, true);
  assert(r.at(0)->diagOnly && r.at(0)->finished);
  r.clear(); assert(r.count() == 0);

  // Screen: temporary, debug always off on open, explicit toggle, idle exit.
  Screen s; s.open(0); assert(s.active && !s.debug);
  assert(s.key('0', 3, 10) && s.debug);
  assert(s.key('1', 3, 20) && s.age == 1 && s.key('1', 3, 30) && s.age == 2 && s.key('1', 3, 40) && s.age == 2);
  assert(s.key('3', 3, 50) && s.age == 1);
  assert(!s.idleExpired(50 + IDLE_EXIT_MS - 1) && s.idleExpired(50 + IDLE_EXIT_MS));
  assert(!s.key('#', 3, 60) && !s.active && !s.debug);
  s.open(70); assert(!s.debug);                                 // debug never persists
  std::puts("qr diag: normal, short, malformed, partial, NUL, UTF-8, CR/LF, URL, secrets, ring, duplicate, screen PASS");
}
