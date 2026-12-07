// Actual firmware functions are extracted by test_scanner_uart_firmware.py.
// Only Arduino/device, persistence, UI and business boundaries are replaced.
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <map>
#include <string>
#include "mesflow_scanner_uart_policy.h"
#include "mesflow_scanner_qr_policy.h"
#include "mesflow_last_scan_policy.h"
#include "mesflow_scanner_rest_policy.h"
#include "mesflow_scanner_ab.h"
#include "mesflow_qr_diag.h"
#include "mesflow_scan_admission.h"
mfscanab::Capture scannerAbCapture;
bool scannerAbDraining=false;
uint32_t scannerAbDrainAt=0;
bool pendingWebCommandReady=false, deferredFinishReset=false;
unsigned telemetryCount=0;
uint32_t otaAvailableSince=0;
bool fsReady=true, actionQueueHealthy=true, telemetryOpen=true;
bool telemetryBackup=false, telemetryTemp=false;
constexpr const char* ACTION_QUEUE_PATH="queue";
constexpr const char* ACTION_QUEUE_BAK_PATH="backup";
constexpr const char* ACTION_QUEUE_TMP_PATH="temp";
struct File {
  explicit operator bool() const {return telemetryOpen;}
  size_t size() const {return telemetryCount;}
  void close() {}
};
struct TestFilesystem {
  bool exists(const char* path) const {
    if(path==ACTION_QUEUE_BAK_PATH)return telemetryBackup;
    if(path==ACTION_QUEUE_TMP_PATH)return telemetryTemp;
    return true;
  }
  File open(const char*,const char*) {return {};}
} LittleFS;
char SERVER_BASE[96]="https://dev.mesflow.net";
bool enrollmentPending=false;

// Deterministic failure avoids libc abort/core-dump behavior under a restricted
// runner, and lets mutation checks distinguish regressions from runner failures.
#undef assert
#define assert(condition) do { if (!(condition)) { \
  std::fprintf(stderr, "BEHAVIOR ASSERTION: %s at %s:%d\n", #condition, __FILE__, __LINE__); \
  std::_Exit(77); \
} } while (false)

struct String : std::string {
  using std::string::string;
  String(const std::string& value) : std::string(value) {}
  explicit String(uint32_t value) : std::string(std::to_string(value)) {}
  void trim() {
    const auto first = find_first_not_of(" \t\r\n");
    if (first == npos) { clear(); return; }
    *this = substr(first, find_last_not_of(" \t\r\n") - first + 1);
  }
  long toInt() const { return std::strtol(c_str(), nullptr, 10); }
  bool startsWith(const char* prefix) const { return rfind(prefix, 0) == 0; }
};

uint32_t clockMs = 0;
bool callbackActive = false;
unsigned criticalDepth = 0;
uint32_t millis() { return clockMs; }
int scannerUartMux = 0;
void portENTER_CRITICAL(int*) { assert(criticalDepth++ == 0); }
void portEXIT_CRITICAL(int*) { assert(--criticalDepth == 0); }
enum hardwareSerial_error_t { UART_NO_ERROR, UART_FRAME_ERROR, UART_PARITY_ERROR,
                             UART_BREAK_ERROR, UART_FIFO_OVF_ERROR, UART_BUFFER_FULL_ERROR };
struct Uart {
  std::deque<unsigned char> input;
  void (*callback)(hardwareSerial_error_t) = nullptr;
  unsigned ends = 0, begins = 0, registrations = 0, reads = 0;
  uint32_t baud = 0;
  bool endless = false;
  void end() { assert(!callbackActive); ++ends; callback = nullptr; }
  void begin(uint32_t speed, int format, int rx, int tx) {
    assert(!callbackActive && format == 8 && rx == 44 && tx == -1);
    ++begins; baud = speed;
  }
  void onReceiveError(void (*value)(hardwareSerial_error_t)) {
    assert(!callbackActive); ++registrations; callback = value;
  }
  int available() { assert(!callbackActive); return endless ? 1 : int(input.size()); }
  int read() {
    assert(!callbackActive); ++reads;
    if (endless) return 0;
    if (input.empty()) return -1;
    const int value = input.front(); input.pop_front(); return value;
  }
} ScannerSerial;
std::string logs;
struct Console {
  void printf(const char* format, ...) {
    assert(!callbackActive);
    char buffer[512]; va_list args; va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
    logs += buffer;
  }
} Serial;
std::map<std::string, uint32_t> saved;
unsigned nvsWrites = 0;
unsigned failNvsWrite = 0;
bool nvsAvailable = true;
struct Preferences {
  bool begin(const char*, bool) { assert(!callbackActive); return nvsAvailable; }
  uint32_t getUInt(const char* key, uint32_t fallback) {
    assert(!callbackActive); return saved.count(key) ? saved[key] : fallback;
  }
  bool getBool(const char* key, bool fallback) { return getUInt(key, fallback); }
  size_t putUInt(const char* key, uint32_t value) {
    assert(!callbackActive); ++nvsWrites;
    if (nvsWrites == failNvsWrite) return 0;
    saved[key] = value; return sizeof(uint32_t);
  }
  size_t putBool(const char* key, bool value) { return putUInt(key, value) ? 1 : 0; }
  void end() { assert(!callbackActive); }
};

constexpr int SERIAL_8N1 = 8, SCANNER_RX_PIN = 44, C_WARN = 1;
constexpr size_t SCANNER_FRAME_MAX = 256;
constexpr uint32_t SCANNER_FRAME_TIMEOUT_MS = 50;
uint32_t scannerBaud = 115200;
mfuart::Policy scannerUartPolicy;
mfuart::ErrorBatch scannerUartMailbox;
uint8_t scannerFrame[SCANNER_FRAME_MAX] = {};
size_t scannerFrameLength = 0;
uint32_t scannerFrameObservedBytes = 0, scannerLastByteAt = 0, scannerByteCount = 0;
uint32_t scannerFrameCount = 0, scannerSuppressedByteCount = 0;
bool scannerFrameOverflow = false;
bool scannerFrameGated = false;
bool scannerSuppressed = false, maintenanceMode = false, setupPortalActive = false;
bool scannerRestScheduleSuppressed = false, scannerRestBoundaryDiscarding = false;
uint32_t scannerRestBoundaryLastByteAt = 0;
bool keypadTestActive = false, keypadCalibrationRequested = false;
bool keypadCalibrationInProgress = false, recoveryMenuActive = false;
bool safeDegradedMode = false, offlineJournalHealthy = true;
bool pendingOfflineCountCacheValid = true, otaInstallInProgress = false;
bool otaCheckTaskRunning = false, scannerDispatchInProgress = false;
bool lastInputWasVirtual = false, lastInputWasKeypad = false;
bool profileSupported = true, pendingTransaction = false;
unsigned openOpCount = 0, pendingOfflineCountCache = 0;
uint32_t otaScanRefusedAt = 0, scannerHttpGeneration = 0;
enum class UiState { READY, OTHER };
UiState uiState = UiState::READY;
struct Runtime { bool hasWorker = false, hasOperation = false; int activeSessionId = 0; } rt;
struct LastScan { mfls::Result result = mfls::Result::NONE; mfls::Summary summary; int httpStatus = 0; uint32_t lookupMs = 0; } lastScan;
mfqrdiag::Ring qrDiagRing;
mfadmit::Gate scanAdmission;
mfqrdiag::Screen qrDiagScreen;
uint32_t qrDiagFinishSeq = 0;
unsigned qrDiagDraws = 0;
void drawQrDiagScreen() { ++qrDiagDraws; }
struct LastScanCompletion {
  bool active = false;
  uint32_t startedAt = 0, previousHttpGeneration = 0;
  UiState stateBeforeScan = UiState::READY;
  ~LastScanCompletion() {} // The business completion/UI boundary is not under test.
};
bool scannerProbeProfileSupported() { return profileSupported; }
bool hasPendingTransaction() { return pendingTransaction; }
void updateScannerRest() {} // Explicit test inputs own rest state.
void scannerRestDisplayChanged() {}
void recordLastScan(const uint8_t* bytes, size_t length, mfls::Source,
                    mfls::Result result, uint32_t) {
  lastScan.result = result;
  lastScan.summary = mfls::summarize(bytes, length, SCANNER_FRAME_MAX);
}
unsigned lcdWrites = 0;
void drawSimple(const char*, const char*, const char*, const char*, int) { ++lcdWrites; }
void drawLastScanHeaderRow() {}
void refreshLastScanDisplay() { ++lcdWrites; }
using mfqr::isOperationQr;
unsigned businessCalls = 0;
std::string businessInput;
// Slow-server model: the synchronous transaction blocks loop() for
// businessLatencyMs while the GM65 keeps sending into the UART RX buffer.
uint32_t businessLatencyMs = 0;
std::string arriveDuringBusiness;
std::deque<std::string> businessLog;
void handleSerialLine(const String& value) {
  assert(scannerDispatchInProgress);
  assert(scannerUartPolicy.streak == 0); // Validity must reset before business work.
  ++businessCalls; businessInput = value; businessLog.push_back(value);
  for (unsigned char byte : arriveDuringBusiness) ScannerSerial.input.push_back(byte);
  arriveDuringBusiness.clear();
  clockMs += businessLatencyMs;
}
static void observeScannerUartErrors();
static bool scannerBaudChangeAllowed();
static void clearScannerFrame();
#include "scanner_uart_functions.h"

void reset() {
  scannerAbCapture.clear(); enrollmentPending=false;
  scannerAbDraining=false;scannerAbDrainAt=0;
  pendingWebCommandReady=deferredFinishReset=false;telemetryCount=otaAvailableSince=0;
  fsReady=actionQueueHealthy=telemetryOpen=true;telemetryBackup=telemetryTemp=false;
  lastScan={};
  std::strcpy(SERVER_BASE,"https://dev.mesflow.net");
  scannerUartPolicy = {}; scannerUartMailbox = {}; ScannerSerial = {};
  scannerBaud = 115200; clearScannerFrame(); scannerLastByteAt = 0;
  scannerByteCount = scannerFrameCount = scannerSuppressedByteCount = 0;
  scannerSuppressed = maintenanceMode = setupPortalActive = keypadTestActive = false;
  scannerRestScheduleSuppressed = scannerRestBoundaryDiscarding = false;
  scannerRestBoundaryLastByteAt = 0;
  keypadCalibrationRequested = keypadCalibrationInProgress = recoveryMenuActive = false;
  safeDegradedMode = otaInstallInProgress = otaCheckTaskRunning = false;
  scannerDispatchInProgress = pendingTransaction = false;
  profileSupported = offlineJournalHealthy = pendingOfflineCountCacheValid = true;
  rt = {}; openOpCount = pendingOfflineCountCache = 0; uiState = UiState::READY;
  saved.clear(); nvsWrites = failNvsWrite = 0; nvsAvailable = true;
  businessCalls = 0; businessInput.clear(); logs.clear(); clockMs += 20000;
  businessLatencyMs = 0; arriveDuringBusiness.clear(); businessLog.clear(); lcdWrites = 0;
  scanAdmission = {};
}
void emit(hardwareSerial_error_t error, unsigned count = 1) {
  callbackActive = true;
  while (count--) onScannerReceiveError(error);
  callbackActive = false;
  assert(criticalDepth == 0);
}
void burst(hardwareSerial_error_t error = UART_FRAME_ERROR) {
  emit(error, 4); readScannerCommands(); clockMs += 300; readScannerCommands();
}
void frame(const std::string& input) {
  for (unsigned char byte : input) ScannerSerial.input.push_back(byte);
  ScannerSerial.input.push_back('\r'); readScannerCommands();
}


// GM65 burst while the server is slow (hotfix 5.6.24). The whole burst arrives
// in the RX buffer while the synchronous transaction blocks loop(); exactly one
// request per accepted scan, dropped frames never touch the LCD.
static unsigned acceptedScanLcdWrites(uint32_t latency) {
  reset(); businessLatencyMs = latency; frame("WF|EMP|NV0001");
  assert(businessCalls == 1); return lcdWrites;
}
static std::string repeat(const std::string& qr, unsigned n) {
  std::string out; while (n--) out += qr + "\r\n"; return out;
}
static void singleFlightScenarios() {
  const std::string emp = "WF|EMP|NV0001", op = "WF|OPID|3584";
  // Burst of the SAME QR, 2..20 frames, server 0.2..5 s.
  for (uint32_t latency : {200u, 1000u, 2900u, 3500u, 5000u}) {
    const unsigned baseline = acceptedScanLcdWrites(latency);
    for (unsigned n : {2u, 5u, 20u}) {
      reset(); businessLatencyMs = latency; arriveDuringBusiness = repeat(emp, n - 1);
      frame(emp); clockMs += SCANNER_FRAME_TIMEOUT_MS; readScannerCommands();
      assert(businessCalls == 1);                 // one request per accepted scan
      assert(lcdWrites == baseline);              // dropped frames: no LCD write
      // The backlog is drained raw at release: never parsed, logged per frame
      // or pushed into the QR diagnostic ring.
      assert(ScannerSerial.input.empty() && scanAdmission.dropped == 0 && scannerFrameObservedBytes == 0);
      assert(lastScan.result == mfls::Result::LOOKUP && lastScan.summary.kind == mfls::Kind::EMPLOYEE);
    }
  }
  // Scans after the result: inside cooldown dropped silently, after cooldown a
  // distinct QR (employee -> operation flow) is accepted.
  reset(); businessLatencyMs = 1000; frame(emp);
  businessLatencyMs = 0; clockMs += 100; frame(op);
  assert(businessCalls == 1);
  clockMs += 500; frame(op);
  assert(businessCalls == 2 && businessLog.back() == op);
  // Same QR scanned again on purpose after a slow (>3 s) transaction and the
  // cooldown is a legitimate new scan, not a permanent dedupe.
  reset(); businessLatencyMs = 3500; frame(emp);
  businessLatencyMs = 0; clockMs += 600; frame(emp);
  assert(businessCalls == 2);
  // Partial frame left in the RX buffer by the burst must never be dispatched
  // (it would be a wrong but well-formed employee code) nor prefix the next QR.
  reset(); businessLatencyMs = 2000; arriveDuringBusiness = repeat(emp, 3) + "WF|EMP|NV00";
  frame(emp); clockMs += SCANNER_FRAME_TIMEOUT_MS; readScannerCommands();
  clockMs += 1000; readScannerCommands();
  assert(businessCalls == 1);
  frame("WF|EMP|NV0002");
  assert(businessCalls == 2 && businessLog.back() == "WF|EMP|NV0002");
  // Timeout / network failure (transaction returns after the existing HTTP
  // timeout): released, no auto retry, recovery with the next distinct scan.
  reset(); businessLatencyMs = 15000; arriveDuringBusiness = repeat(emp, 5);
  frame(emp); clockMs += 50; readScannerCommands();
  assert(businessCalls == 1);
  businessLatencyMs = 0; clockMs += 600; frame(op);
  assert(businessCalls == 2 && businessLog.back() == op);
  // millis() wrap inside the transaction and inside the cooldown.
  reset(); clockMs = 0xFFFFFF00u; businessLatencyMs = 400; arriveDuringBusiness = repeat(emp, 4);
  frame(emp); businessLatencyMs = 0; clockMs += 100; frame(op);
  assert(businessCalls == 1);
  clockMs += 500; frame(op); assert(businessCalls == 2);
  // A cooldown must not re-open after a ~49.7-day idle wrap.
  reset(); frame(emp); clockMs += 600; readScannerCommands();
  clockMs += 0xFFFFFF00u; frame(op); assert(businessCalls == 2);
}


// Codex P1 (716c6e9): a frame whose FIRST byte arrives while BUSY/cooling is
// discarded up to its true delimiter or quiet-gap boundary, even when that
// boundary falls after the cooldown expired. Measured from the release time.
static void pushBytes(const std::string& bytes) {
  for (unsigned char byte : bytes) ScannerSerial.input.push_back(byte);
  readScannerCommands();
}
static uint32_t releasedScan(const std::string& qr) {
  reset(); frame(qr); assert(businessCalls == 1); return clockMs;  // release == now (latency 0)
}
static void cooldownBoundaryScenarios() {
  const std::string emp = "WF|EMP|NV0001", emp2 = "WF|EMP|NV0002", op = "WF|OPID|3584";
  const std::string utf8 = "WF|OP|6391 - GHẾ CÓ TAY-KM-967-232006L-01-OP01";
  // Whole frame at +499 dropped; at +500 / +501 accepted immediately.
  for (uint32_t at : {499u, 500u, 501u}) {
    const uint32_t t = releasedScan(emp); const unsigned lcd = lcdWrites;
    clockMs = t + at; frame(op);
    assert(businessCalls == (at < 500 ? 1u : 2u));
    if (at < 500) assert(lcdWrites == lcd && lastScan.summary.kind == mfls::Kind::EMPLOYEE);
  }
  // Delimited frame started at +499, CR at +500/+501/+520: discarded whole.
  for (uint32_t end : {500u, 501u, 520u}) {
    const uint32_t t = releasedScan(emp); const unsigned lcd = lcdWrites;
    clockMs = t + 499; pushBytes("WF|EMP|NV0");
    clockMs = t + end; pushBytes("002\r");
    assert(businessCalls == 1 && lcdWrites == lcd);               // no replay of the suffix either
    assert(lastScan.result == mfls::Result::LOOKUP && lastScan.summary.kind == mfls::Kind::EMPLOYEE);
    frame(op); assert(businessCalls == 2 && businessLog.back() == op);  // next frame is a new scan
  }
  // CRLF straddling the expiry: CR inside, LF after; LF must not start a scan.
  { const uint32_t t = releasedScan(emp);
    clockMs = t + 480; pushBytes(emp2 + "\r"); clockMs = t + 520; pushBytes("\n");
    assert(businessCalls == 1); frame(op); assert(businessCalls == 2 && businessLog.back() == op); }
  // Delimiterless partial started in cooldown, quiet-gap timeout after expiry
  // (+499 -> +549): discarded; a valid QR right after the boundary is accepted.
  { const uint32_t t = releasedScan(emp); const unsigned lcd = lcdWrites;
    clockMs = t + 499; pushBytes("WF|EMP|NV00");
    clockMs = t + 549; readScannerCommands();
    assert(businessCalls == 1 && lcdWrites == lcd && scannerFrameObservedBytes == 0);
    clockMs += 1; frame(utf8);
    assert(businessCalls == 2 && businessLog.back() == utf8); }      // Unicode bytes intact
  // Overflowing frame started in cooldown: discarded silently, not FRAME_ERROR.
  { const uint32_t t = releasedScan(emp); const unsigned lcd = lcdWrites;
    clockMs = t + 490; pushBytes(std::string(300, 'W'));
    clockMs = t + 600; pushBytes("\r");
    assert(businessCalls == 1 && lcdWrites == lcd && lastScan.result == mfls::Result::LOOKUP); }
  // Cooldown is not extended by gated frames: a long gated stream ends at its
  // boundary and the next scan is accepted at once.
  { const uint32_t t = releasedScan(emp);
    for (uint32_t at = 100; at < 500; at += 40) { clockMs = t + at; pushBytes(emp + "\r"); }
    clockMs = t + 500; frame(emp2); assert(businessCalls == 2 && businessLog.back() == emp2); }
  // Intentional same-QR rescan after a slow (>3 s) transaction, boundary-crossing
  // stray first, then the deliberate scan.
  { reset(); businessLatencyMs = 3500; frame(emp); businessLatencyMs = 0; const uint32_t t = clockMs;
    clockMs = t + 495; pushBytes("WF|EMP"); clockMs = t + 560; readScannerCommands();
    assert(businessCalls == 1); frame(emp); assert(businessCalls == 2 && businessLog.back() == emp); }
  // millis() wrap between frame start (in cooldown) and its timeout.
  { reset(); clockMs = 0xFFFFFE00u; frame(emp); const uint32_t t = clockMs;
    clockMs = t + 499; pushBytes("WF|EMP|NV00"); clockMs = t + 560; readScannerCommands();
    assert(businessCalls == 1); clockMs += 1; frame(op); assert(businessCalls == 2); }
}

int main() {
  reset();
  emit(UART_NO_ERROR); emit(UART_FRAME_ERROR, 10); emit(UART_PARITY_ERROR);
  emit(UART_BREAK_ERROR); emit(UART_FIFO_OVF_ERROR); emit(UART_BUFFER_FULL_ERROR);
  assert(scannerUartPolicy.errorEvents == 0 && scannerUartMailbox.events == 14);
  assert(logs.empty() && nvsWrites == 0 && ScannerSerial.begins == 0);
  observeScannerUartErrors(); observeScannerUartErrors();
  assert(scannerUartPolicy.errorEvents == 14 && scannerUartPolicy.zeroByteErrorEvents == 14);
  assert(scannerUartPolicy.lineEvents == 12 && scannerUartPolicy.overflowEvents == 2);

#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  assert(!scannerRecoveryConditions().profileVerified);
  assert(!scannerBaudChangeAllowed());
  assert(validScannerBaud(9600));
  assert(applyScannerBaudCommand("9600").find("DISABLED") != std::string::npos);
  burst(); burst(); reattachScanner(9600);
  assert(ScannerSerial.begins == 0 && nvsWrites == 0 && scannerBaud == 115200);
#else
  reset();
  for (unsigned i = 0; i < 100; ++i) { clockMs += 1000; readScannerCommands(); }
  assert(scannerBaud == 115200 && ScannerSerial.begins == 0);
  burst(); assert(scannerUartPolicy.streak == 1 && ScannerSerial.begins == 0);
  clockMs += 100; burst();
  assert(scannerBaud == 9600 && scannerUartPolicy.recoveries == 1);
  assert(ScannerSerial.ends == 1 && ScannerSerial.begins == 1 && ScannerSerial.registrations == 1);
  assert(ScannerSerial.callback == onScannerReceiveError && nvsWrites == 0);
  assert(logs.find("cause=UNPROVEN") != std::string::npos);
  // One long storm is one corroborating observation, however many callbacks.
  reset();
  for (unsigned i = 0; i < 80; ++i) { emit(UART_FRAME_ERROR, 8); readScannerCommands(); clockMs += 100; }
  clockMs += 300; readScannerCommands();
  assert(scannerUartPolicy.observations == 1 && ScannerSerial.begins == 0);
  // Overflow-only evidence restarts without guessing another baud.
  reset(); burst(UART_BUFFER_FULL_ERROR); burst(UART_FIFO_OVF_ERROR);
  assert(scannerBaud == 115200 && ScannerSerial.begins == 1);
  // Reattach must stop/re-register and discard at most 1024 bytes.
  reset(); ScannerSerial.endless = true; reattachScanner(9600);
  assert(ScannerSerial.reads == 1024 && ScannerSerial.callback == onScannerReceiveError);

  // Each actual gate clears recovery evidence and refuses manual mutation.
  for (unsigned gate = 0; gate < 22; ++gate) {
    reset(); burst();
    switch (gate) {
      case 0: profileSupported = false; break;
      case 1: scannerSuppressed = true; break;
      case 2: maintenanceMode = true; break;
      case 3: setupPortalActive = true; break;
      case 4: keypadTestActive = true; break;
      case 5: keypadCalibrationRequested = true; break;
      case 6: keypadCalibrationInProgress = true; break;
      case 7: recoveryMenuActive = true; break;
      case 8: safeDegradedMode = true; break;
      case 9: uiState = UiState::OTHER; break;
      case 10: pendingTransaction = true; break;
      case 11: rt.hasWorker = true; break;
      case 12: rt.hasOperation = true; break;
      case 13: rt.activeSessionId = 12; break;
      case 14: openOpCount = 1; break;
      case 15: offlineJournalHealthy = false; break;
      case 16: pendingOfflineCountCacheValid = false; break;
      case 17: pendingOfflineCountCache = 1; break;
      case 18: otaInstallInProgress = true; break;
      case 19: otaCheckTaskRunning = true; break;
      case 20: scannerDispatchInProgress = true; break;
      case 21: scannerFrameObservedBytes = 1; break;
    }
    assert(!scannerBaudChangeAllowed());
    assert(applyScannerBaudCommand("9600").find("refused") != std::string::npos);
    emit(UART_FRAME_ERROR); clockMs += 300; recoverScannerUartIfNeeded();
    assert(ScannerSerial.begins == 0 && nvsWrites == 0);
    if (gate != 21) assert(scannerUartPolicy.streak == 0);
  }
  reset(); ScannerSerial.input.push_back('W');
  assert(!scannerBaudChangeAllowed());
  emit(UART_FRAME_ERROR); observeScannerUartErrors();
  assert(scannerUartPolicy.zeroByteErrorEvents == 0);

  // Existing saved baud is confirmed AUTO; only an explicit flag pins MANUAL.
  reset(); loadSavedScannerForTest();
  assert(scannerBaud == 115200 && !scannerUartPolicy.manual && !scannerUartPolicy.confirmed);
  saved["scan_baud"] = 9600; loadSavedScannerForTest();
  assert(scannerBaud == 9600 && !scannerUartPolicy.manual && scannerUartPolicy.confirmed);
  saved["scan_manual"] = 1; loadSavedScannerForTest();
  assert(scannerUartPolicy.manual && scannerUartPolicy.confirmed);
  reset(); saved["scan_baud"] = 12345; saved["scan_manual"] = 1; loadSavedScannerForTest();
  assert(scannerBaud == 115200 && !scannerUartPolicy.manual && !scannerUartPolicy.confirmed);
  reset(); assert(applyScannerBaudCommand(" 9600 ").find("MANUAL_FIXED") != std::string::npos);
  assert(saved["scan_baud"] == 9600 && saved["scan_manual"] == 1);
  burst(); burst(); assert(scannerBaud == 9600 && scannerUartPolicy.manual);
  assert(applyScannerBaudCommand("auto").find("AUTO") != std::string::npos);
  assert(saved["scan_manual"] == 0 && saved["scan_baud"] == 9600 && !scannerUartPolicy.confirmed);
  const auto writes = nvsWrites;
  for (const char* bad : {"9600junk", "9600.0", "-9600", "", "12345", "09600"})
    assert(applyScannerBaudCommand(bad).find("use auto") != std::string::npos);
  assert(nvsWrites == writes);
  reset(); nvsAvailable = false;
  assert(applyScannerBaudCommand("9600").find("NVS unavailable") != std::string::npos);
  assert(ScannerSerial.begins == 0 && scannerBaud == 115200);
  // NVS key writes are not atomic: a failed baud write leaves the receiver
  // unchanged, but the already-written manual flag survives a simulated boot.
  reset(); saved["scan_baud"] = 115200; failNvsWrite = 2;
  assert(applyScannerBaudCommand("9600").find("receiver unchanged") != std::string::npos);
  assert(scannerBaud == 115200 && !scannerUartPolicy.manual && ScannerSerial.begins == 0);
  assert(saved["scan_manual"] == 1 && saved["scan_baud"] == 115200);
  loadSavedScannerForTest();
  assert(scannerUartPolicy.manual && scannerUartPolicy.confirmed && scannerBaud == 115200);

  // Execute the full byte reader and dispatch, preserving UTF8 and the original
  // duplicate window. A valid duplicate resets evidence before its early return.
  reset(); burst();
  const std::string qr = "WF|OP|6391 - GHẾ CÓ TAY-KM-967-232006L-01-OP01";
  frame(qr);
  assert(businessCalls == 1 && businessInput == qr && scannerUartPolicy.streak == 0);
  assert(scannerUartPolicy.confirmed && saved["scan_baud"] == scannerBaud);
  assert(nvsWrites == 1);
  assert(logs.find(qr) == std::string::npos);
  burst(); assert(scannerUartPolicy.streak == 1);
  // Within the 500 ms single-flight cooldown: dropped silently, but a valid
  // frame still resets UART evidence.
  emit(UART_PARITY_ERROR); frame(qr);
  assert(businessCalls == 1 && lastScan.result == mfls::Result::LOOKUP && scanAdmission.dropped == 1);
  assert(scannerUartPolicy.streak == 0 && scannerUartPolicy.recoveries == 0);
  // After the cooldown, the original 3 s same-QR window still applies.
  burst(); assert(scannerUartPolicy.streak == 1);
  emit(UART_PARITY_ERROR); frame(qr);
  assert(businessCalls == 1 && lastScan.result == mfls::Result::DUPLICATE);
  assert(scannerUartPolicy.streak == 0 && scannerUartPolicy.recoveries == 0);
  assert(nvsWrites == 1); // Duplicate evidence must not cause repeated flash writes.
  clockMs += 3001; frame(qr); assert(businessCalls == 2);
  // QR diagnostic ring: every frame recorded (badge masked); with the screen
  // open a valid QR is captured DIAG_ONLY and never reaches the workflow.
  assert(qrDiagRing.count() >= 3 && qrDiagRing.at(0)->finished && !qrDiagRing.at(0)->diagOnly);
  reset(); qrDiagScreen.open(clockMs);
  const unsigned drawsBefore = qrDiagDraws;
  frame("WF|OPID|3584"); frame("WF|EMP|NV0042");
  assert(businessCalls == 0 && qrDiagDraws >= drawsBefore + 2);
  assert(qrDiagRing.at(0)->diagOnly && std::string(qrDiagRing.at(0)->result) == "DIAG_ONLY");
  assert(std::string(qrDiagRing.at(0)->masked) == "WF|EMP|**42" && !qrDiagRing.at(0)->full[0]);
  assert(std::string(qrDiagRing.at(1)->full) == "WF|OPID|3584" && qrDiagRing.at(1)->cr);
  assert(logs.find("NV0042") == std::string::npos);
  qrDiagScreen.close(); clockMs += 3001; frame("WF|OPID|3584");
  assert(businessCalls == 1 && !qrDiagRing.at(0)->diagOnly && qrDiagRing.at(0)->finished);
  reset(); burst(); frame("not a QR");
  assert(!scannerUartPolicy.confirmed && scannerUartPolicy.streak == 1 && businessCalls == 0);
  assert(lastScan.result == mfls::Result::UNKNOWN && lastScan.summary.kind == mfls::Kind::OTHER);
  reset(); frame(std::string(300, 'W'));
  assert(lastScan.result == mfls::Result::FRAME_ERROR && businessCalls == 0 && !scannerUartPolicy.confirmed);
  reset(); scannerRestScheduleSuppressed = true; scannerSuppressed = true;
  for (unsigned char byte : std::string("WF|EMP|REST-QUEUED\r")) ScannerSerial.input.push_back(byte);
  readScannerCommands();
  assert(lastScan.result == mfls::Result::REST && businessCalls == 0 && !scannerUartPolicy.confirmed);
  // Scanner test (recovery menu 8) is not blocked by the rest window: the
  // frame is captured/displayed DIAG_ONLY and never reaches the workflow.
  reset(); scannerRestScheduleSuppressed = true; scannerSuppressed = true; qrDiagScreen.open(clockMs);
  {
    const unsigned drawsBefore = qrDiagDraws;
    for (unsigned char byte : std::string("WF|EMP|NV0077\r")) ScannerSerial.input.push_back(byte);
    readScannerCommands();
    assert(businessCalls == 0 && qrDiagDraws > drawsBefore);
    assert(qrDiagRing.at(0)->diagOnly && std::string(qrDiagRing.at(0)->result) == "DIAG_ONLY");
    assert(std::string(qrDiagRing.at(0)->masked) == "WF|EMP|**77");
    assert(logs.find("NV0077") == std::string::npos);
  }
  qrDiagScreen.close();
  for (unsigned char byte : std::string("WF|EMP|REST-AFTER-DIAG\r")) ScannerSerial.input.push_back(byte);
  readScannerCommands();
  assert(lastScan.result == mfls::Result::REST && businessCalls == 0);
  reset(); scannerRestBoundaryDiscarding = true; scannerSuppressed = true;
  scannerRestBoundaryLastByteAt = clockMs;
  for (unsigned char byte : std::string("WF|EMP|REST-EXIT-QUEUED\r")) ScannerSerial.input.push_back(byte);
  readScannerCommands();
  assert(lastScan.result == mfls::Result::REST && businessCalls == 0);
  assert(scannerRestBoundaryDiscarding && scannerRestBoundaryLastByteAt == clockMs);
  clockMs += SCANNER_FRAME_TIMEOUT_MS;
  readScannerCommands();
  assert(!scannerRestBoundaryDiscarding && !scannerSuppressed && businessCalls == 0);
  for (unsigned char byte : std::string("WF|EMP|ACTIVE-AFTER-REST\r")) ScannerSerial.input.push_back(byte);
  readScannerCommands();
  assert(businessCalls == 1);
  reset(); safeDegradedMode = true; frame("WF|EMP|SAFE01");
  assert(lastScan.result == mfls::Result::SAFE_MODE && businessCalls == 0 && !scannerUartPolicy.confirmed);
  reset();
  for (unsigned char byte : std::string("WF|EMP|TIMEOUT01")) ScannerSerial.input.push_back(byte);
  readScannerCommands(); assert(businessCalls == 0);
  clockMs += 49; readScannerCommands(); assert(businessCalls == 0);
  clockMs += 1; readScannerCommands(); assert(businessCalls == 1);
#endif
  singleFlightScenarios();
  cooldownBoundaryScenarios();
  std::puts("Actual UART callback, recovery, gates, rest-boundary discard, saved/manual mode and UTF8 dispatch: PASS");
  return 0;
}
