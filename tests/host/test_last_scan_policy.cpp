// Redacted last-scan summary and lookup-result policy; no scanner/device/network.
#include <cstdio>
#include <cstring>
#include "mesflow_last_scan_policy.h"

int main() {
  using namespace mfls;
  int failures = 0, checks = 0;
  auto check = [&](bool ok, const char* what) { ++checks; if (!ok) { ++failures; std::printf("FAIL %s\n", what); } };
  const uint8_t employee[] = "WF|EMP|EMPLOYEE-4821\r";
  auto emp = summarize(employee, sizeof(employee) - 1, 256);
  check(emp.kind == Kind::EMPLOYEE, "employee classification");
  check(std::strcmp(emp.preview, "EMP **21") == 0, "employee identifier masked");

  const uint8_t legacy[] = {'W','F','|','O','P','|','N','E','W','A','R','K',' ',0x47,0x48,0,0,' ',0x43,0,0,' ',0x54,0x41,0x59,'-','K','M','-','9','6','7','-','2','3','2','0','0','6','L','-','0','1','-','O','P','0','1','\r'};
  auto old = summarize(legacy, sizeof(legacy), 256);
  check(old.kind == Kind::LEGACY_OPERATION, "legacy QR with UTF-8/NUL classification");
  check(std::strcmp(old.preview, "OP01") == 0, "legacy free-text name is not exposed");

  const uint8_t opid[] = "WF|OPID|3730\r";
  auto id = summarize(opid, sizeof(opid) - 1, 256);
  check(id.kind == Kind::OPID && std::strcmp(id.preview, "OPID 3730") == 0, "OPID preview");

  const uint8_t unknown[] = "random-private-payload\r";
  auto other = summarize(unknown, sizeof(unknown) - 1, 256);
  check(other.kind == Kind::OTHER && std::strcmp(other.preview, "OTHER QR") == 0, "unknown payload hidden");
  auto huge = summarize(unknown, sizeof(unknown) - 1, 8);
  check(huge.kind == Kind::OVERSIZE, "oversized frame fails closed");
  check(lookupResult(404, false, true) == Result::NOT_FOUND, "HTTP 404");
  check(lookupResult(-1, false, true) == Result::API_ERROR, "transport failure");
  check(lookupResult(200, true, true) == Result::SUCCESS, "accepted lookup");
  check(lookupResult(0, false, false) == Result::REJECTED, "no lookup attempt");
  check(lookupResult(0, true, false) == Result::SUCCESS, "accepted offline cache lookup");
  check(lookupResult(404, false, true) == Result::NOT_FOUND, "404 remains not found");
  check(std::strcmp(resultName(Result::REST), "REST_SUPPRESSED") == 0, "rest result explicit");
  check(std::strcmp(sourceName(Source::UART), "UART") == 0, "UART source distinct");
  check(std::strcmp(sourceName(Source::USB_VIRTUAL), "USB_VIRTUAL") == 0, "injection source distinct");
  std::printf("%d/%d last-scan policy checks passed\n", checks - failures, checks);
  return failures ? 1 : 0;
}
