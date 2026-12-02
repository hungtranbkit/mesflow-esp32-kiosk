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
  char unknownRow[64] = {};
  formatUnknownStatusRow(unknownRow, sizeof(unknownRow), Source::UART, 14, 3);
  check(std::strcmp(unknownRow, "UART OTHER QR 14B UNKNOWN_QR") == 0,
        "unknown scan status is stable and shows only safe type, byte count, and result");
  char unknownRowLater[64] = {};
  formatUnknownStatusRow(unknownRowLater, sizeof(unknownRowLater), Source::UART, 14, 59);
  check(std::strcmp(unknownRow, unknownRowLater) == 0,
        "one-second age changes do not alter unknown status text");
  char ready[64] = {};
  formatReadyDetailRow(ready, sizeof(ready), false, false, 0, 0,
                       Source::UART, Result::NONE, "", 0, 0);
  check(std::strcmp(ready, "UART: 0 BYTE · CHUA NHAN MA") == 0,
        "READY starts with no-frame status");
  formatReadyDetailRow(ready, sizeof(ready), true, false, 14, 0,
                       Source::UART, Result::UNKNOWN, other.preview, 14, 0);
  check(std::strcmp(ready, "UART OTHER QR 14B UNKNOWN_QR") == 0,
        "unknown UART frame immediately replaces stale zero-byte READY detail");
  check(std::strstr(ready, "random-private-payload") == nullptr,
        "unknown QR payload never enters READY detail");
  formatReadyDetailRow(ready, sizeof(ready), true, false, 22, 0,
                       Source::UART, Result::SUCCESS, emp.preview, 18, 2);
  check(std::strcmp(ready, "UART · EMP **21 · SUCCESS") == 0,
        "employee detail uses masked summary");
  char readyLater[64] = {};
  formatReadyDetailRow(readyLater, sizeof(readyLater), true, false, 22, 59,
                       Source::UART, Result::SUCCESS, emp.preview, 18, 59);
  check(std::strcmp(ready, readyLater) == 0,
        "changing scan and idle ages do not alter stable READY text");
  formatReadyDetailRow(ready, sizeof(ready), true, false, 70, 0,
                       Source::UART, Result::NOT_FOUND, old.preview, 70, 4);
  check(std::strcmp(ready, "UART · OP01 · NOT_FOUND") == 0,
        "legacy operation detail exposes only operation code");
  formatReadyDetailRow(ready, sizeof(ready), true, false, 70, 0,
                       Source::UART, Result::SUCCESS, id.preview, 13, 5);
  check(std::strcmp(ready, "UART · OPID 3730 · SUCCESS") == 0,
        "OPID detail keeps stable operation identity visible");
  formatReadyDetailRow(ready, sizeof(ready), true, false, 70, 0,
                       Source::UART, Result::UNKNOWN, other.preview, 14, 60);
  check(std::strcmp(ready, "UART OTHER QR 14B UNKNOWN_QR") == 0,
        "unknown payload remains hidden and status stable after privacy interval");
  formatReadyDetailRow(ready, sizeof(ready), true, false, 22, 0,
                       Source::UART, Result::SUCCESS, emp.preview, 18, 60);
  check(std::strcmp(ready, "UART LAST 18B SUCCESS") == 0,
        "privacy expiry hides a masked employee preview");
  formatReadyDetailRow(ready, sizeof(ready), false, true, 14, 8,
                       Source::UART, Result::REST, "", 0, 0);
  check(std::strcmp(ready, "TAM NGHI QUET · UART 14B") == 0,
        "suppressed input remains diagnostic-only and visible");
  auto huge = summarize(unknown, sizeof(unknown) - 1, 8);
  check(huge.kind == Kind::OVERSIZE, "oversized frame fails closed");
  check(lookupResult(404, false, true) == Result::NOT_FOUND, "HTTP 404");
  check(lookupResult(-1, false, true) == Result::API_ERROR, "transport failure");
  check(lookupResult(200, true, true) == Result::SUCCESS, "accepted lookup");
  check(lookupResult(0, false, false) == Result::REJECTED, "no lookup attempt");
  check(lookupResult(0, true, false) == Result::SUCCESS, "accepted offline cache lookup");
  check(lookupResult(404, false, true) == Result::NOT_FOUND, "404 remains not found");
  check(scanCompletionResult(200, true, false, false) == Result::SUCCESS,
        "scan-specific HTTP 200 is reported as successful");
  check(scanCompletionResult(200, true, false, true) == Result::REJECTED,
        "HTTP 200 with scan error is not reported as success");
  check(scanCompletionResult(404, true, true, false) == Result::NOT_FOUND,
        "scan-specific 404 is not hidden by a changed UI state");
  check(scanCompletionResult(0, false, false, false) == Result::REJECTED,
        "stale success screen without request or transition is rejected");
  check(scanCompletionResult(0, false, true, false) == Result::SUCCESS,
        "offline workflow success follows explicit accepted outcome");
  check(std::strcmp(resultName(Result::REST), "REST_SUPPRESSED") == 0, "rest result explicit");
  check(std::strcmp(sourceName(Source::UART), "UART") == 0, "UART source distinct");
  check(std::strcmp(sourceName(Source::USB_VIRTUAL), "USB_VIRTUAL") == 0, "injection source distinct");
  std::printf("%d/%d last-scan policy checks passed\n", checks - failures, checks);
  return failures ? 1 : 0;
}
