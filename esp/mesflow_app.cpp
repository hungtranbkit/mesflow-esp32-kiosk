#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <time.h>
#include <SPI.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#if defined(MESFLOW_PROFILE_JC4827_COMPILE_ONLY)
#if !defined(MESFLOW_COMPILE_ONLY_UNVERIFIED_PRODUCT)
#error "The JC4827 full-app profile is compile-only and must be explicitly marked as such"
#endif
#include <Arduino_GFX_Library.h>
#else
#include <Adafruit_ILI9341.h>
#endif
#include <WebServer.h>
#include <stdarg.h>
#include <DNSServer.h>
#include <WiFiUdp.h>
#include <ESPmDNS.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <Update.h>
#include <mbedtls/sha256.h>
#include <mbedtls/md.h>
#include <mbedtls/base64.h>
#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <strings.h>
#include "mesflow_ota_policy.h"
#include "mesflow_operation_cache.h"
#include "mesflow_working_set.h"
#include "mesflow_keypad_policy.h"
#include "mesflow_keypad_grid_test.h"
#include "mesflow_scanner_rest_policy.h"
#include "mesflow_scan_admission.h"
#include "mesflow_scanner_qr_policy.h"
#include "mesflow_scanner_uart_policy.h"
#include "mesflow_scanner_ab.h"
#include "mesflow_catalog_transfer_policy.h"
#include "mesflow_catalog_job.h"
#include "mesflow_usb_console_tx_policy.h"
#ifndef MESFLOW_SCANNER_AB_DIAGNOSTIC
#define MESFLOW_SCANNER_AB_DIAGNOSTIC 0
#endif
#include "mesflow_wifi_failover_policy.h"
#include "mesflow_wifi_roam_policy.h"
#include "mesflow_bind_status.h"
#include "mesflow_setup_entry_policy.h"
#include "mesflow_lookup_key_buffer.h"
#include "mesflow_qr_diag.h"
#include "mesflow_kiosk_sleep_policy.h"
#include "mesflow_sleep_ota_gate.h"
#include <esp_sleep.h>
#include "mesflow_maintenance_policy.h"
#include "mesflow_server_credential_policy.h"
#include "mesflow_server_switch.h"
#include "mesflow_device_details.h"
#include "mesflow_device_identity.h"
#include "mesflow_offline_journal_policy.h"
#include "mesflow_action_queue_diagnostics.h"
#include "mesflow_background_memory_guard.h"
#include "mesflow_http_buffer.h"
#include "mesflow_link_state_policy.h"
#include "mesflow_bounded_dns_policy.h"
#include "mesflow_background_turn_policy.h"
#include "mesflow_usb_provision_policy.h"
#include "mesflow_last_scan_policy.h"
#include "mesflow_last_scan_display_cache.h"
#include "mesflow_recovery_hold_policy.h"
#include "mesflow_header_layout.h"
#include "mesflow_usb_console_policy.h"
#include "mesflow_vietnamese_font.h"

#if defined(MESFLOW_COMPILE_ONLY_UNVERIFIED_PRODUCT)
#define MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS 0
#define MESFLOW_JC_LAYOUT_ACCEPTED 0
#else
#define MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS 1
#define MESFLOW_JC_LAYOUT_ACCEPTED 1
#endif

#ifndef MESFLOW_UI_SCREENSHOT
#define MESFLOW_UI_SCREENSHOT 1
#endif
#if defined(__has_include)
#if __has_include("mesflow_ota_ca.h")
#include "mesflow_ota_ca.h"
#endif
#endif
#ifndef MESFLOW_ROOT_CA_PEM
#include "mesflow_gts_root_r4.h"
#define MESFLOW_ROOT_CA_PEM MESFLOW_GTS_ROOT_R4_PEM
#endif

// ArduinoJson allocator backed by ESP32-S3 PSRAM.
// Catalog responses can be tens or hundreds of KB; keeping this document in
// internal heap caused deserializeJson() to fail with NoMemory.
struct PsramJsonAllocator {
  void* allocate(size_t size) {
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_malloc(size, MALLOC_CAP_8BIT);
    return p;
  }
  void deallocate(void* pointer) { heap_caps_free(pointer); }
  void* reallocate(void* pointer, size_t newSize) {
    void* p = heap_caps_realloc(pointer, newSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_realloc(pointer, newSize, MALLOC_CAP_8BIT);
    return p;
  }
};
using PsramJsonDocument = BasicJsonDocument<PsramJsonAllocator>;

// ============================================================
// MESFlow ESP32-S3 production kiosk with durable WiFi transaction journal
// Board: ES3C28P / ESP32-S3 N16R8
// LCD: ILI9341 240x320 portrait (forced)
// Input tam thoi: Serial Monitor; logic phu hop scanner/numpad
// ============================================================

// -------------------- RUNTIME CONFIG -------------------------
// No Wi-Fi password is compiled in. A fresh device gets the public factory
// SSID labels (mesflow_wifi_failover_policy.h) as UNPROVISIONED slots; a
// person enters each password locally (phone portal or USB `wifi-set`).
// Slot 0 = WIFI_SSID/WIFI_PASSWORD (primary). Slots 1..5 live in
// WIFI_EXTRA_*; none of them alters server, identity, token or OTA config.
char WIFI_SSID[33]       = "";
char WIFI_PASSWORD[65]   = "";
char WIFI_EXTRA_SSID[mfwifi::SLOT_COUNT - 1][33] = {};
char WIFI_EXTRA_PASSWORD[mfwifi::SLOT_COUNT - 1][65] = {};
uint8_t wifiProvisioned = 0;  // bit k: slot k has a person-entered password/open choice
int8_t wifiSlot = 0;
static char* wifiSsidBuf(int8_t k) { return k == 0 ? WIFI_SSID : WIFI_EXTRA_SSID[k - 1]; }
static char* wifiPassBuf(int8_t k) { return k == 0 ? WIFI_PASSWORD : WIFI_EXTRA_PASSWORD[k - 1]; }
static bool wifiSlotUsable(int8_t k) {
  return k >= 0 && k < mfwifi::SLOT_COUNT && mfwifi::slotUsable(wifiSsidBuf(k), wifiProvisioned, k);
}
// NVS keys: slot 0 "wifi_ssid"/"wifi_pass", slot k>0 "wifi_ssid<k+1>"/"wifi_pass<k+1>".
static void wifiSlotKeys(int8_t k, char* ssidKey, char* passKey) {
  if (k == 0) { strcpy(ssidKey, "wifi_ssid"); strcpy(passKey, "wifi_pass"); return; }
  snprintf(ssidKey, 16, "wifi_ssid%d", k + 1);
  snprintf(passKey, 16, "wifi_pass%d", k + 1);
}
char SERVER_BASE[192]    = "";  // Bat buoc cau hinh qua Setup Portal/NVS; khong co fallback hardcode
// Deploy Agent is the OTA control plane of THIS kiosk's MESFlow instance.
// No compiled default: the URL is advertised by the kiosk's own MESFlow over
// the authenticated heartbeat (or set in maintenance). Legacy NVS values are
// kept and guarded by mfota::effectiveAgentBase().
char OTA_AGENT_BASE[192] = "";
static mfota::AgentSource otaAgentSource = mfota::AgentSource::NONE;
char DEVICE_ID[48]       = "ESP32-KIOSK-001";
char DEVICE_NAME[64]     = "ESP32 Kiosk Demo 01";
char STATION_CODE[40]    = "LASER-01";
char DEVICE_UUID[40]      = "";   // identity vinh vien, namespace mf_identity
char DEVICE_SECRET[65]    = "";   // 256-bit secret; khong hien tren UI/log
#define FW_VERSION "5.6.24"
#define FW_BUILD "20261207.0006"
#if defined(MESFLOW_PROFILE_JC4827_COMPILE_ONLY)
#define HW_MODEL "JC4827W543-COMPILE-ONLY"
#else
#define HW_MODEL "ES3C28P"
#endif
static const char* USB_PROVISION_PROTOCOL = "MESFLOW-KIOSK-USB-ENROLLMENT-V1";
const char* APP_VERSION  = "ESP32-KIOSK-5.6.24-KIMEX-INTEGRATED";
// Hardware profile + build id are injected per profile by
// scripts/build-ota-release.sh (generated mesflow_build_profile.h). A plain
// build has NO profile: the Agent then blocks it as PROFILE_REQUIRED instead
// of guessing.
#if defined(__has_include)
#if __has_include("mesflow_build_profile.h")
#include "mesflow_build_profile.h"
#endif
#endif
#ifndef MESFLOW_HW_PROFILE
#if defined(MESFLOW_PROFILE_JC4827_COMPILE_ONLY)
#define MESFLOW_HW_PROFILE "jc4827w543-nv3041a-qspi-test-only"
#else
#define MESFLOW_HW_PROFILE ""
#endif
#endif
#ifndef MESFLOW_BUILD_ID
#define MESFLOW_BUILD_ID FW_BUILD
#endif
#define HW_PROFILE MESFLOW_HW_PROFILE
#define FW_BUILD_ID MESFLOW_BUILD_ID
// Embedded identity the Agent reads from the binary itself at upload.
extern "C" __attribute__((used)) const char MESFLOW_FW_IDENTITY[] =
    "MESFLOW_FW_IDENTITY:version=" FW_VERSION ";build=" MESFLOW_BUILD_ID ";profile=" MESFLOW_HW_PROFILE ";hw=" HW_MODEL ";end";
// Optional internal-only default network (off in public builds).
#include "mesflow_factory_wifi_default.h"
#ifdef CONFIG_IDF_FIRMWARE_CHIP_ID
static const uint16_t OTA_EXPECTED_CHIP_ID = CONFIG_IDF_FIRMWARE_CHIP_ID;
#else
static const uint16_t OTA_EXPECTED_CHIP_ID = 9;  // ESP32-S3
#endif
// A legacy single-app table can return the running partition as the next OTA
// candidate. It is not an inactive destination and must never be advertised
// or used for OTA, regardless of a stale/forced server offer.
static const esp_partition_t* inactiveOtaPartition() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
  if (!running || !next || running->address == next->address) return nullptr;
  return next;
}

// The only console flush: keeps handoff markers intact on HWCDC (see
// mfconsole::flushBounded) and is a plain flush elsewhere.
static void consoleFlushForHandoff() {
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  mfconsole::flushBounded(Serial);
#else
  Serial.flush();
#endif
}

// Arduino marks every boot valid unless this returns true. Returning true
// keeps a freshly OTA'd image in PENDING_VERIFY until otaLocalSelfCheck()
// passes, so a crashing image is rolled back by the bootloader instead of
// boot-looping (USB-flashed images are not PENDING_VERIFY and unaffected).
extern "C" bool verifyRollbackLater() { return true; }

constexpr uint16_t DISCOVERY_PORT = 17891;
constexpr uint16_t PROVISION_HTTP_PORT = 17892;
constexpr uint8_t DNS_PORT = 53;
constexpr uint32_t DISCOVERY_INTERVAL_MS = 5000;
constexpr char SETUP_AP_PASSWORD[] = "mesflow123";

// QR giả lập nhưng phải là QR có thật trong database đang chạy.
// Có thể dán QR qua Serial Monitor, không cần sửa và compile lại.
char demoWorkerQr[192] = "WF|EMP|NV001";
char demoOperationQr[256] = "";

// Sản lượng giả lập, cũng có thể đổi qua Serial Monitor.
int demoGoodQty = 0;
int demoReworkQty = 0;
int demoDefectQty = 0;

// true: nếu chưa có token hoặc token hết hiệu lực thì tự bind.
constexpr bool AUTO_BIND = true;

// Tu dong mo phong: quet worker -> quet operation -> start -> nhap SL -> finish.
constexpr bool AUTO_DEMO_ON_BOOT = false; // Da tat hoan toan
constexpr uint32_t AUTO_STEP_DELAY_MS = 1300;
constexpr uint32_t AUTO_WORK_TIME_MS = 6000;
constexpr uint32_t SIM_KEY_DELAY_MS = 500;
constexpr bool AUTO_REPEAT_DEMO = false;

// Sau khi finish thanh cong, hien thong bao ngan roi tra ve man hinh
// cho quet the nhan vien moi, giong kiosk MESFlow hien co.
// Thoi gian de cong nhan kip doc va kiem tra man hinh.
// Luong kiosk toi gian: lookup nhanh, START/FINISH giu 20 giay de kiem tra,
// cac loi thong thuong chi giu ngan roi tra ve QUET THE.
constexpr uint32_t OP_REVIEW_HOLD_MS      = 120;
constexpr uint32_t START_SUCCESS_HOLD_MS  = 20000; // Give operators time to confirm employee + operation
constexpr uint32_t BUSINESS_ERROR_HOLD_MS = 2000;
constexpr uint32_t STATE_WATCHDOG_CHECK_MS = 500;
constexpr uint32_t UI_CANCEL_HOLD_MS = 1800;
constexpr uint32_t WIFI_SETUP_HOLD_MS = 10000;
constexpr uint32_t WIFI_SETUP_BOOT_VERIFY_MS = 1500;
constexpr uint32_t FINISH_SUCCESS_HOLD_MS = 20000; // Confirm worker, operation, and quantity

// -------------------- Display and board profile ----------------
#if defined(MESFLOW_PROFILE_JC4827_COMPILE_ONLY)
#define MESFLOW_JC_DISPLAY_CS 45
#define MESFLOW_JC_DISPLAY_SCK 47
#define MESFLOW_JC_DISPLAY_D0 21
#define MESFLOW_JC_DISPLAY_D1 48
#define MESFLOW_JC_DISPLAY_D2 40
#define MESFLOW_JC_DISPLAY_D3 39
#define MESFLOW_JC_DISPLAY_BL 1
#define MESFLOW_JC_LCD_WIDTH 480
#define MESFLOW_JC_LCD_HEIGHT 272
#define TFT_BL MESFLOW_JC_DISPLAY_BL
#else
#define TFT_MISO 13
#define TFT_MOSI 11
#define TFT_SCLK 12
#define TFT_CS   10
#define TFT_DC   46
#define TFT_RST  -1
#define TFT_BL   45
#endif

// UART scanner connector P2 on ES3C28P / ES3N28P.
// Wiring verified by standalone scanner test:
//   GM865 TX -> ESP GPIO44 (RX)
//   GM865 RX -> not connected
#define SCANNER_RX_PIN 44
// 2026-08-30: this unit's module-side baud (its own EEPROM setting, not the
// GM65's factory default) measured at 115200 via edge-capture + linear
// regression against a USB-Virtual-Serial-Port ground-truth readback of
// "WF|EMP|NV002", then reconfirmed clean over the real UART1 peripheral
// (13/13 frames exact). 9600 (the datasheet's factory default) produced
// zero bytes on real hardware.
constexpr uint32_t SCANNER_BAUD = 115200;   // compile-time default only
// The GM65/GM865 baud lives in the MODULE's own EEPROM and differs per unit
// (one bench unit 115200, another factory 9600). Silence alone cannot identify
// the baud or prove a receive fault. Per-device override in NVS mesflow_cfg/scan_baud,
// set live with the console command `scanner-baud <baud>` (2026-10-07: the
// reference board's module is at 9600 -- v2 ran it at 9600 -- and v1's fixed
// 115200 made the scanner look dead).
uint32_t scannerBaud = SCANNER_BAUD;
static bool validScannerBaud(uint32_t b){return b==1200||b==2400||b==4800||b==9600||b==19200||b==38400||b==57600||b==115200;}
constexpr uint32_t SCANNER_FRAME_TIMEOUT_MS = 50;
constexpr size_t SCANNER_FRAME_MAX = 256;
HardwareSerial ScannerSerial(1);
// UART event task only publishes scalar evidence. Recovery and NVS remain
// owned by loop(), never by the callback (Arduino core 3.3.11).
static mfuart::Policy scannerUartPolicy;
static mfuart::ErrorBatch scannerUartMailbox;
static portMUX_TYPE scannerUartMux = portMUX_INITIALIZER_UNLOCKED;
static void observeScannerUartErrors();
static bool scannerBaudChangeAllowed();
static void clearScannerFrame();
static bool serviceScannerAbCapture();
static mfscanab::Capture scannerAbCapture;
static bool scannerAbDraining = false;
static uint32_t scannerAbDrainAt = 0;

static void onScannerReceiveError(hardwareSerial_error_t error) {
  mfuart::Error kind;
  switch (error) {
    case UART_FRAME_ERROR:
    case UART_PARITY_ERROR:
    case UART_BREAK_ERROR: kind = mfuart::Error::LINE; break;
    case UART_FIFO_OVF_ERROR:
    case UART_BUFFER_FULL_ERROR: kind = mfuart::Error::OVERFLOW; break;
    default: return;
  }
  const uint32_t now = millis();
  portENTER_CRITICAL(&scannerUartMux);
  scannerUartMailbox.record(kind, now);
  portEXIT_CRITICAL(&scannerUartMux);
}

static void reattachScanner(uint32_t baud) {
#if MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  ScannerSerial.end(); // stops the old event task and clears its callback
  observeScannerUartErrors();
  scannerUartPolicy.clearEvidence();
  clearScannerFrame();
  scannerBaud = baud;
  ScannerSerial.begin(scannerBaud, SERIAL_8N1, SCANNER_RX_PIN, -1);
  ScannerSerial.onReceiveError(onScannerReceiveError);
  // Bound discard work even if a noisy sender never stops transmitting.
  for (unsigned i = 0; i < 1024 && ScannerSerial.available() > 0; ++i) ScannerSerial.read();
#else
  (void)baud;
#endif
}

void noteScannerFrameValid() {
  observeScannerUartErrors(); // account for queued errors before cancelling them
  const bool alreadyConfirmed = scannerUartPolicy.confirmed;
  scannerUartPolicy.validFrame();
  if (alreadyConfirmed || scannerUartPolicy.manual) return;
  Preferences p;
  if (!p.begin("mesflow_cfg", false)) return;
  if (p.getUInt("scan_baud", 0) != scannerBaud) p.putUInt("scan_baud", scannerBaud);
  p.end();
}

String applyScannerBaudCommand(const String& arg) {
#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  (void)arg;
  return "scanner-baud: DISABLED; scanner wiring is unverified in compile-only profile\n";
#else
  String value = arg; value.trim();
  const bool automatic = value == "auto";
  const uint32_t baud = automatic ? scannerBaud : static_cast<uint32_t>(value.toInt());
  if (!automatic && (!validScannerBaud(baud) || value != String(baud)))
    return "scanner-baud: use auto or 1200/2400/4800/9600/19200/38400/57600/115200\n";
  if (!scannerBaudChangeAllowed())
    return "scanner-baud: refused; require verified profile, idle READY, no pending work or input\n";
  Preferences p;
  if (!p.begin("mesflow_cfg", false)) return "scanner-baud: NVS unavailable\n";
  const bool saved = p.putBool("scan_manual", !automatic) == 1 &&
                     (automatic || p.putUInt("scan_baud", baud) == sizeof(uint32_t));
  p.end();
  if (!saved) return "scanner-baud: NVS write failed; receiver unchanged\n";
  reattachScanner(baud);
  scannerUartPolicy.configure(!automatic, !automatic);
  Serial.printf("[SCANNER] baud=%lu mode=%s saved=1\n", static_cast<unsigned long>(scannerBaud),
                automatic ? "AUTO" : "MANUAL_FIXED");
  return String("scanner-baud => ") + String(scannerBaud) +
         (automatic ? " AUTO (error-gated; silence does not rotate)\n" : " MANUAL_FIXED (saved)\n");
#endif
}
static uint8_t scannerFrame[SCANNER_FRAME_MAX] = {0};
static size_t scannerFrameLength = 0;
static uint32_t scannerFrameObservedBytes = 0;
static bool scannerFrameOverflow = false;
// Latched at the frame's first byte: it arrived while the single-flight scan
// admission was BUSY/cooling, so the whole frame is discarded at its boundary.
static bool scannerFrameGated = false;
static uint32_t scannerLastByteAt = 0;
static uint32_t scannerByteCount = 0;
static uint32_t scannerFrameCount = 0;
static uint32_t scannerSuppressedByteCount = 0;
struct LastScanState {
  mfls::Summary summary;
  mfls::Source source = mfls::Source::UART;
  mfls::Result result = mfls::Result::NONE;
  mfls::WorkflowOutcome workflowOutcome;
  uint32_t count = 0;
  uint32_t atMs = 0;
  uint32_t lookupMs = 0;
  uint32_t elapsedMs = 0;
  int httpStatus = 0;
  uint16_t frameBytes = 0;
};
static LastScanState lastScan;
// QR diagnostic ring (RAM only, sanitized) and its temporary local screen.
static mfqrdiag::Ring qrDiagRing;
static mfqrdiag::Screen qrDiagScreen;
static void drawQrDiagScreen();
static void closeRecoveryMenu();
static uint32_t qrDiagFinishSeq = 0;
static mflcd::LastScanRenderCache lastScanRenderCache;
static bool lastScanPrivacyExpiredDisplayed = false;
static bool scannerDispatchInProgress = false;
static uint32_t scannerHttpGeneration = 0;
// This is input suppression only. GM65 TX is wired to ESP RX; there is no
// verified ESP-to-scanner control wire or power switch on this profile.
static mfscan::Config scannerRest{true, 22 * 60, 6 * 60};
static bool scannerSuppressed = false;
static bool scannerRestClockValid = false;
static bool scannerRestScheduleSuppressed = false;
static bool scannerRestBoundaryDiscarding = false;
static uint32_t scannerRestBoundaryLastByteAt = 0;
void drawReady(uint8_t frame = 0);
static void drawLastScanHeaderRow();
static void drawLastScanReadyDetail();
static void refreshLastScanDisplay();
static bool lastScanDisplayOwnsScreen();
static void scannerRestDisplayChanged();
static void loadScannerRestConfig() {
  Preferences p;
  if (!p.begin("scanner_rest", true)) return;
  const unsigned start = p.getUInt("start", 22 * 60), end = p.getUInt("end", 6 * 60);
  scannerRest.enabled = p.getBool("enabled", true);
  scannerRest.start = start < 1440 ? start : 22 * 60;
  scannerRest.end = end < 1440 ? end : 6 * 60;
  p.end();
}
static void updateScannerRest() {
  time_t now = time(nullptr); struct tm local = {};
  const bool valid = now >= 1704067200 && localtime_r(&now, &local) != nullptr;
  const uint16_t minute = valid ? local.tm_hour * 60 + local.tm_min : 0;
  const bool next = mfscan::suppressed(scannerRest, valid, minute);
  if (next != scannerRestScheduleSuppressed || valid != scannerRestClockValid) {
    // A partial frame never crosses the business-input boundary. During rest,
    // readScannerCommands() captures a bounded, masked diagnostic frame only.
    scannerFrameLength = 0; scannerFrameObservedBytes = 0; scannerFrameOverflow = false;
    const bool wasScheduledRest = scannerRestScheduleSuppressed;
    scannerRestScheduleSuppressed = next;
    if (mfscan::leavingSuppressedWindow(wasScheduledRest, next)) {
      // Bytes queued during rest remain diagnostic-only until one complete
      // frame timeout passes with an empty UART.
      scannerRestBoundaryDiscarding = true;
      scannerRestBoundaryLastByteAt = millis();
    } else if (next) {
      scannerRestBoundaryDiscarding = false;
    }
    scannerRestClockValid = valid;
    scannerSuppressed = mfscan::inputSuppressed(next, scannerRestBoundaryDiscarding);
    Serial.printf("[SCANNER WINDOW] input=%s clock=%s (power unchanged)\n", scannerSuppressed ? "SUPPRESSED" : "ACTIVE", valid ? "VALID" : "UNAVAILABLE");
    scannerRestDisplayChanged();
  }
}

// Capacitive touch (FT6336G capacitive touch, I2C address 0x38). These pins
// remain the verified legacy profile only; the JC compile-only target never
// configures or scans this bus until its peripheral wiring is evidenced.
#define TOUCH_SDA 16
#define TOUCH_SCL 15
#define TOUCH_RST 18
#define TOUCH_INT 17
constexpr uint8_t TOUCH_ADDR = 0x38;
TwoWire touchWire = TwoWire(0);

// 3x4 matrix keypad through PCF8574T. The keypad shares the board's existing
// I2C bus with the FT6336G touch controller. A custom pair scanner allows the
// seven keypad wires to be connected to P0..P7 in any order. One guided
// calibration maps the 12 physical keys and stores the result in NVS.
constexpr uint8_t KEYPAD_ADDRESS_FIRST = 0x20;
constexpr uint8_t KEYPAD_ADDRESS_LAST  = 0x27;
constexpr uint8_t KEYPAD_KEY_COUNT = 12;
constexpr uint32_t KEYPAD_MAPPING_MAGIC = 0x4B503334UL;
constexpr char KEYPAD_NVS_NAMESPACE[] = "mf_keypad";
const char keypadCalibrationKeys[KEYPAD_KEY_COUNT + 1] = "123456789*0#";
uint8_t keypadPairs[KEYPAD_KEY_COUNT] = {0};
bool keypadAvailable = false;
// Isolated keypad diagnostics: never writes MESFlow events or modifies saved mapping.
static bool keypadTestActive = false;
static uint8_t keypadTestPage = 0;
static uint8_t keypadTestDemoPage = 0;
static char keypadTestDigits[19] = "";
static uint8_t keypadTestDigitCount = 0;
static uint32_t keypadTestLastActivity = 0;
static uint32_t keypadTestPressCount = 0;
static int keypadTestRawPair = -1;
static int keypadTestRawLatch = -1;
static uint32_t keypadTestRawLastPoll = 0;
static uint32_t keypadTestLastI2cWarning = 0;
// Grid page of the keypad test (3x4 highlight, entered from the recovery menu
// device-info screen with '9' or "keypad-test grid"). Pure state lives in
// mesflow_keypad_grid_test.h; it never emits business input or touches NVS.
static const uint8_t KEYPAD_TEST_PAGE_GRID = 4;
static mfkgt::State keypadGridState;
static uint32_t keypadTestI2cErrors = 0;
static uint32_t keypadGridShownI2cErrors = 0xFFFFFFFFUL;
static uint32_t keypadGridStatusDrawnAt = 0;
static uint32_t keypadTestScanLastUs = 0;
static uint32_t keypadTestScanMaxUs = 0;
static uint32_t keypadTestDrawLastUs = 0;
static uint32_t keypadTestDrawMaxUs = 0;
static uint32_t keypadTestLoopMaxGapMs = 0;
static uint32_t keypadTestLoopPreviousMs = 0;
static uint32_t keypadTestWebLastMs = 0;
static char keypadTestLastKey = '-';
bool keypadMappingReady = false;
uint8_t keypadAddress = 0;
char keypadNumberBuffer[7] = "";  // 0..999999
uint8_t keypadNumberLength = 0;
uint8_t keypadBufferState = 0xFF;
uint32_t keypadLastPollAt = 0;
int keypadCandidatePair = -1;
int keypadEmittedPair = -1;
uint32_t keypadCandidateSince = 0;
bool keypadCalibrationRequested = false;
bool keypadCalibrationInProgress = false;
char keypadCalibrationRequestSource[16] = "";
bool bootWifiSetupRequested = false;
bool wifiSetupHoldActive = false;
bool wifiSetupHoldTriggered = false;
uint32_t wifiSetupHoldStartedAt = 0;
bool maintenanceMode = false;
bool maintenanceEnteredDuringBoot = false;
bool maintenanceWebActive = false;
uint32_t lastMaintenanceRefreshAt = 0;
uint32_t lastMaintenanceActivityAt = 0;  // idle timeout (mfmt::MAINTENANCE_IDLE_TIMEOUT_MS)
char maintenanceLastIp[16] = "";
char mdnsHostname[64] = "";
bool mdnsReady = false;
int16_t maintenancePendingOverride = -1;

static uint16_t* uiShadowFramebuffer = nullptr;

#if defined(MESFLOW_PROFILE_JC4827_COMPILE_ONLY)
// Adafruit_GFX-compatible drawing facade. Shared UI code retains its existing
// API while NV3041A QSPI owns only the documented JC display pins. The
// compile-only profile does not imply acceptable runtime speed or layout.
class MesflowDisplay : public Adafruit_GFX {
public:
  explicit MesflowDisplay(Arduino_GFX* panel)
      : Adafruit_GFX(MESFLOW_JC_LCD_WIDTH, MESFLOW_JC_LCD_HEIGHT), panel_(panel) {}

  bool begin(int32_t speed) { return panel_->begin(speed); }
  void setRotation(uint8_t rotation) override {
    panel_->setRotation(rotation);
    Adafruit_GFX::setRotation(rotation);
  }
  void invertDisplay(bool invert) override { panel_->invertDisplay(invert); }
  void drawPixel(int16_t x, int16_t y, uint16_t color) override {
    panel_->drawPixel(x, y, color);
    mirrorPixel(x, y, color);
  }
  void writePixel(int16_t x, int16_t y, uint16_t color) override {
    panel_->writePixel(x, y, color);
    mirrorPixel(x, y, color);
  }
  void writeFastHLine(int16_t x, int16_t y, int16_t w, uint16_t color) override {
    panel_->writeFastHLine(x, y, w, color); mirrorRect(x, y, w, 1, color);
  }
  void writeFastVLine(int16_t x, int16_t y, int16_t h, uint16_t color) override {
    panel_->writeFastVLine(x, y, h, color); mirrorRect(x, y, 1, h, color);
  }
  void writeFillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) override {
    panel_->writeFillRect(x, y, w, h, color); mirrorRect(x, y, w, h, color);
  }
  void drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t color) override {
    panel_->drawFastHLine(x, y, w, color); mirrorRect(x, y, w, 1, color);
  }
  void drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t color) override {
    panel_->drawFastVLine(x, y, h, color); mirrorRect(x, y, 1, h, color);
  }
  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) override {
    panel_->fillRect(x, y, w, h, color); mirrorRect(x, y, w, h, color);
  }
  void fillScreen(uint16_t color) override {
    panel_->fillScreen(color); mirrorRect(0, 0, 240, 320, color);
  }
  void drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t color) override {
    panel_->drawLine(x0, y0, x1, y1, color);
  }
  void drawRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) override {
    panel_->drawRect(x, y, w, h, color);
  }

private:
  Arduino_GFX* panel_;
  static void mirrorPixel(int16_t x, int16_t y, uint16_t color) {
#if MESFLOW_UI_SCREENSHOT
    if (uiShadowFramebuffer && x >= 0 && x < 240 && y >= 0 && y < 320)
      uiShadowFramebuffer[y * 240 + x] = color;
#endif
  }
  static void mirrorRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
#if MESFLOW_UI_SCREENSHOT
    if (!uiShadowFramebuffer || w <= 0 || h <= 0) return;
    const int16_t x0 = max<int16_t>(0, x), y0 = max<int16_t>(0, y);
    const int16_t x1 = min<int16_t>(240, x + w), y1 = min<int16_t>(320, y + h);
    for (int16_t yy = y0; yy < y1; ++yy)
      for (int16_t xx = x0; xx < x1; ++xx) uiShadowFramebuffer[yy * 240 + xx] = color;
#endif
  }
};

Arduino_ESP32QSPI jcDisplayBus(MESFLOW_JC_DISPLAY_CS, MESFLOW_JC_DISPLAY_SCK,
                              MESFLOW_JC_DISPLAY_D0, MESFLOW_JC_DISPLAY_D1,
                              MESFLOW_JC_DISPLAY_D2, MESFLOW_JC_DISPLAY_D3);
Arduino_NV3041A jcDisplayPanel(&jcDisplayBus, GFX_NOT_DEFINED, 0, true);
MesflowDisplay tft(&jcDisplayPanel);
#else
class MesflowDisplay : public Adafruit_ILI9341 {
public:
  MesflowDisplay(SPIClass* spi, int8_t dc, int8_t cs, int8_t rst)
      : Adafruit_ILI9341(spi, dc, cs, rst) {}
  void drawPixel(int16_t x, int16_t y, uint16_t color) override { Adafruit_ILI9341::drawPixel(x,y,color); mirrorPixel(x,y,color); }
  void writePixel(int16_t x, int16_t y, uint16_t color) override { Adafruit_ILI9341::writePixel(x,y,color); mirrorPixel(x,y,color); }
  void drawFastHLine(int16_t x,int16_t y,int16_t w,uint16_t color) override { Adafruit_ILI9341::drawFastHLine(x,y,w,color); mirrorRect(x,y,w,1,color); }
  void drawFastVLine(int16_t x,int16_t y,int16_t h,uint16_t color) override { Adafruit_ILI9341::drawFastVLine(x,y,h,color); mirrorRect(x,y,1,h,color); }
  void writeFastHLine(int16_t x,int16_t y,int16_t w,uint16_t color) override { Adafruit_ILI9341::writeFastHLine(x,y,w,color); mirrorRect(x,y,w,1,color); }
  void writeFastVLine(int16_t x,int16_t y,int16_t h,uint16_t color) override { Adafruit_ILI9341::writeFastVLine(x,y,h,color); mirrorRect(x,y,1,h,color); }
  void writeFillRect(int16_t x,int16_t y,int16_t w,int16_t h,uint16_t color) override { Adafruit_ILI9341::writeFillRect(x,y,w,h,color); mirrorRect(x,y,w,h,color); }
  void fillRect(int16_t x,int16_t y,int16_t w,int16_t h,uint16_t color) override { Adafruit_ILI9341::fillRect(x,y,w,h,color); mirrorRect(x,y,w,h,color); }
  void fillScreen(uint16_t color) override { Adafruit_ILI9341::fillScreen(color); mirrorRect(0,0,240,320,color); }

private:
  static void mirrorPixel(int16_t x, int16_t y, uint16_t color) {
#if MESFLOW_UI_SCREENSHOT
    if (uiShadowFramebuffer && x >= 0 && x < 240 && y >= 0 && y < 320)
      uiShadowFramebuffer[y * 240 + x] = color;
#endif
  }
  static void mirrorRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
#if MESFLOW_UI_SCREENSHOT
    if (!uiShadowFramebuffer || w <= 0 || h <= 0) return;
    const int16_t x0 = max<int16_t>(0, x), y0 = max<int16_t>(0, y);
    const int16_t x1 = min<int16_t>(240, x + w), y1 = min<int16_t>(320, y + h);
    for (int16_t yy = y0; yy < y1; ++yy)
      for (int16_t xx = x0; xx < x1; ++xx) uiShadowFramebuffer[yy * 240 + xx] = color;
#endif
  }
};

SPIClass lcdSPI(FSPI);
MesflowDisplay tft(&lcdSPI, TFT_DC, TFT_CS, TFT_RST);
#endif
Preferences prefs;

// Web Device Manager telemetry (technical data is shown only on the web console).
static uint32_t lastInputAtMs = 0;
static uint32_t inputEventCount = 0;
static bool lastInputWasVirtual = false;
static bool lastInputWasKeypad = false;
static char lastInputPreview[24] = "";  // masked type/code only; never raw QR text
static uint32_t lastHealthRequestAtMs = 0;

// -------------------- UI -------------------------------------
constexpr uint8_t LCD_ROTATION = 0;
constexpr int16_t SW = 240;
constexpr int16_t SH = 320;
constexpr int16_t HEADER_H = 36;
constexpr int16_t SCREEN_LEFT_MARGIN = 12;
constexpr int16_t SCREEN_RIGHT_MARGIN = 12;
constexpr int16_t HEADER_Y = 0;
constexpr int16_t CONTENT_TOP = 94;
constexpr int16_t CONTENT_BOTTOM = 260;
constexpr int16_t FOOTER_Y = 272;
constexpr int16_t FOOTER_H = 48;
constexpr int16_t UI_MARGIN = SCREEN_LEFT_MARGIN;
constexpr auto HEADER_LAYOUT = mflcd::headerLayout240x320();
static_assert(SW == HEADER_LAYOUT.screen.width && SH == HEADER_LAYOUT.screen.height,
              "header layout must match the production LCD geometry");
static_assert(HEADER_H == HEADER_LAYOUT.header.height,
              "Last Scan row must remain below the fixed header band");
static_assert(!mflcd::rectanglesOverlap(HEADER_LAYOUT.lastScan.bounds,
                                        HEADER_LAYOUT.pageTitle),
              "Last Scan status must not overlap page titles");
static_assert(!mflcd::rectanglesOverlap(HEADER_LAYOUT.lastScan.bounds,
                                        HEADER_LAYOUT.sectionLabel),
              "Last Scan status must not overlap section labels");
constexpr uint8_t FONT_HEADER = 1;
constexpr uint8_t FONT_TITLE = 3;
constexpr uint8_t FONT_SECTION = 2;
constexpr uint8_t FONT_VALUE = 3;
constexpr uint8_t FONT_OPTION = 2;
constexpr uint8_t FONT_FOOTER = 1;
constexpr uint8_t FONT_SECONDARY = FONT_SECTION;
constexpr uint8_t FONT_BODY = FONT_SECTION;
constexpr uint8_t FONT_NAME = FONT_VALUE;
constexpr uint8_t FONT_QUANTITY = 8;
constexpr uint8_t FONT_ERROR = FONT_TITLE;

// Subtle industrial palette: mostly neutral, color only for status emphasis.
// MESFlow v5 unified midnight-blue theme (RGB565)
// Every screen uses the same dark surface, white typography and blue line icons.
constexpr uint16_t C_BG      = 0x0021; // #05070B near-black
constexpr uint16_t C_PANEL   = 0x0863; // #0B1220 deep navy
constexpr uint16_t C_PANEL_2 = 0x2148; // #1E293B slate border
constexpr uint16_t C_HEADER  = 0x3C1F; // #3B82F6 primary blue
constexpr uint16_t C_TEXT    = 0xFFFF; // #FFFFFF
constexpr uint16_t C_MUTED   = 0x9CF3; // #94A3B8
constexpr uint16_t C_OK      = 0x2E6B; // #22C55E status only
constexpr uint16_t C_WARN    = 0x64BF; // #60A5FA blue attention, no orange
constexpr uint16_t C_ERR     = 0xF2AA; // #F43F5E status only
constexpr uint16_t C_INFO    = 0x64BF; // #60A5FA secondary blue

// -------------------- FORWARD DECLARATIONS -------------------
static bool startKeypadGridTest(const char* source);  // keypad grid test (USB/web/menu)
// Functions used by subsystems before their implementation later in this file.
void clearRuntimeSelection();
void startSetupPortal(const char* reason);
static bool setupPortalEntryAllowed();
static mfsetup::Entry setupPortalEntryDecision();
static bool handleSetupEntryWaitKey(char key);
static bool beginLookupKeyCapture(uint32_t generation);
static void endLookupKeyCapture(bool capturing);
static void applyLookupKeys(uint32_t generation, bool lookupOk);
static uint32_t lookupKeyGeneration = 0;   // one per employee lookup (loopTask)
static void redrawProductionUi();
static void drawRecoveryMenu();
static void serviceSetupPortalInput();
static void cancelSetupPortal();
void startLanProvisioning();
void addAuthHeaders(HTTPClient& http);
void serviceDeviceManagement();
bool loadDeviceConfig();
bool loadOrCreateDeviceIdentity();
bool saveDeviceConfig();
static const char* wifiSlotSsid(int8_t slot);
static const char* wifiSlotPass(int8_t slot);
void serviceStateWatchdog();
void recoverUiFromStuck(const char* reason, bool userRequested = false);
bool sendKioskEvent(const char* eventType, const char* severity, const char* message,
                    const char* recoveryAction, uint32_t stateAgeMs);
void beginSessionTrace();
void endSessionTrace();
bool emitActionEvent(const char* eventType, const char* category,
                     const char* result = nullptr, int httpStatus = 0,
                     uint32_t durationMs = 0, const char* message = nullptr,
                     const char* errorCode = nullptr, const char* inputType = nullptr);
void serviceActionEventQueue();
bool backgroundMemoryAllowed();
uint16_t actionQueueCount();
void readScannerCommands();
static bool requestRuntimeKeypadCalibration(const char* source);
static bool startKeypadTestMode();
static void stopKeypadTestMode();
static void drawKeypadTestMode();
static void handleKeypadTestKey(char key);
static void serviceRuntimeKeypadCalibration();
static void enterMaintenanceMode(bool duringBoot);
static void openRecoveryMenu();
extern bool recoveryMenuActive;
static int recoveryCountdownShown = -1;
static bool recoveryInfoActive = false;
void handleKeypadKey(char key);
static void exitMaintenanceMode();
static void drawMaintenanceScreen();
static void serviceMaintenanceMode();
#if MESFLOW_UI_SCREENSHOT
static void handleDebugScreenshot();
static void handleDebugUiState();
static void handleDebugScreens();
static void handleDebugShowScreen();
#endif


// -------------------- UNIFIED HTTP/HTTPS TRANSPORT ----------
// One transport wrapper for LAN HTTP and Internet HTTPS.
// HTTPClient creates Host, Content-Length/Transfer-Encoding and Connection.
// HTTPClient's connect/read timeouts do not include DNS in Arduino-ESP32 3.3.11.
// Resolve on a low-priority worker, then connect to that resolved IP directly
// while preserving the original hostname for HTTP Host and TLS verification.
// Redirect hosts use the same worker/deadline path; HTTPClient never performs
// a synchronous hostname lookup on the foreground loop.
static constexpr uint32_t DNS_RESOLVE_TIMEOUT_MS = 1200;
static constexpr uint32_t NETWORK_PHASE_MAGIC = 0x4D46504EU; // "MFPN"
enum class NetworkRequestKind : uint8_t { UNKNOWN=0, CATALOG=1, TELEMETRY=2, JSON_GET=3, JSON_POST=4, HEARTBEAT=5, OTA_DOWNLOAD=6 };
enum class NetworkPhase : uint8_t {
  IDLE = 0,
  DNS_WAIT = 1,
  DNS_TIMEOUT = 2,
  DNS_READY = 3,
  HTTP_REQUEST = 4,
  HTTP_RESPONSE = 5
};
static const char* networkRequestName(uint8_t request) {
  switch (static_cast<NetworkRequestKind>(request)) {
    case NetworkRequestKind::CATALOG: return "CATALOG";
    case NetworkRequestKind::TELEMETRY: return "TELEMETRY";
    case NetworkRequestKind::JSON_GET: return "JSON_GET";
    case NetworkRequestKind::JSON_POST: return "JSON_POST";
    case NetworkRequestKind::HEARTBEAT: return "HEARTBEAT";
    case NetworkRequestKind::OTA_DOWNLOAD: return "OTA_DOWNLOAD";
    default: return "UNKNOWN";
  }
}
static const char* networkPhaseName(uint8_t phase) {
  switch (static_cast<NetworkPhase>(phase)) {
    case NetworkPhase::IDLE: return "IDLE";
    case NetworkPhase::DNS_WAIT: return "DNS_WAIT";
    case NetworkPhase::DNS_TIMEOUT: return "DNS_TIMEOUT";
    case NetworkPhase::DNS_READY: return "DNS_READY";
    case NetworkPhase::HTTP_REQUEST: return "HTTP_REQUEST";
    case NetworkPhase::HTTP_RESPONSE: return "HTTP_RESPONSE";
    default: return "UNKNOWN";
  }
}
struct NetworkPhaseRecord {
  uint32_t magic;
  uint32_t sequence;
  uint32_t atMs;
  uint8_t phase;
  uint8_t request;
  uint8_t checksum;
};
RTC_NOINIT_ATTR static NetworkPhaseRecord lastNetworkPhase;
static NetworkPhaseRecord previousBootNetworkPhase{};
static bool previousBootNetworkPhaseValid = false;
static portMUX_TYPE networkPhaseMux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE httpMetricsMux = portMUX_INITIALIZER_UNLOCKED;

static uint8_t networkPhaseChecksum(uint32_t sequence, uint32_t atMs, uint8_t phase, uint8_t request) {
  return static_cast<uint8_t>(0xA7u ^ sequence ^ (sequence >> 8) ^ (sequence >> 16) ^ (sequence >> 24) ^
                              atMs ^ (atMs >> 8) ^ (atMs >> 16) ^ (atMs >> 24) ^ phase ^ request);
}
static void setNetworkPhase(NetworkPhase phase, NetworkRequestKind request) {
  portENTER_CRITICAL(&networkPhaseMux);
  uint32_t sequence = lastNetworkPhase.magic == NETWORK_PHASE_MAGIC ? lastNetworkPhase.sequence + 1 : 1;
  lastNetworkPhase.magic = NETWORK_PHASE_MAGIC;
  lastNetworkPhase.sequence = sequence;
  lastNetworkPhase.atMs = millis();
  lastNetworkPhase.phase = static_cast<uint8_t>(phase);
  lastNetworkPhase.request = static_cast<uint8_t>(request);
  lastNetworkPhase.checksum = networkPhaseChecksum(sequence, lastNetworkPhase.atMs, lastNetworkPhase.phase,
                                                    lastNetworkPhase.request);
  portEXIT_CRITICAL(&networkPhaseMux);
}
static bool readNetworkPhase(NetworkPhaseRecord& record) {
  portENTER_CRITICAL(&networkPhaseMux);
  record = lastNetworkPhase;
  const bool valid = record.magic == NETWORK_PHASE_MAGIC &&
         record.checksum == networkPhaseChecksum(record.sequence, record.atMs, record.phase, record.request);
  portEXIT_CRITICAL(&networkPhaseMux);
  return valid;
}

static constexpr size_t DNS_HOST_CAPACITY = 128;
struct DnsResolveRequest { uint32_t sequence; char host[DNS_HOST_CAPACITY]; };
struct DnsResolveResult { uint32_t sequence; bool ok; uint8_t ipType; uint8_t address[16]; };
static QueueHandle_t dnsRequestQueue = nullptr;
static QueueHandle_t dnsResultQueue = nullptr;
static SemaphoreHandle_t dnsRequestMutex = nullptr;
static TaskHandle_t dnsWorkerTask = nullptr;
static portMUX_TYPE dnsWorkerMux = portMUX_INITIALIZER_UNLOCKED;
static bool dnsWorkerBusy = false;
static uint32_t dnsRequestSequence = 0;
static uint32_t dnsLastResolveDurationMs = 0;
static uint32_t httpLastRequestDurationMs = 0;
static uint32_t httpMaxRequestDurationMs = 0;

static bool dnsWorkerIsBusy() {
  bool busy;
  portENTER_CRITICAL(&dnsWorkerMux); busy = dnsWorkerBusy; portEXIT_CRITICAL(&dnsWorkerMux);
  return busy;
}
static uint32_t beginHttpPhase(NetworkRequestKind request) {
  const uint32_t startedAt = millis();
  setNetworkPhase(NetworkPhase::HTTP_REQUEST, request);
  return startedAt;
}
static void finishHttpPhase(uint32_t startedAt, NetworkRequestKind request) {
  const uint32_t elapsed = millis() - startedAt;
  portENTER_CRITICAL(&httpMetricsMux);
  httpLastRequestDurationMs = elapsed;
  if (elapsed > httpMaxRequestDurationMs) httpMaxRequestDurationMs = elapsed;
  portEXIT_CRITICAL(&httpMetricsMux);
  setNetworkPhase(NetworkPhase::HTTP_RESPONSE, request);
}

static void dnsResolverWorker(void*) {
  DnsResolveRequest request;
  for (;;) {
    if (xQueueReceive(dnsRequestQueue, &request, portMAX_DELAY) != pdTRUE) continue;
    portENTER_CRITICAL(&dnsWorkerMux); dnsWorkerBusy = true; portEXIT_CRITICAL(&dnsWorkerMux);
    DnsResolveResult result{};
    result.sequence = request.sequence;
    IPAddress resolvedAddress;
    result.ok = WiFi.hostByName(request.host, resolvedAddress) == 1;
    if (result.ok) {
      result.ipType = static_cast<uint8_t>(resolvedAddress.type());
      const size_t addressBytes = resolvedAddress.type() == IPv4 ? 4 : 16;
      for (size_t i = 0; i < addressBytes; ++i) result.address[i] = resolvedAddress[i];
    }
    xQueueOverwrite(dnsResultQueue, &result);
    portENTER_CRITICAL(&dnsWorkerMux); dnsWorkerBusy = false; portEXIT_CRITICAL(&dnsWorkerMux);
  }
}

static bool ensureDnsResolver() {
  if (dnsWorkerTask) return true;
  if (!dnsRequestQueue) dnsRequestQueue = xQueueCreate(1, sizeof(DnsResolveRequest));
  if (!dnsResultQueue) dnsResultQueue = xQueueCreate(1, sizeof(DnsResolveResult));
  if (!dnsRequestMutex) dnsRequestMutex = xSemaphoreCreateMutex();
  if (!dnsRequestQueue || !dnsResultQueue || !dnsRequestMutex) return false;
  if (xTaskCreatePinnedToCore(dnsResolverWorker, "mesflow-dns", 4096, nullptr, 1, &dnsWorkerTask, 0) != pdPASS) {
    dnsWorkerTask = nullptr;
    return false;
  }
  return true;
}

struct FreeRtosDnsDriver {
  using Result = DnsResolveResult;
  static constexpr size_t kHostCapacity = DNS_HOST_CAPACITY;
  NetworkRequestKind requestKind;

  size_t hostCapacity() const { return kHostCapacity; }
  bool parseLiteral(const char* host, IPAddress& address) const { return address.fromString(host); }
  bool workerReady() const {
    return dnsWorkerTask && dnsRequestQueue && dnsResultQueue && dnsRequestMutex;
  }
  bool tryAcquire() const { return xSemaphoreTake(dnsRequestMutex, 0) == pdTRUE; }
  void release() const { xSemaphoreGive(dnsRequestMutex); }
  bool workerBusy() const { return dnsWorkerIsBusy(); }
  void drainResults() const {
    DnsResolveResult stale{};
    while (xQueueReceive(dnsResultQueue, &stale, 0) == pdTRUE) {}
  }
  uint32_t nextSequence() const {
    ++dnsRequestSequence;
    if (!dnsRequestSequence) ++dnsRequestSequence;
    return dnsRequestSequence;
  }
  bool sendRequest(uint32_t sequence, const char* host) const {
    DnsResolveRequest request{};
    request.sequence = sequence;
    const size_t hostLength = strlen(host);
    memcpy(request.host, host, hostLength + 1);
    return xQueueSend(dnsRequestQueue, &request, 0) == pdTRUE;
  }
  uint32_t nowMs() const { return millis(); }
  bool receiveResult(Result& result, uint32_t waitMs) const {
    return xQueueReceive(dnsResultQueue, &result, pdMS_TO_TICKS(waitMs)) == pdTRUE;
  }
  uint32_t resultSequence(const Result& result) const { return result.sequence; }
  bool resultSucceeded(const Result& result) const { return result.ok; }
  IPAddress resultAddress(const Result& result) const {
    return IPAddress(static_cast<IPType>(result.ipType), result.address);
  }
  void markWait() const { setNetworkPhase(NetworkPhase::DNS_WAIT, requestKind); }
  void markFailure() const { setNetworkPhase(NetworkPhase::DNS_TIMEOUT, requestKind); }
  void markReady() const { setNetworkPhase(NetworkPhase::DNS_READY, requestKind); }
  void recordDuration(uint32_t elapsed) const {
    portENTER_CRITICAL(&httpMetricsMux);
    dnsLastResolveDurationMs = elapsed;
    portEXIT_CRITICAL(&httpMetricsMux);
  }
};

static bool resolveHostAddressWithDeadline(const char* host, NetworkRequestKind requestKind, IPAddress& address) {
  FreeRtosDnsDriver driver{requestKind};
  return mfdns::resolveHostWithDeadline(host, DNS_RESOLVE_TIMEOUT_MS, driver, address);
}

static bool resolveHostWithDeadline(const String& url, NetworkRequestKind requestKind,
                                    char* hostOut, size_t hostOutSize, IPAddress& address) {
  const char* scheme = strstr(url.c_str(), "://");
  if (!scheme || !hostOut || hostOutSize == 0) return false;
  const char* hostStart = scheme + 3;
  const char* hostEnd = hostStart;
  if (*hostStart == '[') {
    ++hostStart;
    hostEnd = strchr(hostStart, ']');
    if (!hostEnd) return false;
  } else {
    while (*hostEnd && *hostEnd != '/' && *hostEnd != '?' && *hostEnd != '#' && *hostEnd != ':') ++hostEnd;
  }
  const size_t hostLength = static_cast<size_t>(hostEnd - hostStart);
  if (hostLength == 0 || hostLength >= hostOutSize) return false;
  memcpy(hostOut, hostStart, hostLength); hostOut[hostLength] = '\0';
  return resolveHostAddressWithDeadline(hostOut, requestKind, address);
}

class MesResolvedPlainClient : public NetworkClient {
public:
  void setResolvedEndpoint(const char* host, const IPAddress& address, NetworkRequestKind kind) {
    const size_t length = host ? strlen(host) : 0;
    if (length >= sizeof(_resolvedHost)) { _resolvedHost[0] = '\0'; return; }
    if (length) memcpy(_resolvedHost, host, length + 1); else _resolvedHost[0] = '\0';
    _resolvedAddress = address;
    requestKind_ = kind;
  }
  int connect(const char* host, uint16_t port, int32_t timeout) override {
    return mfdns::connectResolvedEndpoint(
        host, port, timeout, _resolvedHost, _resolvedAddress,
        [this](const char* redirectHost, IPAddress& address) {
          return resolveHostAddressWithDeadline(redirectHost, requestKind_, address);
        },
        [this](const IPAddress& address, uint16_t targetPort, int32_t targetTimeout, const char*) {
          return NetworkClient::connect(address, targetPort, targetTimeout);
        });
  }
private:
  char _resolvedHost[128] = {};
  IPAddress _resolvedAddress;
  NetworkRequestKind requestKind_ = NetworkRequestKind::UNKNOWN;
};

class MesResolvedSecureClient : public NetworkClientSecure {
public:
  void setResolvedEndpoint(const char* host, const IPAddress& address, NetworkRequestKind kind) {
    const size_t length = host ? strlen(host) : 0;
    if (length >= sizeof(_resolvedHost)) { _resolvedHost[0] = '\0'; return; }
    if (length) memcpy(_resolvedHost, host, length + 1); else _resolvedHost[0] = '\0';
    _resolvedAddress = address;
    requestKind_ = kind;
  }
  int connect(const char* host, uint16_t port, int32_t timeout) override {
    return mfdns::connectResolvedEndpoint(
        host, port, timeout, _resolvedHost, _resolvedAddress,
        [this](const char* redirectHost, IPAddress& address) {
          return resolveHostAddressWithDeadline(redirectHost, requestKind_, address);
        },
        [this](const IPAddress& address, uint16_t targetPort, int32_t targetTimeout, const char* hostname) {
          _timeout = targetTimeout;
          // The resolved IP selects the socket destination; URL hostname remains TLS SNI/CA identity.
          return NetworkClientSecure::connect(address, targetPort, hostname, _CA_cert, _cert, _private_key);
        });
  }
private:
  char _resolvedHost[128] = {};
  IPAddress _resolvedAddress;
  NetworkRequestKind requestKind_ = NetworkRequestKind::UNKNOWN;
};

class MesHttpSession {
public:
  bool begin(const String& url,
             uint16_t connectTimeoutMs,
             uint16_t requestTimeoutMs,
             uint16_t clientTimeoutSeconds,
             bool useHttp10 = true,
             bool followRedirects = false,
             NetworkRequestKind requestKind = NetworkRequestKind::UNKNOWN) {
    end();
    // Every kiosk request: strict authority (the host checked is the host
    // HTTPClient connects to) and https for any public host. No token, device
    // secret or business record ever leaves over plain HTTP to the Internet.
    if (!mfswitch::requestUrlAllowed(url.c_str())) {
      Serial.println("[NETWORK] request refused: URL not https or authority not strict");
      return false;
    }
    secure_ = url.startsWith("https://");
    requestKind_ = requestKind;

    char resolvedHost[128] = {};
    IPAddress resolvedAddress;
    if (!resolveHostWithDeadline(url, requestKind_, resolvedHost, sizeof(resolvedHost), resolvedAddress)) {
      Serial.println("[NETWORK] DNS timeout or resolver busy; request skipped before HTTP");
      return false;
    }
    plainClient_.setResolvedEndpoint(resolvedHost, resolvedAddress, requestKind_);
    secureClient_.setResolvedEndpoint(resolvedHost, resolvedAddress, requestKind_);

    plainClient_.setTimeout(clientTimeoutSeconds);
    // Public Internet HTTPS uses the ESP-IDF certificate bundle. Never fall
    // back to setInsecure(): an untrusted OTA endpoint must fail closed.
    if (secure_) {
      if (!mfdns::configureVerifiedTls(secureClient_, MESFLOW_ROOT_CA_PEM, requestTimeoutMs)) return false;
    }
    secureClient_.setTimeout(clientTimeoutSeconds);

    http_.setConnectTimeout(connectTimeoutMs);
    http_.setTimeout(requestTimeoutMs);
    http_.setReuse(false);
    http_.useHTTP10(useHttp10);
    mfdns::configureRedirects(http_, followRedirects && mfswitch::kFollowRedirects, HTTPC_STRICT_FOLLOW_REDIRECTS);

    begun_ = secure_
        ? mfdns::beginAtOriginalUrl(http_, secureClient_, url)
        : mfdns::beginAtOriginalUrl(http_, plainClient_, url);
    return begun_;
  }

  HTTPClient& http() { return http_; }
  bool isSecure() const { return secure_; }

  void end() {
    if (begun_) http_.end();
    plainClient_.stop();
    secureClient_.stop();
    begun_ = false;
  }

  ~MesHttpSession() { end(); }

private:
  MesResolvedPlainClient plainClient_;
  MesResolvedSecureClient secureClient_;
  HTTPClient http_;
  bool secure_ = false;
  bool begun_ = false;
  NetworkRequestKind requestKind_ = NetworkRequestKind::UNKNOWN;
};

static void addJsonHeaders(HTTPClient& http) {
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Accept", "application/json");
  http.addHeader("User-Agent", "MESFlow-ESP32/4.0.13-LIGHT-HTTP-LOOKUP");
}

// -------------------- STATE ----------------------------------
enum class UiState : uint8_t {
  BOOT,
  WIFI,
  BINDING,
  READY,
  SIM_SCAN_WORKER,
  LOOKUP_WORKER,
  WORKER_OK,
  SIM_SCAN_OPERATION,
  LOOKUP_OPERATION,
  OPERATION_OK,
  STARTING,
  START_SUCCESS,
  ACTIVE_SESSION,
  INPUT_GOOD,
  INPUT_DEFECT,
  ASK_REWORK,
  INPUT_REWORK,
  CONFIRM_QTY,
  FINISHING,
  FINISH_RETRY,
  FINISH_SUCCESS,
  ERROR_STATE,
  OFFLINE,
  SYNC_PENDING,
  TOUCH_TEST
};

UiState uiState = UiState::BOOT;
uint32_t stateEnteredAt = 0;
bool returnToReadyAfterError = false;
uint32_t lastHeartbeatAt = 0;
uint32_t lastHeartbeatSuccessAt = 0;
int lastHeartbeatHttpStatus = 0;
bool lastHeartbeatTransportOk = false;
constexpr uint32_t HEARTBEAT_MS = 20000;
// OTA polling is deliberately short for kiosk/test operation.  A successful
// check/no-update sleeps 12s; network/Agent errors retry after 25s.
constexpr uint32_t OTA_CHECK_INTERVAL_MS = 12UL * 1000UL;
constexpr uint32_t OTA_RETRY_INTERVAL_MS = 25UL * 1000UL;
static uint8_t otaCheckFailures = 0;   // consecutive failed checks -> 25 s, 50 s, ... up to 30 min
static uint32_t otaRetryIntervalMs() {
  uint32_t ms = OTA_RETRY_INTERVAL_MS;
  for (uint8_t i = 0; i < otaCheckFailures && ms < 5UL * 60UL * 1000UL; i++) ms *= 2;  // cap 5 min, never hours
  return ms < 30UL * 60UL * 1000UL ? ms : 30UL * 60UL * 1000UL;
}
uint32_t lastOtaCheckAt = 0;
// Bumped on every accepted MESFlow server switch (loopTask only). Work that
// captured the previous server (a background catalog job) must not be applied.
uint32_t serverChangeGeneration = 0;
// Origin binding (#60). OTA_AGENT_ORIGIN = the server whose verified-TLS
// heartbeat advertised a MESFLOW-sourced Agent; DATA_ORIGIN = the server that
// owns the LittleFS catalog/session cache, business journal and telemetry.
char OTA_AGENT_ORIGIN[192] = "";
char DATA_ORIGIN[192] = "";
// Local business data belongs to another server (older firmware switched
// without purging): it is never sent to, nor used offline for, this server.
bool dataOriginQuarantined = false;
// An interrupted server switch could not be completed (NVS failure / corrupt
// redo journal): no kiosk token leaves the device until maintenance re-applies.
bool serverSwitchFailClosed = false;
const char* serverSwitchRecoveryState = "NONE";
bool otaAvailableWaitingIdle = false;
bool otaCheckSucceeded = false;
volatile bool otaCheckTaskRunning = false;
static portMUX_TYPE otaSleepMux = portMUX_INITIALIZER_UNLOCKED;
static mfks::OtaSleepGate otaSleepGate;
bool otaLinkReady = false;
char otaFirmwareId[40] = "", otaTargetVersion[40] = "", otaTargetBuild[40] = "";
char otaDownloadUrl[384] = "", otaExpectedSha256[65] = "";
size_t otaExpectedSize = 0;
char otaClaimId[40] = "", otaTargetProfile[80] = "", otaRunningArtifact[40] = "";
long otaTargetId = 0;
bool otaForce = false, otaAllowDowngrade = false;
uint32_t otaAvailableSince = 0;          // first time this claim waited for a safe point
uint32_t otaLastWaitEventAt = 0;
volatile bool otaInstallInProgress = false;  // new scans are refused while true
bool otaBootReportPending = false;           // boot identity ACK not yet delivered
uint32_t otaScanRefusedAt = 0;
// Giai phong kiosk neu cong nhan quet the de ket thuc session roi bo di.
// Chi reset giao dien cuc bo; KHONG tu dong finish session tren server.
constexpr uint32_t QUANTITY_INPUT_IDLE_TIMEOUT_MS = 120000;
constexpr uint32_t QUANTITY_CONFIRM_IDLE_TIMEOUT_MS = 60000;
constexpr uint8_t HEARTBEAT_FAILS_TO_OFFLINE = 3;
uint8_t heartbeatFailCount = 0;
uint32_t lastStateWatchdogAt = 0;
uint32_t lastUserActionAt = 0;
uint32_t lastLoopAliveAt = 0;
static mfbackground::Turn backgroundTurn;
// FINISH UI cleanup must run after HTTP/ArduinoJson stack frames are released.
volatile bool deferredFinishReset = false;
uint32_t stateRecoveryCount = 0;
uint32_t lastRecoveryAt = 0;
char lastRecoveryReason[64] = "";
uint32_t cancelTouchStartedAt = 0;
bool cancelTouchActive = false;

// -------------------- LIVE ACTIVITY --------------------------
// Action events are best-effort telemetry. They never block or replace the
// durable START/FINISH transaction journal.
constexpr char ACTION_QUEUE_PATH[] = "/kiosk_action_queue.jsonl";
constexpr char ACTION_QUEUE_TMP_PATH[] = "/kiosk_action_queue.tmp";
constexpr char ACTION_QUEUE_BAK_PATH[] = "/kiosk_action_queue.jsonl.bak";
constexpr char ACTION_QUEUE_BAD_PATH[] = "/kiosk_action_queue.corrupt.preserved";
constexpr uint16_t ACTION_QUEUE_MAX = 100;
constexpr size_t ACTION_QUEUE_MAX_BYTES = 64U * 1024U;
constexpr uint32_t ACTION_QUEUE_RETRY_MS = 15000;
char sessionTraceId[96] = "";
uint32_t clientEventCounter = 0;
uint32_t clientEventCounterLimit = 0;
bool clientEventIdsReady = false;
uint8_t actionQueueFailures = 0;
uint32_t actionQueueNextRetryAt = 0;
uint32_t kioskBootCount = 0;
uint8_t abnormalBootStreak = 0;
bool safeDegradedMode = false;
char safeModeReason[48] = "";
bool mainTaskWdtReady = false;
uint32_t maxMainLoopGapMs = 0;
uint32_t lowMemoryDeferrals = 0;
mfmem::BackgroundMemoryGuard backgroundMemoryGuard;
uint32_t lastOfflineAckAtEpoch = 0;
uint32_t offlineSyncAttempts = 0;
int lastOfflineSyncHttpStatus = 0;
char lastOfflineSyncResult[32] = "NEVER";
uint32_t lastActionQueueRetryAt = 0;
uint32_t actionQueueDropped = 0;

bool backgroundMemoryAllowed(){
  const bool wasDeferred=backgroundMemoryGuard.deferred();
  const bool allowed=backgroundMemoryGuard.allow(ESP.getFreeHeap(),heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  if(!allowed&&!wasDeferred)++lowMemoryDeferrals;
  return allowed;
}

// -------------------- TOUCH TEST -----------------------------
bool touchAvailable = false;
bool touchWasDown = false;
uint16_t touchX = 0, touchY = 0;
uint32_t touchCount = 0;
uint16_t touchButtonCount[4] = {0, 0, 0, 0};
int16_t touchSliderValue = 50;

// -------------------- CLOCK ----------------------------------
// Clock is synchronized from heartbeat server_epoch when available.
// NTP remains a fallback. The screen only redraws the clock when the minute
// changes, so it does not flicker or waste SPI bandwidth.
constexpr time_t MIN_VALID_EPOCH = 1700000000;
// 240px header: name + stable ID on the left, clock and signal at the right.
// Header network indicator: blinking green means Wi-Fi + MES connection are alive.
constexpr int16_t NET_LED_X = HEADER_LAYOUT.networkIndicator.x + 10;
constexpr int16_t NET_LED_Y = HEADER_LAYOUT.networkIndicator.y + 10;
constexpr uint32_t NET_LED_BLINK_MS = 1200;
uint32_t lastNetLedBlinkAt = 0;
bool netLedOn = false;
bool lastNetConnected = false;
int8_t lastWifiBars = -1;
uint8_t lastDrawnServerState = 0xFF;
uint32_t lastClockCheckAt = 0;
int lastClockMinuteKey = -1;

struct RuntimeData {
  char kioskToken[128] = "";

  // Runtime state is explicit. IDs from MESFlow may be strings, so the
  // kiosk must never use numeric id == 0 to decide whether a scan exists.
  bool hasWorker = false;
  bool hasOperation = false;

  int workerId = 0;
  char workerQr[96] = "";
  char workerCode[32] = "";
  char workerName[64] = "";

  int operationId = 0;
  char operationQr[96] = "";
  char operationCode[48] = "";
  char operationName[72] = "";
  char po[40] = "";
  char part[40] = "";

  int activeSessionId = 0;
  char activeGroupId[128] = "";
  char activeStartTime[40] = "";

  char batchToken[128] = "";
  char finishToken[128] = "";

  int lastHttpStatus = 0;
  char lastError[160] = "";

  bool bound = false;
  bool online = false;
};

RuntimeData rt;

// Several operations open at once for one employee (server migration
// 0054_multi_open_session_per_employee: at most ONE open session per
// operation, any number of operations). The kiosk keeps a short list and
// picks one by SCANNING its operation QR, never by position.
constexpr uint8_t MAX_OPEN_OPS = 6;
struct OpenOp {
  int sessionId = 0;          // > 0 server session id, -1 local (start not acked yet)
  int operationId = 0;
  char localId[56] = "";      // local session id when sessionId == -1
  char opQr[96] = "";
  char opName[72] = "";
  char po[40] = "";
  char part[40] = "";
};
OpenOp openOps[MAX_OPEN_OPS];
uint8_t openOpCount = 0;


// ============================================================
// Durable transaction journal
// A START/FINISH request is written to NVS BEFORE it is sent. It is removed
// only after the server confirms HTTP 2xx. Therefore a WiFi drop, timeout or
// reboot cannot silently lose a production transaction.
// To keep behavior deterministic on a shared kiosk, only one unresolved
// transaction is allowed; the kiosk waits for synchronization before accepting
// another worker.
// ============================================================
enum class PendingType : uint8_t { NONE = 0, START = 1, FINISH = 2 };

struct PendingTransaction {
  uint32_t magic = 0x4D465458; // "MFTX"
  uint16_t version = 1;
  uint8_t type = 0;
  uint8_t reserved = 0;
  char token[128] = "";
  char workerQr[96] = "";
  char workerName[64] = "";
  char operationQr[96] = "";
  char operationName[72] = "";
  char groupId[128] = "";
  int32_t sessionId = 0;
  int32_t goodQty = 0;
  int32_t defectQty = 0;
  uint32_t createdUptime = 0;
  uint32_t checksum = 0;
};

PendingTransaction pendingTx;
uint32_t lastPendingRetryAt = 0;
constexpr uint32_t PENDING_RETRY_MS = 10000;

// Offline mode starts only after a sustained outage, avoiding mode flapping.
constexpr uint32_t OFFLINE_ENTER_AFTER_MS = 45000;
constexpr uint32_t OFFLINE_SYNC_RETRY_MS = 5000;
constexpr uint32_t WIFI_SWITCH_AFTER_MS = 45000;
constexpr uint32_t WIFI_PRIMARY_RECHECK_MS = 10UL * 60UL * 1000UL;
// A stale snapshot remains usable offline and is audited by its revision.
constexpr uint16_t MAX_OFFLINE_EVENTS = 500;
constexpr uint16_t MAX_CACHED_WORKERS = 160;
constexpr uint16_t MAX_CACHED_OPERATIONS = 320;
constexpr uint16_t MAX_OFFLINE_SESSIONS = 80;
const char* OFFLINE_SYNC_PATH = "/api/station/events/sync";

uint32_t fnv1a32(const uint8_t* data, size_t len) {
  uint32_t hash = 2166136261UL;
  for (size_t i = 0; i < len; ++i) {
    hash ^= data[i];
    hash *= 16777619UL;
  }
  return hash;
}

uint32_t pendingChecksum(const PendingTransaction& tx) {
  PendingTransaction copy = tx;
  copy.checksum = 0;
  return fnv1a32(reinterpret_cast<const uint8_t*>(&copy), sizeof(copy));
}

bool hasPendingTransaction() {
  return pendingTx.magic == 0x4D465458 &&
         pendingTx.version == 1 &&
         pendingTx.type != static_cast<uint8_t>(PendingType::NONE) &&
         pendingTx.checksum == pendingChecksum(pendingTx);
}

bool savePendingTransaction() {
  pendingTx.magic = 0x4D465458;
  pendingTx.version = 1;
  pendingTx.checksum = pendingChecksum(pendingTx);
  prefs.begin("mesflow", false);
  size_t written = prefs.putBytes("pending_tx", &pendingTx, sizeof(pendingTx));
  prefs.end();
  bool ok = written == sizeof(pendingTx);
  Serial.printf("[JOURNAL] save type=%u token=%s bytes=%u %s\n",
                pendingTx.type, pendingTx.token,
                static_cast<unsigned>(written), ok ? "OK" : "FAIL");
  return ok;
}

void clearPendingTransaction() {
  prefs.begin("mesflow", false);
  prefs.remove("pending_tx");
  prefs.end();
  pendingTx = PendingTransaction();
  pendingTx.type = static_cast<uint8_t>(PendingType::NONE);
  pendingTx.checksum = pendingChecksum(pendingTx);
  Serial.println("[JOURNAL] cleared");
}

bool loadPendingTransaction() {
  prefs.begin("mesflow", true);
  size_t len = prefs.getBytesLength("pending_tx");
  size_t read = 0;
  if (len == sizeof(PendingTransaction)) {
    read = prefs.getBytes("pending_tx", &pendingTx, sizeof(pendingTx));
  }
  prefs.end();

  if (read == sizeof(PendingTransaction) && hasPendingTransaction()) {
    Serial.printf("[JOURNAL] recovered type=%u token=%s session=%ld\n",
                  pendingTx.type, pendingTx.token,
                  static_cast<long>(pendingTx.sessionId));
    return true;
  }

  if (len > 0) {
    Serial.println("[JOURNAL] invalid/corrupt pending transaction; keeping kiosk blocked");
    pendingTx = PendingTransaction();
    pendingTx.type = static_cast<uint8_t>(PendingType::FINISH);
    strlcpy(pendingTx.token, "CORRUPT-JOURNAL", sizeof(pendingTx.token));
    pendingTx.checksum = pendingChecksum(pendingTx);
    return true;
  }
  return false;
}


// Forward declarations used by the offline subsystem.
void safeCopy(char* dst, size_t size, const char* src);
void setError(int status, const char* message);
void setUi(UiState next);
void resetForNextWorker();
void drawSimple(const char* title, const char* line1, const char* line2, const char* footer, uint16_t accent);
void drawTopClock(bool force = false);
void serviceNetworkIndicator(bool force = false);
void drawError();
void syncClockFromServer(uint32_t serverEpoch);
void handleSerialLine(String line);
bool httpPostJson(const char* path, DynamicJsonDocument& request, DynamicJsonDocument& response, bool auth, bool quick = false, const char* baseOverride = nullptr, bool trackLinkState = true);

// ============================================================
// Offline cache + append-only event journal (LittleFS)
// ============================================================
constexpr uint32_t OFF_MAGIC = 0x4D464F46; // MFOF
constexpr uint16_t OFF_VERSION = 1;
const char* WORKER_CACHE_FILE = "/workers.bin";
const char* OP_CACHE_FILE = "/operations.bin";
const char* SESSION_FILE = "/offline_sessions.bin";
const char* EVENT_LOG_FILE = "/offline_events.log";
const char* EVENT_LOG_TMP_FILE = "/offline_events.compact.tmp";
const char* EVENT_LOG_BAK_FILE = "/offline_events.compact.bak";
const char* EVENT_LOG_BAD_FILE = "/offline_events.corrupt.preserved";

struct CachedWorker {
  uint32_t magic = OFF_MAGIC;
  char qr[96] = "";
  char code[32] = "";
  char name[64] = "";
  uint32_t cachedEpoch = 0;
  uint32_t checksum = 0;
};
using CachedOperation = mfoc::Operation;
struct OfflineSession {
  uint32_t magic = OFF_MAGIC;
  char localSessionId[56] = "";
  char workerQr[96] = "";
  char workerName[64] = "";
  char operationQr[96] = "";
  char operationName[72] = "";
  uint32_t startSequence = 0;
  uint32_t startEpoch = 0;
  char startEventId[64] = "";
  uint8_t finishPending = 0;
  char finishEventId[64] = "";
  uint32_t finishSequence = 0;
  int32_t finishGoodQty = 0;
  int32_t finishDefectQty = 0;
  uint32_t finishEpoch = 0;
  uint32_t checksum = 0;
};
enum class OfflineEventType : uint8_t { START = 1, FINISH = 2 };
enum class LogRecordType : uint8_t { EVENT = 1, ACK = 2, REJECT = 3 };
struct OfflineLogRecord {
  uint32_t magic = OFF_MAGIC;
  uint16_t version = OFF_VERSION;
  uint8_t recordType = 0;
  uint8_t eventType = 0;
  char eventId[64] = "";
  char localSessionId[56] = "";
  char workerQr[96] = "";
  char workerName[64] = "";
  char operationQr[96] = "";
  char operationName[72] = "";
  int32_t goodQty = 0;
  int32_t defectQty = 0;
  uint32_t sequence = 0;
  uint32_t eventEpoch = 0;
  uint32_t bootId = 0;
  uint32_t checksum = 0;
};

// Large offline buffers live in PSRAM so Wi-Fi/HTTP/JSON keep enough internal SRAM.
CachedWorker* workerCache = nullptr;
CachedOperation* operationCache = nullptr;
OfflineSession* offlineSessions = nullptr;
char (*offlineAckScratch)[64] = nullptr;
uint16_t workerCacheCount = 0, operationCacheCount = 0, offlineSessionCount = 0;
uint32_t wifiLostAt = 0, lastOfflineSyncAt = 0, bootId = 0;
uint8_t offlineSyncFailures = 0;
uint32_t offlineNextSyncAt = 0;
uint32_t lastOfflineSyncEpoch = 0;
uint32_t lastCatalogAutoRefreshAt = 0, lastCatalogAutoAttemptAt = 0;
char lastWorkingSetGeneratedAt[40] = "";  // RAM only: a reboot accepts any fresh REPLACE
bool offlineMode = false, fsReady = false, offlineBuffersReady = false;
bool offlineJournalHealthy = true;
bool pendingOfflineCountCacheValid = false;
uint16_t pendingOfflineCountCache = 0;
bool actionQueueHealthy = true;
mfqueue::Diagnostic actionQueueDiagnostic;
char offlineSnapshotRevision[32] = "unknown";

// FORENSICS (2026-09-09): field report "de lau, quet ma lai la bi reset" --
// the kiosk sits idle, then a scan appears to reboot it. Three different
// mechanisms can produce that same visible symptom and they need completely
// different fixes:
//   1. task-watchdog force-reboot (setup()'s 40s net, armed 2026-08-22 round
//      5) fired because a blocking network call -- DNS in particular, which
//      is NOT bounded by our connect/request timeouts -- hung the main loop;
//   2. brownout: the scanner's illumination LED current spike (plus a WiFi
//      re-association burst right after idle) sagging a marginal 5V supply;
//   3. no reboot at all -- WiFi was simply down at that instant, the scan
//      failed with "WiFi chua ket noi", and the operator had to scan again.
// esp_reset_reason() tells 1 and 2 apart definitively, and the WiFi outage
// counters below tell 3 apart from both. All of it was previously only
// reachable inside a bind/heartbeat payload -- and kiosk_events /
// kiosk_client_events are empty (0 rows) in every MESFlow database on this
// host, so in practice nothing was recorded anywhere. Surfaced in
// buildRemoteStatusText() instead, which the LAN web console and the serial
// `show` command both dump without needing the server to be reachable at all.
esp_reset_reason_t bootResetReason = ESP_RST_UNKNOWN;
uint32_t bootAtMs = 0;
uint16_t wifiDropCount = 0;          // confirmed outages since boot (post grace period)
uint32_t lastWifiDropAt = 0;         // millis() of the most recent confirmed outage
uint32_t lastWifiRecoveredAt = 0;    // millis() when it came back
uint32_t longestWifiOutageMs = 0;    // worst confirmed outage this boot
using ServerLinkState = mflink::ServerLinkState;
ServerLinkState serverLinkState = ServerLinkState::UNKNOWN;
uint8_t serverSuccessStreak = 0, serverFailureStreak = 0;
bool suppressNetworkUiErrors = false;
uint16_t workerCacheCapacity = MAX_CACHED_WORKERS;
uint16_t operationCacheCapacity = MAX_CACHED_OPERATIONS;
uint16_t offlineSessionCapacity = MAX_OFFLINE_SESSIONS;
uint16_t offlineAckCapacity = MAX_OFFLINE_EVENTS;

// TEMP DIAGNOSTIC (2026-08-22, round 3): serverLinkState degrading toward
// UNREACHABLE with offlineMode stuck at 1 means something is actually
// failing in the background (heartbeat and/or the offline-event sync POST
// both run regardless of offlineMode/user action), but whichever setError()
// fires LAST always overwrites rt.lastHttpStatus/rt.lastError before anyone
// can look at the screen -- so the real failing status gets clobbered by the
// time an operator sees anything. Remember it separately, tagged by source.
int lastLinkFailureStatus = 0;
char lastLinkFailureSource[16] = "";
// Repaint the READY header after a server-link transition without interrupting
// scanner, keypad or an active production workflow.
static bool readyNetworkRedrawNeeded = false;

void recordServerResult(bool success,bool wifiDown=false,int status=0,const char* source=nullptr){
  const bool wasOnline = rt.online;
  if(success){serverFailureStreak=0;if(serverSuccessStreak<2)serverSuccessStreak++;if(serverSuccessStreak>=2)serverLinkState=ServerLinkState::AVAILABLE;}
  else{serverSuccessStreak=0;
    const mflink::LinkFailureState failure = mflink::applyServerFailure(
        {serverLinkState, serverFailureStreak}, !wifiDown);
    serverFailureStreak = failure.failureStreak;
    serverLinkState = failure.state;
    lastLinkFailureStatus=status;
    if(source) safeCopy(lastLinkFailureSource,sizeof(lastLinkFailureSource),source);
  }
  rt.online=serverLinkState==ServerLinkState::AVAILABLE;
  if (rt.online != wasOnline) readyNetworkRedrawNeeded = true;
  if (!rt.online) otaLinkReady = false;
}

static void freeOfflineBuffers() {
  if (workerCache) heap_caps_free(workerCache);
  if (operationCache) heap_caps_free(operationCache);
  if (offlineSessions) heap_caps_free(offlineSessions);
  if (offlineAckScratch) heap_caps_free(offlineAckScratch);
  workerCache = nullptr; operationCache = nullptr;
  offlineSessions = nullptr; offlineAckScratch = nullptr;
  offlineBuffersReady = false;
}

bool allocateOfflineBuffers() {
  if (offlineBuffersReady) return true;
  freeOfflineBuffers();

  const bool usePsram = psramFound() && ESP.getFreePsram() > 256U * 1024U;
  uint32_t caps = usePsram ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                           : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

  // Without PSRAM keep a smaller but useful cache so HTTP/JSON still has RAM.
  workerCacheCapacity = usePsram ? MAX_CACHED_WORKERS : 80;
  operationCacheCapacity = usePsram ? MAX_CACHED_OPERATIONS : 120;
  offlineSessionCapacity = usePsram ? MAX_OFFLINE_SESSIONS : 16;
  offlineAckCapacity = usePsram ? MAX_OFFLINE_EVENTS : 64;

  workerCache = static_cast<CachedWorker*>(heap_caps_calloc(
      workerCacheCapacity, sizeof(CachedWorker), caps));
  operationCache = static_cast<CachedOperation*>(heap_caps_calloc(
      operationCacheCapacity, sizeof(CachedOperation), caps));
  offlineSessions = static_cast<OfflineSession*>(heap_caps_calloc(
      offlineSessionCapacity, sizeof(OfflineSession), caps));
  offlineAckScratch = static_cast<char (*)[64]>(heap_caps_calloc(
      offlineAckCapacity, 64, caps));

  offlineBuffersReady = workerCache && operationCache && offlineSessions && offlineAckScratch;
  if (!offlineBuffersReady) {
    freeOfflineBuffers();
    Serial.printf("[MEM] Buffer allocation failed mode=%s heap=%u psram=%u\n",
                  usePsram ? "PSRAM" : "HEAP",
                  static_cast<unsigned>(ESP.getFreeHeap()),
                  static_cast<unsigned>(ESP.getFreePsram()));
    return false;
  }

  Serial.printf("[MEM] Buffers mode=%s workers=%u ops=%u sessions=%u ack=%u heap=%u psram=%u\n",
                usePsram ? "PSRAM" : "HEAP", workerCacheCapacity,
                operationCacheCapacity, offlineSessionCapacity, offlineAckCapacity,
                static_cast<unsigned>(ESP.getFreeHeap()),
                static_cast<unsigned>(ESP.getFreePsram()));
  return true;
}

uint32_t objectChecksum(const void* ptr, size_t len, size_t checksumOffset) {
  uint8_t temp[sizeof(OfflineLogRecord)];
  if (len > sizeof(temp)) return 0;
  memcpy(temp, ptr, len);
  memset(temp + checksumOffset, 0, sizeof(uint32_t));
  return fnv1a32(temp, len);
}

template<typename T> bool validObject(const T& obj) {
  return obj.magic == OFF_MAGIC && obj.checksum == objectChecksum(&obj, sizeof(T), offsetof(T, checksum));
}
template<typename T> void sealObject(T& obj) {
  obj.magic = OFF_MAGIC;
  obj.checksum = objectChecksum(&obj, sizeof(T), offsetof(T, checksum));
}

// The cache format evolves independently of the immutable v1 business journal.
bool validObject(const CachedOperation& obj) {
  return obj.magic == mfoc::CACHE_MAGIC &&
      memchr(obj.qr, 0, sizeof(obj.qr)) && memchr(obj.code, 0, sizeof(obj.code)) &&
      memchr(obj.station, 0, sizeof(obj.station)) && obj.operationId >= 0 &&
      obj.checksum == objectChecksum(&obj, sizeof(obj), offsetof(CachedOperation, checksum));
}
void sealObject(CachedOperation& obj) {
  obj.magic = mfoc::CACHE_MAGIC;
  obj.checksum = objectChecksum(&obj, sizeof(obj), offsetof(CachedOperation, checksum));
}

uint32_t currentEpoch() {
  time_t now = time(nullptr);
  return now > 1700000000 ? static_cast<uint32_t>(now) : 0;
}
uint32_t nextDeviceSequence() {
  prefs.begin("mesflow", false);
  uint32_t seq = prefs.getUInt("event_seq", 0) + 1;
  prefs.putUInt("event_seq", seq);
  prefs.end();
  return seq;
}

bool atomicWrite(const char* path, const uint8_t* data, size_t len) {
  String tmp = String(path) + ".tmp";
  File f = LittleFS.open(tmp, "w");
  if (!f) return false;
  size_t n = f.write(data, len); f.flush(); f.close();
  if (n != len) { LittleFS.remove(tmp); return false; }
  LittleFS.remove(path);
  return LittleFS.rename(tmp, path);
}

template<typename T> uint16_t loadArray(const char* path, T* dst, uint16_t maxCount) {
  File f = LittleFS.open(path, "r"); if (!f) return 0;
  uint16_t count = 0; T item;
  while (count < maxCount && f.read(reinterpret_cast<uint8_t*>(&item), sizeof(T)) == sizeof(T)) {
    if (validObject(item)) dst[count++] = item;
  }
  f.close(); return count;
}
template<typename T> bool saveArray(const char* path, T* src, uint16_t count) {
  return atomicWrite(path, reinterpret_cast<const uint8_t*>(src), sizeof(T) * count);
}

uint16_t loadOperationCache() {
  File f = LittleFS.open(OP_CACHE_FILE, "r");
  if (!f) return 0;
  uint16_t count = 0;
  while (count < operationCacheCapacity) {
    uint32_t magic = 0;
    if (f.read(reinterpret_cast<uint8_t*>(&magic), sizeof(magic)) != sizeof(magic)) break;
    CachedOperation item{};
    if (magic == mfoc::LEGACY_MAGIC) {
      mfoc::LegacyOperation old{};
      old.magic = magic;
      if (f.read(reinterpret_cast<uint8_t*>(&old) + sizeof(magic), sizeof(old) - sizeof(magic)) != sizeof(old) - sizeof(magic)) break;
      if (!validObject(old) || !memchr(old.qr, 0, sizeof(old.qr)) ||
          !memchr(old.station, 0, sizeof(old.station))) continue;
      item = mfoc::migrate(old);
      sealObject(item);
    } else if (magic == mfoc::CACHE_MAGIC) {
      item.magic = magic;
      if (f.read(reinterpret_cast<uint8_t*>(&item) + sizeof(magic), sizeof(item) - sizeof(magic)) != sizeof(item) - sizeof(magic)) break;
      if (!validObject(item)) continue;
    } else break; // Unknown layout: preserve the file; never reinterpret its bytes.
    operationCache[count++] = item;
  }
  f.close();
  // Migration is in RAM only. Existing atomic cache saves write v2 later;
  // boot never rewrites cache files, sessions, or queued event identities.
  return count;
}

void loadOfflineStorage() {
  if (!fsReady || !offlineBuffersReady) return;
  workerCacheCount = loadArray(WORKER_CACHE_FILE, workerCache, workerCacheCapacity);
  operationCacheCount = loadOperationCache();
  offlineSessionCount = loadArray(SESSION_FILE, offlineSessions, offlineSessionCapacity);
  Serial.printf("[OFFLINE] cache workers=%u ops=%u sessions=%u\n", workerCacheCount, operationCacheCount, offlineSessionCount);
}

void cacheWorkerNow(const char* qr, const char* code, const char* name) {
  if (dataOriginQuarantined) return;
  if (!fsReady || !offlineBuffersReady || !qr || !qr[0]) return;
  int idx = -1; for (uint16_t i=0;i<workerCacheCount;i++) if (!strcmp(workerCache[i].qr,qr)) { idx=i; break; }
  if (idx < 0) { if (workerCacheCount >= workerCacheCapacity) idx = 0; else idx = workerCacheCount++; }
  CachedWorker &w=workerCache[idx]; memset(&w,0,sizeof(w));
  safeCopy(w.qr,sizeof(w.qr),qr); safeCopy(w.code,sizeof(w.code),code); safeCopy(w.name,sizeof(w.name),name);
  w.cachedEpoch=currentEpoch(); if(!w.cachedEpoch) w.cachedEpoch=1; sealObject(w); saveArray(WORKER_CACHE_FILE,workerCache,workerCacheCount);
}
void cacheOperationNow(const char* qr, int operationId, const char* code,
                       const char* name, const char* po, const char* part, uint32_t serverAlias = 0) {
  if (!fsReady || !offlineBuffersReady || !qr || !qr[0]) return;
  CachedOperation incoming{};
  mfoc::copyIdentity(incoming.qr, qr);
  mfoc::copyIdentity(incoming.code, code);
  if (!mfoc::copyIdentity(incoming.station, STATION_CODE)) return;
  incoming.operationId = operationId > 0 ? operationId : mfoc::operationId(qr);
  safeCopy(incoming.name, sizeof(incoming.name), name);
  safeCopy(incoming.po, sizeof(incoming.po), po);
  safeCopy(incoming.part, sizeof(incoming.part), part);
  incoming.cachedEpoch = currentEpoch();
  if (!incoming.cachedEpoch) incoming.cachedEpoch = 1;
  int idx = -1;
  for (uint16_t i = 0; i < operationCacheCount; ++i) {
    const auto& old = operationCache[i];
    if (strcmp(old.station, STATION_CODE)) continue;
    if (mfoc::sameId(old, incoming) ||
        (!old.operationId && !strcmp(old.qr, qr))) { idx = i; break; }
  }
  if (idx < 0) {
    if (operationCacheCount < operationCacheCapacity) idx = operationCacheCount++;
    else {
      idx = 0;
      // An evicted row remains evidence that this legacy label is ambiguous.
      mfoc::noteCollisions(incoming, operationCache[idx]);
    }
  } else incoming.ambiguousAliases = operationCache[idx].ambiguousAliases;
  // Server evidence (lookup alias_flags) covers rows this device never saw.
  incoming.ambiguousAliases |= serverAlias & 7U;
  operationCache[idx] = incoming;
  for (uint16_t i = 0; i < operationCacheCount; ++i) {
    if (i != idx) {
      mfoc::noteCollisions(operationCache[i], operationCache[idx]);
      mfoc::noteCollisions(operationCache[idx], operationCache[i]);
      sealObject(operationCache[i]);
    }
  }
  sealObject(operationCache[idx]);
  saveArray(OP_CACHE_FILE, operationCache, operationCacheCount);
}
// Drop one row by immutable id (online lookup says it is terminal).
void forgetCachedOperation(int operationId) {
  if (!fsReady || !offlineBuffersReady || operationId <= 0) return;
  uint16_t w = 0;
  for (uint16_t i = 0; i < operationCacheCount; ++i)
    if (operationCache[i].operationId != operationId) operationCache[w++] = operationCache[i];
  if (w == operationCacheCount) return;
  operationCacheCount = w;
  saveArray(OP_CACHE_FILE, operationCache, operationCacheCount);
}
CachedWorker* findCachedWorker(const char* qr){for(uint16_t i=0;i<workerCacheCount;i++)if(!strcmp(workerCache[i].qr,qr))return &workerCache[i];return nullptr;}
int resolveCachedOperation(const char* qr) {
  return mfoc::resolve(operationCache, operationCacheCount, STATION_CODE, qr);
}
CachedOperation* findCachedOperation(const char* qr) {
  const int index = resolveCachedOperation(qr);
  return index >= 0 ? &operationCache[index] : nullptr;
}
int findOfflineSession(const char* workerQr){for(uint16_t i=0;i<offlineSessionCount;i++)if(!strcmp(offlineSessions[i].workerQr,workerQr))return i;return -1;}

bool saveOfflineSessions(){for(uint16_t i=0;i<offlineSessionCount;i++)sealObject(offlineSessions[i]);return saveArray(SESSION_FILE,offlineSessions,offlineSessionCount);}

bool eventHasTerminalRecord(const char* eventId);
bool knownOfflineLogRecordType(uint8_t type){return type==(uint8_t)LogRecordType::EVENT||type==(uint8_t)LogRecordType::ACK||type==(uint8_t)LogRecordType::REJECT;}
uint16_t countPendingOfflineEvents() {
  if(!fsReady || !offlineBuffersReady)return 0; uint16_t ackCount=0,eventCount=0;
  if(!offlineJournalHealthy)return offlineAckCapacity;
  if(pendingOfflineCountCacheValid)return pendingOfflineCountCache;
  if(!LittleFS.exists(EVENT_LOG_FILE)){pendingOfflineCountCache=0;pendingOfflineCountCacheValid=true;return 0;}
  File f=LittleFS.open(EVENT_LOG_FILE,"r"); if(!f)return 0; OfflineLogRecord r;
  if(f.size()%sizeof(OfflineLogRecord)!=0){offlineJournalHealthy=false;f.close();Serial.println("[OFFLINE] journal has partial record; preserved and writes paused");return offlineAckCapacity;}
  bool overflow=false;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r)){
    if(!validObject(r)||!knownOfflineLogRecordType(r.recordType)){offlineJournalHealthy=false;f.close();Serial.println("[OFFLINE] journal checksum/type invalid; preserved and writes paused");return offlineAckCapacity;}
    if(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT){
      bool duplicate=false;for(uint16_t i=0;i<ackCount;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){duplicate=true;break;}
      if(!duplicate){if(ackCount<offlineAckCapacity)safeCopy(offlineAckScratch[ackCount++],64,r.eventId);else overflow=true;}
    }
  }
  f.seek(0);while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r)){
    if(!validObject(r)||!knownOfflineLogRecordType(r.recordType)){offlineJournalHealthy=false;f.close();Serial.println("[OFFLINE] journal checksum/type invalid; preserved and writes paused");return offlineAckCapacity;}
    if(r.recordType!=(uint8_t)LogRecordType::EVENT)continue;
    bool answered=false;
    if(!overflow){for(uint16_t i=0;i<ackCount;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){answered=true;break;}}
    else answered=eventHasTerminalRecord(r.eventId);
    if(!answered)eventCount++;
  }
  f.close();pendingOfflineCountCache=eventCount;pendingOfflineCountCacheValid=true;return eventCount;
}

uint32_t countTerminalOfflineRecords() {
  if(!fsReady||!LittleFS.exists(EVENT_LOG_FILE))return 0;
  if(!offlineBuffersReady){File raw=LittleFS.open(EVENT_LOG_FILE,"r");if(!raw)return 0;OfflineLogRecord item;uint32_t total=0;while(raw.read((uint8_t*)&item,sizeof(item))==sizeof(item))if(validObject(item)&&(item.recordType==(uint8_t)LogRecordType::ACK||item.recordType==(uint8_t)LogRecordType::REJECT))total++;raw.close();return total;}
  File f=LittleFS.open(EVENT_LOG_FILE,"r");if(!f)return 0;OfflineLogRecord r;uint16_t count=0;bool overflow=false;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r))if(validObject(r)&&(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT)){
    bool found=false;for(uint16_t i=0;i<count;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){found=true;break;}
    if(!found){if(count<offlineAckCapacity)safeCopy(offlineAckScratch[count++],64,r.eventId);else overflow=true;}
  }
  if(overflow)count=offlineAckCapacity;
  f.close();return count;
}

uint32_t oldestPendingOfflineAgeSeconds(){
  const uint32_t now=currentEpoch();if(!now||!fsReady||!offlineBuffersReady)return 0;
  uint16_t ackCount=0;bool overflow=false;OfflineLogRecord r;
  File f=LittleFS.open(EVENT_LOG_FILE,"r");if(!f)return 0;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r))if(validObject(r)&&(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT)){
    bool duplicate=false;for(uint16_t i=0;i<ackCount;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){duplicate=true;break;}
    if(!duplicate){if(ackCount<offlineAckCapacity)safeCopy(offlineAckScratch[ackCount++],64,r.eventId);else overflow=true;}
  }
  f.seek(0);uint32_t oldest=0;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r))if(validObject(r)&&r.recordType==(uint8_t)LogRecordType::EVENT){
    bool answered=false;if(!overflow){for(uint16_t i=0;i<ackCount;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){answered=true;break;}}else answered=eventHasTerminalRecord(r.eventId);
    if(!answered&&r.eventEpoch&&r.eventEpoch<=now&&now-r.eventEpoch>oldest)oldest=now-r.eventEpoch;
  }
  f.close();return oldest;
}

bool sessionReferencesOfflineEvent(const char* eventId){
  if(!eventId||!eventId[0]||!offlineSessions)return false;
  for(uint16_t i=0;i<offlineSessionCount;i++)
    if(!strcmp(offlineSessions[i].startEventId,eventId)||!strcmp(offlineSessions[i].finishEventId,eventId))return true;
  return false;
}

uint32_t countRetainedSessionTerminalRecords(){
  if(!fsReady||!offlineBuffersReady||!offlineSessions||!offlineSessionCount||
     !LittleFS.exists(EVENT_LOG_FILE))return 0;
  File f=LittleFS.open(EVENT_LOG_FILE,"r");if(!f)return offlineAckCapacity;
  uint16_t count=0;bool overflow=false;OfflineLogRecord r;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r)){
    if(!validObject(r)||!knownOfflineLogRecordType(r.recordType)){
      offlineJournalHealthy=false;overflow=true;break;
    }
    if(r.recordType!=(uint8_t)LogRecordType::ACK&&r.recordType!=(uint8_t)LogRecordType::REJECT)continue;
    if(!sessionReferencesOfflineEvent(r.eventId))continue;
    bool duplicate=false;for(uint16_t i=0;i<count;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){duplicate=true;break;}
    if(!duplicate){if(count<offlineAckCapacity)safeCopy(offlineAckScratch[count++],64,r.eventId);else overflow=true;}
  }
  f.close();return overflow?offlineAckCapacity:count;
}

bool compactEventLogIfNeeded();
bool eventHasTerminalRecord(const char* eventId){
  if(!fsReady||!eventId||!eventId[0])return false;
  File f=LittleFS.open(EVENT_LOG_FILE,"r");if(!f)return false;OfflineLogRecord r;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r))
    if(validObject(r)&&(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT)&&!strcmp(r.eventId,eventId)){f.close();return true;}
  f.close();return false;
}
bool appendLogRecord(OfflineLogRecord &r) {
  if(!fsReady||!offlineJournalHealthy)return false;
  const size_t total=LittleFS.totalBytes(),used=LittleFS.usedBytes();
  const bool terminal=r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT;
  if(terminal&&countTerminalOfflineRecords()>=offlineAckCapacity){
    compactEventLogIfNeeded();
    if(countTerminalOfflineRecords()>=offlineAckCapacity){setError(-41,"NHAT KY OFFLINE CAN PHUC HOI");return false;}
  }
  if(total){
    const uint32_t pending=countPendingOfflineEvents();
    const uint32_t retained=countRetainedSessionTerminalRecords();
    uint32_t liveRecords=pending+retained+2U;
    if(terminal){
      // Reserve for a successful response's ACK and atomic compacted journal.
      // Pending count includes the event being acknowledged, so this is
      // deliberately conservative and leaves room for referenced session ACKs.
      liveRecords=pending+retained+2U;
    }else{
      // The newly admitted business event must itself retain enough space for
      // its eventual ACK/REJECT and the atomic compacted output.
      liveRecords=pending+1U+retained+2U;
    }
    const size_t reserve=mfoj::compactedJournalReserve(liveRecords,sizeof(r),4096U);
    if(!mfoj::canAppendRecordWithReserve(total,used,sizeof(r),reserve)){
      setError(-41,"BỘ NHỚ ĐÃ ĐẦY - KHÔNG LƯU ĐƯỢC GIAO DỊCH");return false;
    }
  }
  if(total&&used*100U/total>=85U)Serial.printf("[OFFLINE] storage warning used=%u%%\n",(unsigned)(used*100U/total));
  sealObject(r); File f=LittleFS.open(EVENT_LOG_FILE,"a");if(!f)return false;
  size_t n=f.write((uint8_t*)&r,sizeof(r));f.flush();f.close();
  if(n!=sizeof(r)){offlineJournalHealthy=false;Serial.println("[OFFLINE] partial record write; journal preserved and writes paused");return false;}
  pendingOfflineCountCacheValid=false;
  if(terminal&&mfoj::shouldCompactAckJournal(countTerminalOfflineRecords(),offlineAckCapacity))compactEventLogIfNeeded();
  return true;
}
bool appendAck(const char* eventId){OfflineLogRecord a;memset(&a,0,sizeof(a));a.magic=OFF_MAGIC;a.version=OFF_VERSION;a.recordType=(uint8_t)LogRecordType::ACK;safeCopy(a.eventId,sizeof(a.eventId),eventId);return appendLogRecord(a);}
bool appendReject(const char* eventId,const char* reason){OfflineLogRecord a;memset(&a,0,sizeof(a));a.magic=OFF_MAGIC;a.version=OFF_VERSION;a.recordType=(uint8_t)LogRecordType::REJECT;safeCopy(a.eventId,sizeof(a.eventId),eventId);safeCopy(a.operationName,sizeof(a.operationName),reason);return appendLogRecord(a);}

bool eventExistsInLog(const char* eventId) {
  if(!fsReady || !eventId || !eventId[0]) return false;
  File f=LittleFS.open(EVENT_LOG_FILE,"r"); if(!f)return false; OfflineLogRecord r;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r)) { if(validObject(r) && r.recordType==(uint8_t)LogRecordType::EVENT && !strcmp(r.eventId,eventId)){f.close();return true;} }
  f.close(); return false;
}
bool appendOfflineEventWithIdentity(OfflineEventType type,const char* eventId,uint32_t sequence,const char* localSessionId,const char* workerQr,const char* workerName,const char* operationQr,const char* operationName,int goodQty,int defectQty,uint32_t epoch,int repairableQty=0){
  if(eventExistsInLog(eventId)) return true;
  if(countPendingOfflineEvents()>=offlineAckCapacity){setError(-41,"BO NHO OFFLINE DAY");return false;}
  OfflineLogRecord e;memset(&e,0,sizeof(e));e.magic=OFF_MAGIC;e.version=OFF_VERSION;e.recordType=(uint8_t)LogRecordType::EVENT;e.eventType=(uint8_t)type;e.sequence=sequence;e.eventEpoch=epoch;e.bootId=bootId;
  safeCopy(e.eventId,sizeof(e.eventId),eventId);safeCopy(e.localSessionId,sizeof(e.localSessionId),localSessionId);safeCopy(e.workerQr,sizeof(e.workerQr),workerQr);safeCopy(e.workerName,sizeof(e.workerName),workerName);safeCopy(e.operationQr,sizeof(e.operationQr),operationQr);safeCopy(e.operationName,sizeof(e.operationName),operationName);e.goodQty=goodQty;e.defectQty=defectQty;
  // Preserve the v1 on-flash record size. FINISH does not need workerName for
  // replay (workerQr is canonical), so this field safely carries rework qty.
  if(type==OfflineEventType::FINISH) snprintf(e.workerName,sizeof(e.workerName),"RW:%d",repairableQty);
  return appendLogRecord(e);
}

bool enqueueOfflineEvent(OfflineEventType type,const char* localSessionId,int goodQty=0,int defectQty=0){
  uint32_t seq=nextDeviceSequence(); char eventId[64]; snprintf(eventId,sizeof(eventId),"%s-%010lu",DEVICE_ID,(unsigned long)seq);
  bool ok=appendOfflineEventWithIdentity(type,eventId,seq,localSessionId,rt.workerQr,rt.workerName,rt.operationQr,rt.operationName,goodQty,defectQty,currentEpoch());
  if(!ok){setError(-42,"KHONG LUU DUOC OFFLINE");return false;}
  Serial.printf("[OFFLINE] queued %s seq=%lu pending=%u\n",type==OfflineEventType::START?"START":"FINISH",(unsigned long)seq,countPendingOfflineEvents());return true;
}

bool isOperationQr(const char* qr){return mfqr::isOperationQr(qr);}
int operationIdFromQr(const char* qr){
  const int id = mfoc::operationId(qr);
  if (id > 0) return id;
  const CachedOperation* cached = findCachedOperation(qr);
  return cached ? cached->operationId : 0;
}
void clearOpenOps(){openOpCount=0;}
int findOpenOp(const char* qr){
  const int cached = resolveCachedOperation(qr);
  if (cached == mfoc::AMBIGUOUS) return -1;
  const int id = cached >= 0 ? operationCache[cached].operationId : mfoc::operationId(qr);
  for(uint8_t i=0;i<openOpCount;i++){
    if(openOps[i].opQr[0]&&!strcmp(openOps[i].opQr,qr))return i;
    if(id>0&&(openOps[i].operationId==id||operationIdFromQr(openOps[i].opQr)==id))return i;
  }
  return -1;
}
bool addOpenOp(const OpenOp& o){
  if(openOpCount>=MAX_OPEN_OPS)return false;
  if(o.opQr[0]&&findOpenOp(o.opQr)>=0)return false;
  if(o.operationId>0)for(uint8_t i=0;i<openOpCount;i++)if(openOps[i].operationId==o.operationId)return false;
  openOps[openOpCount++]=o;return true;
}
int findOfflineSessionFor(const char* workerQr,const char* opQr){for(uint16_t i=0;i<offlineSessionCount;i++)if(!strcmp(offlineSessions[i].workerQr,workerQr)&&!strcmp(offlineSessions[i].operationQr,opQr))return i;return -1;}
int findOfflineSessionForOp(const char* workerQr,const char* opQr,int opId){
  const int byQr=findOfflineSessionFor(workerQr,opQr);
  if(byQr>=0||opId<=0)return byQr;
  for(uint16_t i=0;i<offlineSessionCount;i++)
    if(!strcmp(offlineSessions[i].workerQr,workerQr)&&operationIdFromQr(offlineSessions[i].operationQr)==opId)return i;
  return -1;
}
int findOfflineSessionByLocalId(const char* id){if(!id||!id[0])return -1;for(uint16_t i=0;i<offlineSessionCount;i++)if(!strcmp(offlineSessions[i].localSessionId,id))return i;return -1;}
// True when the server has answered (ACK or REJECT) the event, i.e. the local
// START is no longer the only record of that session.
bool eventAnswered(const char* eventId){
  if(!fsReady||!eventId||!eventId[0])return false;
  File f=LittleFS.open(EVENT_LOG_FILE,"r");if(!f)return false;OfflineLogRecord r;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r)){if(validObject(r)&&(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT)&&!strcmp(r.eventId,eventId)){f.close();return true;}}
  f.close();return false;
}

static bool abnormalResetReason(esp_reset_reason_t reason){
  return reason==ESP_RST_TASK_WDT||reason==ESP_RST_INT_WDT||reason==ESP_RST_WDT||reason==ESP_RST_PANIC;
}

static void recordBootHealth(){
  Preferences bootPrefs;
  if(!bootPrefs.begin("mesflow",false)){safeDegradedMode=true;safeCopy(safeModeReason,sizeof(safeModeReason),"BOOT_GUARD_NVS_UNAVAILABLE");return;}
  kioskBootCount=bootPrefs.getULong("boot_count",0)+1;
  abnormalBootStreak=bootPrefs.getUChar("abn_boots",0);
  if(abnormalResetReason(bootResetReason)&&abnormalBootStreak<255)abnormalBootStreak++;
  const bool countOk=bootPrefs.putULong("boot_count",kioskBootCount)==sizeof(kioskBootCount);
  const bool streakOk=bootPrefs.putUChar("abn_boots",abnormalBootStreak)==sizeof(abnormalBootStreak);
  bootPrefs.end();
  safeDegradedMode=!countOk||!streakOk||mfoj::shouldEnterSafeMode(abnormalBootStreak);
  if(safeDegradedMode)safeCopy(safeModeReason,sizeof(safeModeReason),countOk&&streakOk?"WATCHDOG_OR_PANIC_STREAK":"BOOT_GUARD_NVS_WRITE_FAILED");
  else safeModeReason[0]='\0';
}

static void clearAbnormalBootStreakAfterStableHealth(){
  static uint32_t healthySince=0;
  if(!abnormalBootStreak||safeDegradedMode||!rt.online||WiFi.status()!=WL_CONNECTED||heartbeatFailCount||
     !lastHeartbeatAt||millis()-lastHeartbeatAt>2*HEARTBEAT_MS||hasPendingTransaction()||
     countPendingOfflineEvents()>0||otaInstallInProgress){healthySince=0;return;}
  if(!healthySince){healthySince=millis();return;}
  if(millis()-healthySince<10UL*60UL*1000UL)return;
  Preferences p;if(!p.begin("mesflow",false))return;
  const bool cleared=p.putUChar("abn_boots",0)==sizeof(uint8_t);p.end();
  if(cleared){abnormalBootStreak=0;healthySince=millis();}
}
bool finishPendingFor(const char* workerQr,const char* opQr,int opId){
  if(!fsReady||!offlineBuffersReady||countPendingOfflineEvents()==0)return false;
  File f=LittleFS.open(EVENT_LOG_FILE,"r");if(!f)return false;
  OfflineLogRecord r;uint16_t ackCount=0;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r))
    if(validObject(r)&&(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT)&&ackCount<offlineAckCapacity)
      safeCopy(offlineAckScratch[ackCount++],64,r.eventId);
  f.seek(0);
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r)){
    if(!validObject(r)||r.recordType!=(uint8_t)LogRecordType::EVENT||r.eventType!=(uint8_t)OfflineEventType::FINISH)continue;
    if(strcmp(r.workerQr,workerQr))continue;
    const int storedId = operationIdFromQr(r.operationQr);
    // An old FINISH may have lost its legacy alias after refresh/eviction.
    // Until replay reconciles it, do not offer another FINISH for this worker.
    // A null QR/zero ID query below asks only for this unresolved case.
    const bool unresolved = mfoc::legacyQr(r.operationQr) && storedId == 0;
    const bool sameOp=unresolved||(opQr&&opQr[0]&&!strcmp(r.operationQr,opQr))||(opId>0&&storedId==opId);
    if(!sameOp)continue;
    bool answered=false;
    for(uint16_t i=0;i<ackCount;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){answered=true;break;}
    if(!answered){f.close();return true;}
  }
  f.close();return false;
}
void removeOfflineSessionAt(uint16_t si){for(uint16_t i=si+1;i<offlineSessionCount;i++)offlineSessions[i-1]=offlineSessions[i];offlineSessionCount--;}
// Local sessions of this worker that the list does not have yet. Online
// (serverKnown=true): only STARTs the server has not answered -- an answered
// START is in the server list while open, and a local record the server no
// longer lists was finished elsewhere: it is dropped (it used to come back as a
// "ghost" session after an online finish). Offline: every local session.
void mergeLocalOpenOps(const char* workerQr,bool serverKnown){
  bool changed=false;
  for(uint16_t i=0;i<offlineSessionCount;i++){
    OfflineSession&s=offlineSessions[i];
    if(strcmp(s.workerQr,workerQr)||s.finishPending)continue;
    if(serverKnown&&eventAnswered(s.startEventId)){
      if(findOpenOp(s.operationQr)<0){Serial.printf("[MULTI-OP] bo session cuc bo da dong: %s\n",s.localSessionId);removeOfflineSessionAt(i);i--;changed=true;}
      continue;
    }
    if(findOpenOp(s.operationQr)>=0)continue;
    OpenOp o;o.sessionId=-1;o.operationId=operationIdFromQr(s.operationQr);safeCopy(o.localId,sizeof(o.localId),s.localSessionId);safeCopy(o.opQr,sizeof(o.opQr),s.operationQr);safeCopy(o.opName,sizeof(o.opName),s.operationName);
    addOpenOp(o);
  }
  if(changed)saveOfflineSessions();
}
void selectOpenOp(uint8_t i){
  OpenOp&o=openOps[i];
  rt.activeSessionId=o.sessionId;rt.operationId=o.operationId;rt.hasOperation=true;
  safeCopy(rt.activeGroupId,sizeof(rt.activeGroupId),o.sessionId<0?o.localId:"");
  safeCopy(rt.operationQr,sizeof(rt.operationQr),o.opQr);safeCopy(rt.operationName,sizeof(rt.operationName),o.opName);
  safeCopy(rt.po,sizeof(rt.po),o.po);safeCopy(rt.part,sizeof(rt.part),o.part);
  demoGoodQty=0;demoReworkQty=0;demoDefectQty=0;
}
// After an employee scan: one open OP -> straight to its quantity (unchanged
// behaviour); several -> the employee screen lists them and an OP scan picks one.
void enterAfterWorkerScan(){
  rt.activeSessionId=0;rt.activeGroupId[0]='\0';
  if(openOpCount==1){selectOpenOp(0);setUi(UiState::INPUT_GOOD);}
  else setUi(UiState::WORKER_OK);
}

bool offlineLookupWorker(const char* qr){
  if(dataOriginQuarantined){setError(-45,"DU LIEU SERVER KHAC");return false;}
  CachedWorker* w=findCachedWorker(qr);if(!w){setError(-43,"THE CHUA CO CACHE");return false;}
  clearRuntimeSelection();rt.hasWorker=true;safeCopy(rt.workerQr,sizeof(rt.workerQr),qr);safeCopy(rt.workerCode,sizeof(rt.workerCode),w->code);safeCopy(rt.workerName,sizeof(rt.workerName),w->name);
  clearOpenOps();mergeLocalOpenOps(qr,false);enterAfterWorkerScan();
  return true;
}
bool offlineLookupOperationAndStart(const char* qr){
  if(dataOriginQuarantined){setError(-45,"DU LIEU SERVER KHAC");return false;}
  const int index = resolveCachedOperation(qr);
  if (index < 0) { setError(-44, index == mfoc::AMBIGUOUS ? "MA MO HO - IN LAI QR" : "MA CHUA CO CACHE"); return false; }
  CachedOperation* o = &operationCache[index];
  // Lookup can first teach us the alias/ID (online path). Recheck after that
  // lookup as well as before it, so another label cannot append a second START.
  const int open = findOpenOp(qr);
  if (open >= 0) { selectOpenOp(open); setUi(UiState::INPUT_GOOD); return true; }
  const int existing = findOfflineSessionForOp(rt.workerQr, qr, o->operationId);
  if (existing >= 0) {
    if (offlineSessions[existing].finishPending) { setError(-48, "CHO DONG BO SESSION"); return false; }
    mergeLocalOpenOps(rt.workerQr, false);
    const int restored = findOpenOp(qr);
    if (restored >= 0) { selectOpenOp(restored); setUi(UiState::INPUT_GOOD); return true; }
    setError(-45, "QUA NHIEU SESSION"); return false;
  }
  for (uint16_t i = 0; i < offlineSessionCount; ++i) {
    const auto& s = offlineSessions[i];
    if (!strcmp(s.workerQr, rt.workerQr) && !operationIdFromQr(s.operationQr)) {
      setError(-44, "MA CU CHUA RO - DONG BO"); return false;
    }
  }
  if (finishPendingFor(rt.workerQr, nullptr, 0)) {
    setError(-44, "MA CU CHUA RO - DONG BO"); return false;
  }
  if(offlineSessionCount>=offlineSessionCapacity){setError(-45,"QUA NHIEU SESSION");return false;}
  rt.hasOperation=true; rt.operationId=o->operationId;
  // Only NEW journal records use canonical identity; replay remains byte-stable.
  if (o->operationId > 0) snprintf(rt.operationQr, sizeof(rt.operationQr), "WF|OPID|%ld", static_cast<long>(o->operationId));
  else safeCopy(rt.operationQr,sizeof(rt.operationQr),qr);
  safeCopy(rt.operationName,sizeof(rt.operationName),o->name);safeCopy(rt.po,sizeof(rt.po),o->po);safeCopy(rt.part,sizeof(rt.part),o->part);setUi(UiState::OPERATION_OK);delay(OP_REVIEW_HOLD_MS);
  OfflineSession s;memset(&s,0,sizeof(s));uint32_t seq=nextDeviceSequence();snprintf(s.localSessionId,sizeof(s.localSessionId),"LS-%s-%010lu",DEVICE_ID,(unsigned long)seq);snprintf(s.startEventId,sizeof(s.startEventId),"%s-%010lu",DEVICE_ID,(unsigned long)seq);safeCopy(s.workerQr,sizeof(s.workerQr),rt.workerQr);safeCopy(s.workerName,sizeof(s.workerName),rt.workerName);safeCopy(s.operationQr,sizeof(s.operationQr),rt.operationQr);safeCopy(s.operationName,sizeof(s.operationName),rt.operationName);s.startSequence=seq;s.startEpoch=currentEpoch();sealObject(s);
  // Two-phase durability: session intent first, event log second. Boot recovery fills any missing event.
  offlineSessions[offlineSessionCount++]=s;if(!saveOfflineSessions()){offlineSessionCount--;setError(-46,"LOI LUU SESSION");return false;}
  if(!appendOfflineEventWithIdentity(OfflineEventType::START,s.startEventId,s.startSequence,s.localSessionId,s.workerQr,s.workerName,s.operationQr,s.operationName,0,0,s.startEpoch)){setError(-42,"KHONG LUU START OFFLINE");return false;}
  offlineMode=true;
  drawSimple("ĐÃ LƯU TẠM",rt.operationName,rt.workerName,"QUÉT THẺ TIẾP",C_WARN);delay(1800);resetForNextWorker();return true;
}

bool offlineFinishSession(){
  int si=findOfflineSessionByLocalId(rt.activeGroupId);if(si<0)si=findOfflineSessionFor(rt.workerQr,rt.operationQr);
  if(si<0){setError(-47,"KHONG CO SESSION OFFLINE");return false;}OfflineSession &s=offlineSessions[si];
  safeCopy(rt.operationQr,sizeof(rt.operationQr),s.operationQr);safeCopy(rt.operationName,sizeof(rt.operationName),s.operationName);
  // Phase 1: persist finish intent inside session record.
  if(!s.finishPending){s.finishPending=1;s.finishSequence=nextDeviceSequence();snprintf(s.finishEventId,sizeof(s.finishEventId),"%s-%010lu",DEVICE_ID,(unsigned long)s.finishSequence);s.finishGoodQty=demoGoodQty;s.finishDefectQty=demoDefectQty;s.finishEpoch=currentEpoch();snprintf(s.workerName,sizeof(s.workerName),"RW:%d",demoReworkQty);sealObject(s);if(!saveOfflineSessions()){setError(-48,"LOI LUU FINISH");return false;}}
  // Phase 2: append immutable event. Reboot recovery repeats safely using the same event_id.
  if(!appendOfflineEventWithIdentity(OfflineEventType::FINISH,s.finishEventId,s.finishSequence,s.localSessionId,s.workerQr,s.workerName,s.operationQr,s.operationName,s.finishGoodQty,s.finishDefectQty,s.finishEpoch,demoReworkQty)){setError(-42,"KHONG LUU FINISH EVENT");return false;}
  // Phase 3: only after event is durable, remove open local session.
  removeOfflineSessionAt(si);if(!saveOfflineSessions()){setError(-48,"LOI CAP NHAT SESSION");return false;}
  drawSimple("ĐÃ LƯU TẠM",rt.workerName,"SẢN LƯỢNG ĐÃ LƯU","SẼ TỰ ĐỘNG GỬI",C_WARN);delay(1600);resetForNextWorker();return true;
}

void recoverOfflineSessionIntents(){
  if(!fsReady)return; bool changed=false;
  for(uint16_t i=0;i<offlineSessionCount;i++){
    OfflineSession &s=offlineSessions[i];
    if(s.startEventId[0] && !eventExistsInLog(s.startEventId) && !eventAnswered(s.startEventId)) appendOfflineEventWithIdentity(OfflineEventType::START,s.startEventId,s.startSequence,s.localSessionId,s.workerQr,s.workerName,s.operationQr,s.operationName,0,0,s.startEpoch);
    if(s.finishPending && s.finishEventId[0]){
      if(!eventExistsInLog(s.finishEventId) && !eventAnswered(s.finishEventId)) appendOfflineEventWithIdentity(OfflineEventType::FINISH,s.finishEventId,s.finishSequence,s.localSessionId,s.workerQr,s.workerName,s.operationQr,s.operationName,s.finishGoodQty,s.finishDefectQty,s.finishEpoch,strncmp(s.workerName,"RW:",3)==0?atoi(s.workerName+3):0);
      for(uint16_t j=i+1;j<offlineSessionCount;j++)offlineSessions[j-1]=offlineSessions[j];offlineSessionCount--;i--;changed=true;
    }
  }
  if(changed)saveOfflineSessions();
}

constexpr size_t EVENT_LOG_COMPACT_BYTES = 48U * 1024U;
bool validateEventLogFile(const char* path){
  if(!LittleFS.exists(path))return false;
  File f=LittleFS.open(path,"r");if(!f)return false;
  if(f.size()%sizeof(OfflineLogRecord)!=0){f.close();return false;}
  OfflineLogRecord r;bool valid=true;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r))if(!validObject(r)||!knownOfflineLogRecordType(r.recordType)){valid=false;break;}
  f.close();return valid;
}
bool recoverEventLogCompaction(){
  if(!fsReady)return false;
  if(LittleFS.exists(EVENT_LOG_FILE)){
    if(!validateEventLogFile(EVENT_LOG_FILE)){
      if(!LittleFS.exists(EVENT_LOG_BAK_FILE)||!validateEventLogFile(EVENT_LOG_BAK_FILE)||LittleFS.exists(EVENT_LOG_BAD_FILE))return false;
      if(!LittleFS.rename(EVENT_LOG_FILE,EVENT_LOG_BAD_FILE))return false;
      if(!LittleFS.rename(EVENT_LOG_BAK_FILE,EVENT_LOG_FILE))return false;
      if(LittleFS.exists(EVENT_LOG_TMP_FILE))LittleFS.remove(EVENT_LOG_TMP_FILE);
      Serial.println("[OFFLINE] invalid primary preserved; restored verified journal backup");
      return true;
    }
    if(LittleFS.exists(EVENT_LOG_TMP_FILE))LittleFS.remove(EVENT_LOG_TMP_FILE);
    if(LittleFS.exists(EVENT_LOG_BAK_FILE))LittleFS.remove(EVENT_LOG_BAK_FILE);
    return true;
  }
  if(LittleFS.exists(EVENT_LOG_BAK_FILE)){
    if(!validateEventLogFile(EVENT_LOG_BAK_FILE))return false;
    if(!LittleFS.rename(EVENT_LOG_BAK_FILE,EVENT_LOG_FILE))return false;
    if(LittleFS.exists(EVENT_LOG_TMP_FILE))LittleFS.remove(EVENT_LOG_TMP_FILE);
    Serial.println("[OFFLINE] compact interrupted; restored original journal backup");
    return true;
  }
  // A temp file without either source file is not promoted automatically.
  // Keep it for diagnosis and fail closed instead of guessing its completeness.
  if(LittleFS.exists(EVENT_LOG_TMP_FILE))return false;
  return true;
}

bool compactEventLogIfNeeded(){
  if(!fsReady||!offlineBuffersReady||!LittleFS.exists(EVENT_LOG_FILE))return false;
  File in=LittleFS.open(EVENT_LOG_FILE,"r");if(!in)return false;
  const size_t size=in.size();
  if(size%sizeof(OfflineLogRecord)!=0){offlineJournalHealthy=false;in.close();Serial.println("[OFFLINE] journal size invalid; preserved without compaction");return false;}
  const uint32_t terminalCount=countTerminalOfflineRecords();
  if(terminalCount==0){in.close();return false;}
  if(size<EVENT_LOG_COMPACT_BYTES&&!mfoj::shouldCompactAckJournal(terminalCount,offlineAckCapacity)){in.close();return false;}

  uint16_t ackCount=0;bool overflow=false;OfflineLogRecord r;
  while(in.read((uint8_t*)&r,sizeof(r))==sizeof(r)){
    if(!validObject(r)||!knownOfflineLogRecordType(r.recordType)){offlineJournalHealthy=false;in.close();Serial.println("[OFFLINE] invalid record; preserved without compaction");return false;}
    if(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT){
      bool duplicate=false;for(uint16_t i=0;i<ackCount;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){duplicate=true;break;}
      if(!duplicate){if(ackCount<offlineAckCapacity)safeCopy(offlineAckScratch[ackCount++],64,r.eventId);else overflow=true;}
    }
  }
  if(!in.seek(0)){in.close();return false;}
  if(LittleFS.exists(EVENT_LOG_TMP_FILE))LittleFS.remove(EVENT_LOG_TMP_FILE);
  File out=LittleFS.open(EVENT_LOG_TMP_FILE,"w");if(!out){in.close();return false;}
  size_t kept=0;
  while(in.read((uint8_t*)&r,sizeof(r))==sizeof(r)){
    if(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT){
      if(sessionReferencesOfflineEvent(r.eventId)){
        if(out.write((uint8_t*)&r,sizeof(r))!=sizeof(r)){in.close();out.close();LittleFS.remove(EVENT_LOG_TMP_FILE);return false;}
        kept++;
      }
      continue;
    }
    if(r.recordType!=(uint8_t)LogRecordType::EVENT)continue;
    bool answered=false;
    if(!overflow){for(uint16_t i=0;i<ackCount;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){answered=true;break;}}
    else answered=eventHasTerminalRecord(r.eventId);
    if(!answered){if(out.write((uint8_t*)&r,sizeof(r))!=sizeof(r)){in.close();out.close();LittleFS.remove(EVENT_LOG_TMP_FILE);return false;}kept++;}
  }
  in.close();out.flush();out.close();

  File verify=LittleFS.open(EVENT_LOG_TMP_FILE,"r");if(!verify)return false;
  size_t verified=0;while(verify.read((uint8_t*)&r,sizeof(r))==sizeof(r)){
    const bool event=r.recordType==(uint8_t)LogRecordType::EVENT;
    const bool retainedTerminal=(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT)&&sessionReferencesOfflineEvent(r.eventId);
    if(!validObject(r)||(!event&&!retainedTerminal)){verify.close();return false;}
    verified++;
  }
  const bool valid=verify.size()==verified*sizeof(OfflineLogRecord)&&verified==kept;verify.close();if(!valid)return false;

  if(LittleFS.exists(EVENT_LOG_BAK_FILE))LittleFS.remove(EVENT_LOG_BAK_FILE);
  if(!LittleFS.rename(EVENT_LOG_FILE,EVENT_LOG_BAK_FILE))return false;
  if(!LittleFS.rename(EVENT_LOG_TMP_FILE,EVENT_LOG_FILE)){
    LittleFS.rename(EVENT_LOG_BAK_FILE,EVENT_LOG_FILE);
    return false;
  }
  // New primary is already verified. If power fails before this cleanup, boot
  // trusts the primary and removes the redundant backup.
  LittleFS.remove(EVENT_LOG_BAK_FILE);
  pendingOfflineCountCacheValid=false;
  Serial.printf("[OFFLINE] journal compacted records=%u terminal=%lu bytes=%u->%u\n",
                (unsigned)kept,(unsigned long)terminalCount,(unsigned)size,
                (unsigned)(kept*sizeof(OfflineLogRecord)));
  return true;
}

bool readOldestPendingEvent(OfflineLogRecord &out){
  if (!fsReady || !offlineBuffersReady) return false;
  uint16_t ackCount=0;File f=LittleFS.open(EVENT_LOG_FILE,"r");if(!f)return false;OfflineLogRecord r;
  while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r))if(validObject(r)&&(r.recordType==(uint8_t)LogRecordType::ACK||r.recordType==(uint8_t)LogRecordType::REJECT)&&ackCount<offlineAckCapacity)safeCopy(offlineAckScratch[ackCount++],64,r.eventId);
  f.seek(0);while(f.read((uint8_t*)&r,sizeof(r))==sizeof(r)){if(!validObject(r)||r.recordType!=(uint8_t)LogRecordType::EVENT)continue;bool ack=false;for(uint16_t i=0;i<ackCount;i++)if(!strcmp(offlineAckScratch[i],r.eventId)){ack=true;break;}if(!ack){out=r;f.close();return true;}}
  f.close();return false;
}

// Catalog download blocks loop() (15 s connect + 35 s read): keep it rare.
constexpr uint32_t CATALOG_EMPTY_RETRY_MS = 15UL * 60UL * 1000UL;
constexpr uint32_t CATALOG_FAIL_RETRY_MS = 5UL * 60UL * 1000UL;

// A background sync problem is logged, not shown: it used to switch the
// operator's screen to ERROR in the middle of other work. Only a REJECTED
// event (the operator must know) still goes to the screen.
static void backgroundError(int status,const char* message){
  const bool previous=suppressNetworkUiErrors;suppressNetworkUiErrors=true;setError(status,message);suppressNetworkUiErrors=previous;
}

bool syncOneOfflineEvent(){
  if(dataOriginQuarantined||safeDegradedMode||!rt.bound||WiFi.status()!=WL_CONNECTED||scannerFrameLength||ScannerSerial.available()>0||
     (lastUserActionAt&&millis()-lastUserActionAt<1500UL)||!backgroundMemoryAllowed())return false;
  OfflineLogRecord e;if(!readOldestPendingEvent(e))return true;
  ++offlineSyncAttempts;
  DynamicJsonDocument req(2304),resp(2048);req["device_id"]=DEVICE_ID;req["kiosk_id"]=DEVICE_ID;req["station_code"]=STATION_CODE;req["app_version"]=APP_VERSION;
  JsonArray events=req.createNestedArray("events");JsonObject x=events.createNestedObject();x["client_event_id"]=e.eventId;x["event_id"]=e.eventId;x["event_type"]=e.eventType==(uint8_t)OfflineEventType::START?"START":"FINISH";x["local_session_id"]=e.localSessionId;x["session_trace_id"]=e.localSessionId;x["worker_qr"]=e.workerQr;x["operation_qr"]=e.operationQr;x["good_qty"]=e.goodQty;x["defect_qty"]=e.defectQty;x["repairable_qty"]=(e.eventType==(uint8_t)OfflineEventType::FINISH&&strncmp(e.workerName,"RW:",3)==0)?atoi(e.workerName+3):0;x["scrap_qty"]=e.defectQty-(int)x["repairable_qty"];x["local_sequence"]=e.sequence;x["device_sequence"]=e.sequence;x["boot_id"]=String(e.bootId,HEX);x["device_uptime_ms"]=0;x["event_time_epoch"]=e.eventEpoch;x["time_quality"]=e.eventEpoch?"synced":"unknown";x["offline_snapshot_revision"]=offlineSnapshotRevision;x["offline"]=true;x["sync_status"]="pending";
  suppressNetworkUiErrors=true;
  const UBaseType_t stackWaterBeforeBytes = uxTaskGetStackHighWaterMark(nullptr);
  const bool posted=httpPostJson(OFFLINE_SYNC_PATH,req,resp,true,true);
  const UBaseType_t stackWaterAfterBytes = uxTaskGetStackHighWaterMark(nullptr);
  Serial.printf("[STACK] offline_sync min_free_before=%u min_free_after=%u bytes\n",
                static_cast<unsigned>(stackWaterBeforeBytes),
                static_cast<unsigned>(stackWaterAfterBytes));
  suppressNetworkUiErrors=false;
  lastOfflineSyncHttpStatus=rt.lastHttpStatus;
  if(!posted){safeCopy(lastOfflineSyncResult,sizeof(lastOfflineSyncResult),"HTTP_OR_TRANSPORT_FAIL");return false;}
  JsonArray results=resp["results"].as<JsonArray>();if(results.isNull()||!results.size()){safeCopy(lastOfflineSyncResult,sizeof(lastOfflineSyncResult),"ACK_MISSING");backgroundError(-49,"SYNC KHONG CO ACK");return false;}
  const char* status=results[0]["status"]|"";const char* ackId=results[0]["event_id"]|"";
  if(strcmp(ackId,e.eventId)!=0){safeCopy(lastOfflineSyncResult,sizeof(lastOfflineSyncResult),"ACK_ID_MISMATCH");backgroundError(-50,"ACK SAI EVENT");return false;}
  if(!strcmp(status,"rejected")){
    // BUG (found 2026-08-22, round 3): the server correctly rejects a
    // business-invalid offline START/FINISH (e.g. Operation's PO already
    // COMPLETED/CANCELLED or never Started) with status=="rejected", but
    // this branch only logged it to the Serial/USB console and returned
    // true -- "sync successful" to every caller. Nothing ever reached the
    // kiosk screen, Kiosk Events, or notifications, and since START/FINISH
    // are local-first (the operator already saw "DA LUU TAM" and moved on
    // to the next worker before this background sync runs), the rejection
    // was invisible everywhere: no work_session was ever created, so the
    // production simply never reached the dashboard with no trace of why.
    const char* reasonCode=results[0]["reason_code"]|"BUSINESS_REJECT";
    const char* reasonDetail=results[0]["reason"]|"";
    const bool isStart=e.eventType==(uint8_t)OfflineEventType::START;
    Serial.printf("[SYNC] rejected event=%s reason=%s detail=%s\n",e.eventId,reasonCode,reasonDetail);
    char notifyMsg[224];
    snprintf(notifyMsg,sizeof(notifyMsg),"%s bi tu choi (%s): NV=%s OP=%s. Ly do: %s",
             isStart?"BAT DAU":"KET THUC",reasonCode,e.workerQr,e.operationQr,
             reasonDetail[0]?reasonDetail:reasonCode);
    // Server-side visibility for admin/supervisor (Kiosk Events + notifications --
    // severity=ERROR makes analytics.py's KioskEventRepository.ingest() also
    // create an admin notification row, unlike the RECONCILE_REPLAY-only
    // Session Exceptions path which never covers an ordinary offline reject).
    sendKioskEvent("OFFLINE_SYNC_REJECTED","ERROR",notifyMsg,"Kiem tra OP/PO va bao quan doc",0);
    if(!appendReject(e.eventId,reasonCode)){backgroundError(-52,"KHONG LUU DUOC REJECT");return false;}
    lastOfflineSyncEpoch=currentEpoch();lastOfflineAckAtEpoch=lastOfflineSyncEpoch;safeCopy(lastOfflineSyncResult,sizeof(lastOfflineSyncResult),"REJECTED");
    // On-device visibility for whoever is at the kiosk right now. Short,
    // no-diacritic text -- same convention as every other setError() call
    // in this file -- rather than the raw (possibly long, diacritic) server
    // reason, which is already sent in full via sendKioskEvent above.
    setError(0,isStart?"BI TU CHOI - PO CHUA/DA XONG":"BI TU CHOI - BAO QUAN DOC");
    return true;
  }
  if(strcmp(status,"accepted")&&strcmp(status,"duplicate")){safeCopy(lastOfflineSyncResult,sizeof(lastOfflineSyncResult),"UNKNOWN_ACK_STATUS");backgroundError(-51,"SERVER TAM THOI TU CHOI");return false;}
  if(!appendAck(e.eventId)){safeCopy(lastOfflineSyncResult,sizeof(lastOfflineSyncResult),"ACK_NOT_DURABLE");backgroundError(-52,"KHONG LUU DUOC ACK");return false;}
  lastOfflineSyncEpoch=currentEpoch();lastOfflineAckAtEpoch=lastOfflineSyncEpoch;safeCopy(lastOfflineSyncResult,sizeof(lastOfflineSyncResult),status);Serial.printf("[OFFLINE SYNC] %s -> %s, pending=%u\n",e.eventId,status,countPendingOfflineEvents());return true;
}

bool convertPendingTransactionToOfflineQueue(){
  if(!hasPendingTransaction()||!fsReady||!offlineBuffersReady)return false;
  const PendingType type=static_cast<PendingType>(pendingTx.type);
  const uint32_t seq=nextDeviceSequence(),epoch=currentEpoch();
  if(type==PendingType::START){
    if(offlineSessionCount>=offlineSessionCapacity)return false;
    OfflineSession s;memset(&s,0,sizeof(s));safeCopy(s.localSessionId,sizeof(s.localSessionId),pendingTx.token);
    safeCopy(s.startEventId,sizeof(s.startEventId),pendingTx.token);safeCopy(s.workerQr,sizeof(s.workerQr),pendingTx.workerQr);
    safeCopy(s.workerName,sizeof(s.workerName),pendingTx.workerName);safeCopy(s.operationQr,sizeof(s.operationQr),pendingTx.operationQr);
    safeCopy(s.operationName,sizeof(s.operationName),pendingTx.operationName);s.startSequence=seq;s.startEpoch=epoch;sealObject(s);
    offlineSessions[offlineSessionCount++]=s;
    if(!saveOfflineSessions()){offlineSessionCount--;return false;}
    if(!appendOfflineEventWithIdentity(OfflineEventType::START,pendingTx.token,seq,pendingTx.token,pendingTx.workerQr,pendingTx.workerName,pendingTx.operationQr,pendingTx.operationName,0,0,epoch))return false;
  }else if(type==PendingType::FINISH){
    char localId[56];snprintf(localId,sizeof(localId),"SERVER:%ld",(long)pendingTx.sessionId);
    const int rework=pendingTx.reserved==1?(int)pendingTx.createdUptime:0;
    if(!appendOfflineEventWithIdentity(OfflineEventType::FINISH,pendingTx.token,seq,localId,pendingTx.workerQr,pendingTx.workerName,pendingTx.operationQr,pendingTx.operationName,pendingTx.goodQty,pendingTx.defectQty,epoch,rework))return false;
  }else return false;
  Serial.printf("[OFFLINE] durable handoff token=%s pending=%u\n",pendingTx.token,countPendingOfflineEvents());
  clearPendingTransaction();offlineMode=true;
  drawSimple("ĐÃ LƯU TẠM","SẼ TỰ ĐỘNG","ĐỒNG BỘ","",C_WARN);delay(1400);resetForNextWorker();
  return true;
}

// ============================================================
// Utility
// ============================================================
void safeCopy(char* dst, size_t size, const char* src) {
  if (!dst || size == 0) return;
  strlcpy(dst, src ? src : "", size);
}

void clearRuntimeSelection() {
  rt.hasWorker = false;
  rt.hasOperation = false;
  rt.workerId = 0;
  rt.workerQr[0] = '\0';
  rt.workerCode[0] = '\0';
  rt.workerName[0] = '\0';
  rt.operationId = 0;
  rt.operationQr[0] = '\0';
  rt.operationCode[0] = '\0';
  rt.operationName[0] = '\0';
  rt.po[0] = '\0';
  rt.part[0] = '\0';
  rt.activeSessionId = 0;
  rt.activeGroupId[0] = '\0';
  rt.activeStartTime[0] = '\0';
  rt.batchToken[0] = '\0';
  rt.finishToken[0] = '\0';
}

void makeToken(const char* prefix, char* out, size_t outSize) {
  const uint64_t chip = ESP.getEfuseMac();
  snprintf(out, outSize, "%s-%s-%08lX-%lu",
           prefix,
           DEVICE_ID,
           static_cast<unsigned long>(chip & 0xFFFFFFFFULL),
           static_cast<unsigned long>(millis()));
}

const char* stateName(UiState s) {
  switch (s) {
    case UiState::BOOT: return "BOOT";
    case UiState::WIFI: return "WIFI";
    case UiState::BINDING: return "BINDING";
    case UiState::READY: return "READY";
    case UiState::SIM_SCAN_WORKER: return "SIM_SCAN_WORKER";
    case UiState::LOOKUP_WORKER: return "LOOKUP_WORKER";
    case UiState::WORKER_OK: return "WORKER_OK";
    case UiState::SIM_SCAN_OPERATION: return "SIM_SCAN_OPERATION";
    case UiState::LOOKUP_OPERATION: return "LOOKUP_OPERATION";
    case UiState::OPERATION_OK: return "OPERATION_OK";
    case UiState::STARTING: return "STARTING";
    case UiState::START_SUCCESS: return "START_SUCCESS";
    case UiState::ACTIVE_SESSION: return "ACTIVE_SESSION";
    case UiState::INPUT_GOOD: return "INPUT_GOOD";
    case UiState::INPUT_DEFECT: return "INPUT_DEFECT";
    case UiState::ASK_REWORK: return "ASK_REWORK";
    case UiState::INPUT_REWORK: return "INPUT_REWORK";
    case UiState::CONFIRM_QTY: return "CONFIRM_QTY";
    case UiState::FINISHING: return "FINISHING";
    case UiState::FINISH_RETRY: return "FINISH_RETRY";
    case UiState::FINISH_SUCCESS: return "FINISH_SUCCESS";
    case UiState::ERROR_STATE: return "ERROR";
    case UiState::OFFLINE: return "OFFLINE";
    case UiState::SYNC_PENDING: return "SYNC_PENDING";
    case UiState::TOUCH_TEST: return "TOUCH_TEST";
  }
  return "UNKNOWN";
}

// ============================================================
// Chuyen UTF-8 tieng Viet sang ASCII truoc khi hien thi LCD.
// Font mac dinh cua Adafruit_GFX khong ho tro Unicode.
// Du lieu gui API van giu nguyen, chi chuoi hien thi moi bo dau.
// ============================================================
String toVietnameseAscii(const char* input) {
  String s = input ? String(input) : String("");

  const char* groups[][2] = {
    {"àáạảãâầấậẩẫăằắặẳẵ", "a"}, {"ÀÁẠẢÃÂẦẤẬẨẪĂẰẮẶẲẴ", "A"},
    {"èéẹẻẽêềếệểễ", "e"},       {"ÈÉẸẺẼÊỀẾỆỂỄ", "E"},
    {"ìíịỉĩ", "i"},             {"ÌÍỊỈĨ", "I"},
    {"òóọỏõôồốộổỗơờớợởỡ", "o"}, {"ÒÓỌỎÕÔỒỐỘỔỖƠỜỚỢỞỠ", "O"},
    {"ùúụủũưừứựửữ", "u"},       {"ÙÚỤỦŨƯỪỨỰỬỮ", "U"},
    {"ỳýỵỷỹ", "y"},             {"ỲÝỴỶỸ", "Y"},
    {"đ", "d"},                 {"Đ", "D"}
  };

  for (auto &group : groups) {
    String chars = group[0];
    const char repl = group[1][0];
    for (unsigned int i = 0; i < chars.length();) {
      uint8_t lead = static_cast<uint8_t>(chars[i]);
      int n = (lead < 0x80) ? 1 : ((lead & 0xE0) == 0xC0 ? 2 : ((lead & 0xF0) == 0xE0 ? 3 : 4));
      String ch = chars.substring(i, i + n);
      s.replace(ch, String(repl));
      i += n;
    }
  }
  return s;
}

// ============================================================
// UI primitives - giao dien toi gian, chu dam gia lap
// ============================================================
static const MesflowFont* uiFont(uint8_t size) {
  if (size <= 1) return &MF_FONT_12;
  if (size == 2) return &MF_FONT_16;
  return &MF_FONT_24;
}

static uint32_t nextUtf8(const char*& cursor) {
  const uint8_t a = static_cast<uint8_t>(*cursor++);
  if (a < 0x80) return a;
  if ((a & 0xE0) == 0xC0) {
    const uint8_t b = static_cast<uint8_t>(*cursor++);
    return ((a & 0x1F) << 6) | (b & 0x3F);
  }
  if ((a & 0xF0) == 0xE0) {
    const uint8_t b = static_cast<uint8_t>(*cursor++), c = static_cast<uint8_t>(*cursor++);
    return ((a & 0x0F) << 12) | ((b & 0x3F) << 6) | (c & 0x3F);
  }
  if ((a & 0xF8) == 0xF0) {
    const uint8_t b = static_cast<uint8_t>(*cursor++), c = static_cast<uint8_t>(*cursor++), d = static_cast<uint8_t>(*cursor++);
    return ((a & 7) << 18) | ((b & 0x3F) << 12) | ((c & 0x3F) << 6) | (d & 0x3F);
  }
  return 0xFFFD;
}

static bool findUiGlyph(const MesflowFont* font, uint32_t codepoint, MesflowGlyph& glyph) {
  int lo = 0, hi = font->glyphCount - 1;
  while (lo <= hi) {
    const int mid = (lo + hi) / 2;
    MesflowGlyph candidate; memcpy_P(&candidate, font->glyphs + mid, sizeof(candidate));
    if (candidate.codepoint == codepoint) { glyph = candidate; return true; }
    if (candidate.codepoint < codepoint) lo = mid + 1; else hi = mid - 1;
  }
#if MESFLOW_UI_SCREENSHOT
  Serial.printf("[UI FONT] Missing glyph U+%04lX\n", static_cast<unsigned long>(codepoint));
#endif
  return false;
}

static int16_t measureUiText(const char* text, uint8_t size) {
  if (!text) return 0;
  if (size >= mflcd::kLegacyTftTextScaleThreshold)
    return strlen(text) * 6 * size; // quantity path is ASCII digits only
  const MesflowFont* font = uiFont(size); int16_t width = 0;
  const char* cursor = text;
  while (*cursor) {
    MesflowGlyph glyph; const uint32_t cp = nextUtf8(cursor);
    width += findUiGlyph(font, cp, glyph) ? glyph.advance : font->ascent / 2;
  }
  return width;
}

static void drawUiGlyph(int16_t x, int16_t baseline, const MesflowFont* font,
                        const MesflowGlyph& glyph, uint16_t color) {
  uint32_t bit = 0;
  for (uint8_t yy = 0; yy < glyph.height; ++yy) {
    for (uint8_t xx = 0; xx < glyph.width; ++xx, ++bit) {
      const uint8_t value = pgm_read_byte(font->bitmap + glyph.bitmapOffset + bit / 8);
      if (value & (0x80 >> (bit & 7))) tft.drawPixel(x + glyph.xOffset + xx, baseline + glyph.yOffset + yy, color);
    }
  }
}

void printText(int16_t x, int16_t y, const char* text, uint8_t size = 1,
               uint16_t color = C_TEXT, bool bold = false) {
  (void)bold; // subset assets use Arial Bold consistently
  if (!text) return;
  if (size >= mflcd::kLegacyTftTextScaleThreshold) {
    tft.setTextWrap(false); tft.setTextSize(size); tft.setTextColor(color); tft.setCursor(x, y); tft.print(text);
    return;
  }
  const MesflowFont* font = uiFont(size); const int16_t baseline = y + font->ascent;
  const char* cursor = text;
  while (*cursor) {
    MesflowGlyph glyph; const uint32_t cp = nextUtf8(cursor);
    if (findUiGlyph(font, cp, glyph)) { drawUiGlyph(x, baseline, font, glyph, color); x += glyph.advance; }
    else x += font->ascent / 2;
  }
}

void printCentered(const char* text, int16_t centerX, int16_t y, uint8_t size,
                   uint16_t color, bool bold = false) {
  const int16_t width = measureUiText(text, size);
  printText(centerX - width / 2, y, text, size, color, bold);
}

void drawLine(int16_t y) {
  // Neutral separator; avoids turning the whole screen into a color block.
  tft.drawFastHLine(12, y, SW - 24, C_PANEL_2);
}

void printCenteredFit(const char* text, int16_t y, uint8_t preferredSize,
                      uint16_t color = C_TEXT, bool bold = true) {
  uint8_t size = preferredSize;
  while (size > 1 && measureUiText(text, size) > SW - 20) --size;
  printCentered(text, SW / 2, y, size, color, bold);
}

enum class TextAlign : uint8_t { LEFT, CENTER };

void drawTextBox(const char* text, int16_t x, int16_t y, int16_t width, int16_t height,
                 uint8_t maxSize, uint8_t minSize, uint8_t maxLines,
                 TextAlign align = TextAlign::CENTER, uint16_t color = C_TEXT,
                 bool bold = false) {
  if (!text || !text[0] || width <= 0 || height <= 0 || maxLines == 0) return;
  String source(text); source.replace("\n", " "); source.trim();
  for (int size = maxSize; size >= minSize; --size) {
    const int16_t lineH = size >= mflcd::kLegacyTftTextScaleThreshold
                              ? 8 * size + 3
                              : uiFont(size)->lineHeight;
    const uint8_t allowed = min<uint8_t>(min<uint8_t>(maxLines, 4), height / lineH);
    if (allowed == 0) continue;
    String lines[4]; uint8_t count = 0; int pos = 0;
    while (pos < (int)source.length() && count < allowed) {
      while (pos < (int)source.length() && source[pos] == ' ') ++pos;
      int end = source.indexOf(' ', pos); if (end < 0) end = source.length();
      String word = source.substring(pos, end);
      String candidate = lines[count];
      if (candidate.length()) candidate += ' ';
      candidate += word;
      if (measureUiText(candidate.c_str(), size) <= width) {
        lines[count] = candidate; pos = end;
        if (pos >= (int)source.length()) ++count;
      } else if (lines[count].length()) {
        ++count;
      } else {
        // One unbroken token (PO/hostname) is shortened only at UTF-8 codepoint boundaries.
        const char* begin = word.c_str(); const char* cursor = begin; String fitted;
        while (*cursor) {
          const char* next = cursor; nextUtf8(next);
          String trial = fitted + word.substring(cursor - begin, next - begin);
          if (measureUiText((trial + "...").c_str(), size) > width) break;
          fitted = trial; cursor = next;
        }
        lines[count++] = fitted + "..."; pos = end;
      }
    }
    const bool truncated = pos < (int)source.length();
    if (truncated && count) {
      String base = lines[count - 1];
      while (base.length() && measureUiText((base + "...").c_str(), size) > width) {
        int cut = base.length() - 1;
        while (cut > 0 && (static_cast<uint8_t>(base[cut]) & 0xC0) == 0x80) --cut;
        base.remove(cut); base.trim();
      }
      lines[count - 1] = base + "...";
    }
    if (!truncated || size == minSize) {
      int16_t yy = y + max<int16_t>(0, (height - count * lineH) / 2);
      for (uint8_t i = 0; i < count; ++i) {
        int16_t xx = x;
        if (align == TextAlign::CENTER) xx += max<int16_t>(0, (width - measureUiText(lines[i].c_str(), size)) / 2);
        printText(xx, yy, lines[i].c_str(), size, color, bold); yy += lineH;
      }
      return;
    }
  }
}

void drawCenteredTextFit(const char* text, int16_t x, int16_t y, int16_t width, int16_t height,
                         uint8_t maxSize, uint8_t minSize, uint8_t maxLines,
                         uint16_t color = C_TEXT, bool bold = false) {
  drawTextBox(text, x, y, width, height, maxSize, minSize, maxLines, TextAlign::CENTER, color, bold);
}

void drawPageTitle(const char* title, uint16_t color = C_TEXT) {
  const mflcd::Rect& region = HEADER_LAYOUT.pageTitle;
  drawCenteredTextFit(title, region.x, region.y, region.width, region.height,
                      FONT_TITLE, FONT_TITLE - 1, 2, color, true);
}

void drawSectionLabel(const char* label) {
  const mflcd::Rect& region = HEADER_LAYOUT.sectionLabel;
  drawTextBox(label, region.x, region.y, region.width, region.height,
              FONT_HEADER, FONT_HEADER, 1, TextAlign::LEFT, C_MUTED, true);
}

void drawOptionRow(const char* number, const char* label, int16_t y, int16_t h = 28) {
  constexpr int16_t NUMBER_X = 24;
  constexpr int16_t NUMBER_W = 24;
  constexpr int16_t TEXT_X = 58;
  constexpr int16_t TEXT_W = SW - TEXT_X - SCREEN_RIGHT_MARGIN;
  drawCenteredTextFit(number, NUMBER_X, y, NUMBER_W, h,
                      FONT_OPTION, FONT_OPTION, 1, C_INFO, true);
  drawTextBox(label, TEXT_X, y, TEXT_W, h,
              FONT_OPTION, FONT_OPTION, 1, TextAlign::LEFT, C_TEXT, true);
}

void drawKeyValueRow(const char* label, int value, int16_t y) {
  constexpr int16_t LABEL_X = 20;
  constexpr int16_t LABEL_W = 118;
  constexpr int16_t VALUE_X = 146;
  constexpr int16_t VALUE_W = 76;
  char valueText[16]; snprintf(valueText, sizeof(valueText), "%d", value);
  drawTextBox(label, LABEL_X, y, LABEL_W, 26,
              FONT_SECTION, FONT_SECTION, 1, TextAlign::LEFT, C_TEXT);
  drawCenteredTextFit(valueText, VALUE_X, y, VALUE_W, 26,
                      FONT_SECTION, FONT_SECTION, 1, C_TEXT, true);
}

void drawFooterTwoActions(const char* left, const char* right) {
  tft.fillRect(0, FOOTER_Y, SW, FOOTER_H, C_BG);
  tft.drawFastHLine(UI_MARGIN, FOOTER_Y, SW - UI_MARGIN * 2, C_PANEL_2);
  drawCenteredTextFit(left, 0, FOOTER_Y + 10, SW / 2, 28,
                      FONT_FOOTER, FONT_FOOTER, 1, C_TEXT, true);
  drawCenteredTextFit(right, SW / 2, FOOTER_Y + 10, SW / 2, 28,
                      FONT_FOOTER, FONT_FOOTER, 1, C_TEXT, true);
}

void drawFooterBackOnly(const char* label) {
  drawFooterTwoActions(label, "");
}

void drawFooter(const char* left, const char* right = "") {
  if (right && right[0]) drawFooterTwoActions(left, right);
  else drawFooterBackOnly(left);
}

void syncClockFromServer(uint32_t serverEpoch) {
  if (serverEpoch < static_cast<uint32_t>(MIN_VALID_EPOCH)) return;

  timeval tv;
  tv.tv_sec = static_cast<time_t>(serverEpoch);
  tv.tv_usec = 0;
  settimeofday(&tv, nullptr);
  lastClockMinuteKey = -1;
  Serial.printf("[clock] Dong bo server_epoch=%lu\n",
                static_cast<unsigned long>(serverEpoch));
}

void drawTopClock(bool force) {
  if (!force && millis() - lastClockCheckAt < 1000UL) return;
  lastClockCheckAt = millis();

  time_t now = time(nullptr);
  bool valid = now >= MIN_VALID_EPOCH;
  struct tm localTime = {};
  int minuteKey = -1;
  char text[6] = "--:--";

  if (valid) {
    localtime_r(&now, &localTime);
    minuteKey = localTime.tm_yday * 1440 + localTime.tm_hour * 60 + localTime.tm_min;
    snprintf(text, sizeof(text), "%02d:%02d", localTime.tm_hour, localTime.tm_min);
  }

  if (!force && minuteKey == lastClockMinuteKey) return;
  lastClockMinuteKey = minuteKey;

  const mflcd::Rect& box = HEADER_LAYOUT.clock.bounds;
  tft.fillRect(box.x, box.y, box.width, box.height, C_BG);
  drawTextBox(text, box.x, box.y, box.width, box.height,
              HEADER_LAYOUT.clock.maxScale, HEADER_LAYOUT.clock.minScale, 1,
              TextAlign::CENTER, valid ? C_INFO : C_MUTED, true);
}

void serviceNetworkIndicator(bool force) {
  if (uiState == UiState::TOUCH_TEST) return;
  const bool wifi = WiFi.status() == WL_CONNECTED;
  int8_t bars = 0;
  if (wifi) {
    const int rssi = WiFi.RSSI();
    bars = rssi >= -60 ? 3 : (rssi >= -75 ? 2 : 1);
  }
  const uint8_t link = static_cast<uint8_t>(serverLinkState);
  if (!force && bars == lastWifiBars && link == lastDrawnServerState) return;
  lastWifiBars = bars;
  lastDrawnServerState = link;
  const uint16_t color = !wifi ? C_ERR :
      (serverLinkState == ServerLinkState::AVAILABLE ? C_OK : C_WARN);
  const mflcd::Rect& indicator = HEADER_LAYOUT.networkIndicator;
  tft.fillRect(indicator.x, indicator.y, indicator.width, indicator.height, C_BG);
  for (int i = 0; i < 3; ++i) {
    const int16_t h = 4 + i * 4;
    const int16_t x = NET_LED_X - 8 + i * 7;
    const int16_t y = NET_LED_Y + 7 - h;
    if (i < bars) tft.fillRoundRect(x, y, 5, h, 1, color);
    else tft.drawRoundRect(x, y, 5, h, 1, C_PANEL_2);
  }
  if (!wifi) tft.drawLine(NET_LED_X - 9, NET_LED_Y - 8,
                          NET_LED_X + 10, NET_LED_Y + 8, C_ERR);
}

void drawIndustrialHeader(uint16_t statusColor);
void drawPanel(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t border);

void drawSimple(const char* title, const char* line1 = "", const char* line2 = "",
                uint16_t color = C_HEADER) {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(color == C_ERR ? C_ERR : (color == C_WARN ? C_WARN : C_OK));
  drawPageTitle(title, color);
  if (line1 && line1[0]) drawCenteredTextFit(line1, SCREEN_LEFT_MARGIN, 132, 216, 48, FONT_SECTION, FONT_SECTION - 1, 2, C_TEXT, true);
  if (line2 && line2[0]) drawCenteredTextFit(line2, SCREEN_LEFT_MARGIN, 188, 216, 40, FONT_SECTION, FONT_SECTION - 1, 2, C_MUTED);
}

// Five-argument overload used by offline and synchronization screens.
void drawSimple(const char* title, const char* line1, const char* line2,
                const char* footer, uint16_t accent) {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(accent == C_ERR ? C_ERR : (accent == C_WARN ? C_WARN : C_OK));
  drawPageTitle(title, accent);
  if (line1 && line1[0]) drawCenteredTextFit(line1, SCREEN_LEFT_MARGIN, 128, 216, 42, FONT_SECTION, FONT_SECTION - 1, 2, C_TEXT, true);
  if (line2 && line2[0]) drawCenteredTextFit(line2, SCREEN_LEFT_MARGIN, 180, 216, 38, FONT_SECTION, FONT_SECTION - 1, 2, C_MUTED);
  if (footer && footer[0]) drawCenteredTextFit(footer, SCREEN_LEFT_MARGIN, 230, 216, 26, FONT_FOOTER, FONT_FOOTER, 1, C_INFO, true);
}


// ============================================================
// Device configuration, phone setup portal and LAN provisioning
// ============================================================
WebServer setupWeb(80);
WebServer provisionWeb(PROVISION_HTTP_PORT);
WebServer maintenanceWeb(80);
DNSServer captiveDns;
WiFiUDP discoveryUdp;
bool setupPortalActive = false;
static bool setupCancelRequested = false;
static bool setupResumePending = false;
// Wi-Fi setup entry waiting for a read-only OTA check to end (loopTask only).
static mfsetup::Deferred setupEntryDeferred;
static uint32_t setupRefusalShownAt = 0;   // visible refusal notice, 0 = none
extern bool recoveryMenuActive;
static bool setupKeyReleaseRequired = false;
static bool setupTouchReleaseRequired = false;
static bool setupTouchTracking = false;
static uint32_t setupTouchSince = 0;
static char setupCancelNonce[33] = "";
constexpr int16_t SETUP_BACK_X = 12, SETUP_BACK_Y = 264;
constexpr int16_t SETUP_BACK_W = 216, SETUP_BACK_H = 48;
bool lanProvisionActive = false;
uint32_t lastDiscoveryAt = 0;
char setupApSsid[40] = "";
char provisionToken[33] = "";

// Remote diagnostic ring buffer. This intentionally stores only compact,
// high-value events so it remains safe on a kiosk that runs for months.
constexpr uint8_t REMOTE_LOG_LINES = 80;
constexpr uint16_t REMOTE_LOG_LINE_LEN = 180;
char remoteLogLines[REMOTE_LOG_LINES][REMOTE_LOG_LINE_LEN] = {};
uint8_t remoteLogHead = 0;
uint8_t remoteLogCount = 0;

static void remoteLogf(const char* format, ...) {
  char message[REMOTE_LOG_LINE_LEN - 24];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof(message), format, args);
  va_end(args);

  char* slot = remoteLogLines[remoteLogHead];
  snprintf(slot, REMOTE_LOG_LINE_LEN, "[%10lu] %s",
           static_cast<unsigned long>(millis()), message);
  remoteLogHead = (remoteLogHead + 1) % REMOTE_LOG_LINES;
  if (remoteLogCount < REMOTE_LOG_LINES) remoteLogCount++;
}

static String remoteLogsText() {
  String out;
  out.reserve(static_cast<size_t>(remoteLogCount) * 90U + 64U);
  uint8_t first = (remoteLogHead + REMOTE_LOG_LINES - remoteLogCount) % REMOTE_LOG_LINES;
  for (uint8_t i = 0; i < remoteLogCount; ++i) {
    uint8_t index = (first + i) % REMOTE_LOG_LINES;
    out += remoteLogLines[index];
    out += '\n';
  }
  return out;
}

static void copyConfigValue(char* dst, size_t size, const String& value) {
  strlcpy(dst, value.c_str(), size);
}

static String htmlEscape(const char* value) {
  String out;
  for (const char* p = value ? value : ""; *p; ++p) {
    switch (*p) {
      case '&': out += F("&amp;"); break;
      case '<': out += F("&lt;"); break;
      case '>': out += F("&gt;"); break;
      case '"': out += F("&quot;"); break;
      case '\'': out += F("&#39;"); break;
      default: out += *p; break;
    }
  }
  return out;
}

static String chipSuffix() {
  uint64_t chip = ESP.getEfuseMac();
  char suffix[9];
  snprintf(suffix, sizeof(suffix), "%08lX", static_cast<unsigned long>(chip & 0xFFFFFFFFULL));
  return String(suffix);
}

static String buildMdnsHostname() {
  String source = String(DEVICE_ID); source.toLowerCase();
  String host = "mesflow-";
  bool lastDash = false;
  for (size_t i = 0; i < source.length() && host.length() < 55; ++i) {
    const char c = source[i];
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      host += c; lastDash = false;
    } else if (!lastDash && host.length() > 0) {
      host += '-'; lastDash = true;
    }
  }
  while (host.endsWith("-")) host.remove(host.length() - 1);
  if (host == "mesflow") host = String("mesflow-") + chipSuffix();
  return host;
}

static void refreshProvisionToken() {
  uint32_t a = esp_random();
  uint32_t b = esp_random();
  snprintf(provisionToken, sizeof(provisionToken), "%08lX%08lX",
           static_cast<unsigned long>(a), static_cast<unsigned long>(b));
}

static void randomHex(char* out, size_t bytes) {
  static const char HEX_DIGITS[] = "0123456789abcdef";
  for (size_t i = 0; i < bytes; ++i) {
    uint8_t v = static_cast<uint8_t>(esp_random() & 0xFF);
    out[i * 2] = HEX_DIGITS[v >> 4];
    out[i * 2 + 1] = HEX_DIGITS[v & 0x0F];
  }
  out[bytes * 2] = '\0';
}

bool loadOrCreateDeviceIdentity() {
  Preferences identity;
  if (!identity.begin("mf_identity", false)) {
    Serial.println("[IDENTITY] Khong mo duoc NVS namespace mf_identity (toi da 15 ky tu).");
    return false;
  }

  String uuid = identity.getString("device_uuid", "");
  String secret = identity.getString("device_secret", "");

  if (uuid.length() != 36 || secret.length() != 64) {
    char raw[33];
    randomHex(raw, 16);
    snprintf(DEVICE_UUID, sizeof(DEVICE_UUID), "%.8s-%.4s-4%.3s-a%.3s-%.12s",
             raw, raw + 8, raw + 12, raw + 16, raw + 20);
    randomHex(DEVICE_SECRET, 32);
    bool ok = identity.putString("device_uuid", DEVICE_UUID) > 0 &&
              identity.putString("device_secret", DEVICE_SECRET) > 0;
    identity.putUInt("identity_ver", 1);

    // Doc lai ngay khi namespace van dang mo de xac nhan NVS ghi thanh cong.
    String verifyUuid = identity.getString("device_uuid", "");
    String verifySecret = identity.getString("device_secret", "");
    ok = ok && verifyUuid == DEVICE_UUID && verifySecret == DEVICE_SECRET;
    identity.end();
    if (!ok) {
      DEVICE_UUID[0] = '\0'; DEVICE_SECRET[0] = '\0';
      Serial.println("[IDENTITY] Tao identity that bai.");
      return false;
    }
    Serial.printf("[IDENTITY] Da tao identity vinh vien: %s\n", DEVICE_UUID);
    return true;
  }

  copyConfigValue(DEVICE_UUID, sizeof(DEVICE_UUID), uuid);
  copyConfigValue(DEVICE_SECRET, sizeof(DEVICE_SECRET), secret);
  identity.end();
  Serial.printf("[IDENTITY] Da nap identity: %s\n", DEVICE_UUID);
  return true;
}

// OTA config v2 migration: versioned (mf_ota/cfg_ver), idempotent, and it
// never rewrites mesflow_cfg/ota_agent, so rolling back to <=5.6.2 still
// reads its own key. Firmware <=5.6.2 effectively used the shared default for
// empty/non-Agent values; that is reproduced as a LEGACY source (guarded).
static void migrateOtaConfig(String& otaAgent) {
  Preferences om; om.begin("mf_ota", false);
  const uint32_t ver = om.getUInt("cfg_ver", 0);
  uint8_t src = om.getUChar("agent_src", 0);
  if (ver < 2) {
    if (otaAgent.length() == 0 || otaAgent.indexOf("/agent") < 0) otaAgent = mfota::LEGACY_DEFAULT_AGENT;
    src = static_cast<uint8_t>(mfota::AgentSource::LEGACY);
    om.putUChar("agent_src", src); om.putUInt("cfg_ver", 2);
    Serial.println("[OTA] config migrated to v2 (agent source LEGACY)");
  } else if (src == static_cast<uint8_t>(mfota::AgentSource::LEGACY) && (otaAgent.length() == 0 || otaAgent.indexOf("/agent") < 0)) {
    otaAgent = mfota::LEGACY_DEFAULT_AGENT;
  }
  String art = om.getString("run_art", "");
  safeCopy(otaRunningArtifact, sizeof(otaRunningArtifact), art.c_str());
  om.end();
  otaAgentSource = static_cast<mfota::AgentSource>(src);
}

static void saveOtaAgentSource() {
  Preferences om; om.begin("mf_ota", false);
  om.putUChar("agent_src", static_cast<uint8_t>(otaAgentSource)); om.putUInt("cfg_ver", 2); om.end();
}

static mfidentity::DisplayNumberRecord displayNumberRecord;

static uint32_t effectiveDisplayNumber() {
  return mfidentity::displayNumberFor(displayNumberRecord, SERVER_BASE, DEVICE_UUID);
}

static void loadDisplayNumberConfig() {
  mfidentity::DisplayNumberRecord record;
  Preferences config;
  bool loaded = false;
  if (config.begin("mesflow_cfg", true)) {
    loaded = config.getBytesLength("display_num") == sizeof(record) &&
             config.getBytes("display_num", &record, sizeof(record)) == sizeof(record);
    config.end();
  }
  displayNumberRecord = loaded && mfidentity::validDisplayNumberRecord(record)
      ? record : mfidentity::DisplayNumberRecord{};
}

// putString() returns the number of characters written, i.e. 0 for an empty
// string that WAS stored (#57: empty Wi-Fi slots 2/3 made every save "fail").
// Success is proven by read-back instead.
static bool putVerifiedString(Preferences& p, const char* key, const char* value) {
  p.putString(key, value);
  return p.isKey(key) && p.getString(key, "\x01") == value;
}

// Writes one slot's SSID + password (read back). Touches no other key.
static bool persistWifiSlot(Preferences& p, int8_t k) {
  char sk[16], pk[16]; wifiSlotKeys(k, sk, pk);
  bool ok = putVerifiedString(p, sk, wifiSsidBuf(k));
  return ok & putVerifiedString(p, pk, wifiPassBuf(k));  // empty password is valid for open Wi-Fi
}
// Provisioned mask, then the schema version LAST: a partial write is retried.
static bool persistWifiMeta(Preferences& p) {
  p.putUChar("wifi_prov", wifiProvisioned);
  if (p.getUChar("wifi_prov", 0xFF) != wifiProvisioned) return false;
  p.putUChar("wifi_ver", mfwifi::SLOT_SCHEMA_VERSION);
  return p.getUChar("wifi_ver", 0) == mfwifi::SLOT_SCHEMA_VERSION;
}

// Legacy -> v2: writes ONLY the new slot keys (3+), the mask and the version.
// Slots 0-2 and every other key stay byte-identical. If it fails, RAM still
// holds the migrated view and the next boot retries (idempotent).
static void migrateWifiSlotsInNvs() {
  Preferences p;
  const bool opened = p.begin("mesflow_cfg", false);
  bool ok = opened;
  for (int8_t k = mfwifi::LEGACY_SLOT_COUNT; ok && k < mfwifi::SLOT_COUNT; ++k) ok &= persistWifiSlot(p, k);
  if (ok) ok = persistWifiMeta(p);
  if (opened) p.end();
  Serial.printf("[WIFI] Migrated 3-slot config to %d slots (schema %u): %s\n", mfwifi::SLOT_COUNT,
                mfwifi::SLOT_SCHEMA_VERSION, ok ? "OK" : "WRITE FAILED, retry next boot");
}

// Local, person-entered change to ONE Wi-Fi slot (USB `wifi-set {"slot":N}` or
// the phone setup portal). Writes only that slot + mask/version, read back;
// on failure RAM and NVS keep the previous values. Never logs the password.
// JSON "slot" (1..8) -> index 0..7, or -1. Validated BEFORE narrowing so a
// large value (e.g. 257) can never wrap onto slot 1 (review #77 round 8).
static int8_t wifiSlotIndexFromJson(long slot) {
  return (slot >= 1 && slot <= mfwifi::SLOT_COUNT) ? static_cast<int8_t>(slot - 1) : -1;
}
// Only a JSON integer counts: 1.9 or "1" is rejected, never truncated (round 9).
static int8_t wifiSlotIndexFromJson(JsonVariantConst v) {
  return v.is<long>() ? wifiSlotIndexFromJson(v.as<long>()) : -1;
}

static bool setWifiSlotFromRequest(int8_t k, bool hasSsid, String ssid, const String& password,
                                   bool open, bool clear, String& error) {
  if (k < 0 || k >= mfwifi::SLOT_COUNT) { error = "Slot must be 1..8"; return false; }
  ssid.trim();
  char oldSsid[mfwifi::SSID_CAP], oldPass[mfwifi::PASS_CAP];
  strlcpy(oldSsid, wifiSsidBuf(k), sizeof(oldSsid));
  strlcpy(oldPass, wifiPassBuf(k), sizeof(oldPass));
  const uint8_t oldMask = wifiProvisioned;
  const uint8_t bit = static_cast<uint8_t>(1u << k);
  if (clear) {
    if (k == 0) { error = "Slot 1 is the primary; set it with ssid+password"; return false; }
    wifiSsidBuf(k)[0] = wifiPassBuf(k)[0] = '\0';
    wifiProvisioned &= static_cast<uint8_t>(~bit);
  } else {
    if (!hasSsid || !ssid.length()) ssid = oldSsid;  // password entry for the existing label
    if (!ssid.length() || ssid.length() >= mfwifi::SSID_CAP) { error = "SSID is empty or too long"; return false; }
    if (open ? password.length() != 0 : (password.length() < 8 || password.length() >= mfwifi::PASS_CAP)) {
      error = open ? "open:true requires an empty password" : "Password must be 8..64 characters (or open:true)";
      return false;
    }
    for (int8_t j = 0; j < mfwifi::SLOT_COUNT; ++j)
      if (j != k && ssid == wifiSsidBuf(j)) { error = "SSID already in slot " + String(j + 1); return false; }
    strlcpy(wifiSsidBuf(k), ssid.c_str(), mfwifi::SSID_CAP);
    strlcpy(wifiPassBuf(k), password.c_str(), mfwifi::PASS_CAP);
    wifiProvisioned |= bit;
  }
  Preferences p;
  const bool opened = p.begin("mesflow_cfg", false);
  // Never a provisioned bit over empty credentials after a power loss:
  // a bit being SET is written after the credentials (as the group setter);
  // a bit being CLEARED (clear / open->none) is written before them.
  // An incomplete rollback is reported, never hidden.
  const bool clearingBit = (oldMask & (1u << k)) && !(wifiProvisioned & (1u << k));
  bool ok = opened && (clearingBit ? (persistWifiMeta(p) && persistWifiSlot(p, k))
                                   : (persistWifiSlot(p, k) && persistWifiMeta(p)));
  if (!ok) {
    strlcpy(wifiSsidBuf(k), oldSsid, mfwifi::SSID_CAP);
    strlcpy(wifiPassBuf(k), oldPass, mfwifi::PASS_CAP);
    wifiProvisioned = oldMask;
    bool rollbackOk = opened;
    // A slot whose old credentials were not verifiably restored keeps its bit
    // CLEARED (unprovisioned, never joined), never a bit over empty/partial
    // credentials (review #77 round 10).
    if (opened && !persistWifiSlot(p, k)) {
      rollbackOk = false;
      wifiProvisioned &= static_cast<uint8_t>(~(1u << k));
    }
    if (opened && !persistWifiMeta(p)) rollbackOk = false;
    error = rollbackOk ? "Wi-Fi slot write failed; previous value kept"
                       : "Wi-Fi slot write failed AND rollback incomplete; re-run before reboot";
  }
  if (opened) p.end();
  return ok;
}

// "Cấu hình 4 WiFi Kimex": one locally entered password applied to exactly the
// four factory SSIDs. Capacity and password are validated before any write; the
// matching slots (or empty slots 4-8 for a missing label) are written in one
// session; any failed write restores every touched slot and the mask.
static bool setFactoryGroupPassword(const String& password, String& error) {
  if (password.length() < 8 || password.length() >= mfwifi::PASS_CAP) {
    error = "Password must be 8..64 characters"; return false;
  }
  int8_t target[mfwifi::FACTORY_LABEL_COUNT];
  bool taken[mfwifi::SLOT_COUNT] = {};
  for (int8_t i = 0; i < mfwifi::FACTORY_LABEL_COUNT; ++i) {
    target[i] = -1;
    for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k)
      if (!strncmp(wifiSsidBuf(k), mfwifi::FACTORY_LABELS[i], mfwifi::SSID_CAP)) { target[i] = k; taken[k] = true; break; }
  }
  for (int8_t i = 0; i < mfwifi::FACTORY_LABEL_COUNT; ++i) {
    for (int8_t k = mfwifi::LEGACY_SLOT_COUNT; target[i] < 0 && k < mfwifi::SLOT_COUNT; ++k)
      if (!wifiSsidBuf(k)[0] && !taken[k]) { target[i] = k; taken[k] = true; }
    if (target[i] < 0) { error = "No free Wi-Fi slot for the Kimex networks"; return false; }
  }
  char oldSsid[mfwifi::FACTORY_LABEL_COUNT][mfwifi::SSID_CAP], oldPass[mfwifi::FACTORY_LABEL_COUNT][mfwifi::PASS_CAP];
  const uint8_t oldMask = wifiProvisioned;
  for (int8_t i = 0; i < mfwifi::FACTORY_LABEL_COUNT; ++i) {
    strlcpy(oldSsid[i], wifiSsidBuf(target[i]), mfwifi::SSID_CAP);
    strlcpy(oldPass[i], wifiPassBuf(target[i]), mfwifi::PASS_CAP);
    strlcpy(wifiSsidBuf(target[i]), mfwifi::FACTORY_LABELS[i], mfwifi::SSID_CAP);
    strlcpy(wifiPassBuf(target[i]), password.c_str(), mfwifi::PASS_CAP);
    wifiProvisioned |= static_cast<uint8_t>(1u << target[i]);
  }
  Preferences p;
  const bool opened = p.begin("mesflow_cfg", false);
  bool ok = opened;
  // Credentials FIRST, provisioned mask LAST. After a power loss at any point:
  // first provision -> the new slots stay unprovisioned (never joined: the
  // pre-provisioning state, re-run to finish); re-provision -> the slots keep
  // their old mask bits and hold the old or new group password, both valid
  // while the rotation procedure keeps the old one on the APs. Never a bit
  // set over empty credentials (that would be an open-network attempt).
  for (int8_t i = 0; ok && i < mfwifi::FACTORY_LABEL_COUNT; ++i) ok = persistWifiSlot(p, target[i]);
  ok = ok && persistWifiMeta(p);
  if (!ok) {
    // Restore RAM and NVS; a rollback write that fails is REPORTED, never
    // hidden, so the USB tool stops and the operator re-runs provisioning.
    // (Power loss mid-write: each Kimex slot holds the old or the new group
    // password; the rotation procedure keeps the old one valid until every
    // board is re-provisioned, so a mixed state still connects.)
    bool rollbackOk = opened;
    uint8_t unrestored = 0;
    for (int8_t i = 0; i < mfwifi::FACTORY_LABEL_COUNT; ++i) {   // slots first, mask last (reverse order)
      strlcpy(wifiSsidBuf(target[i]), oldSsid[i], mfwifi::SSID_CAP);
      strlcpy(wifiPassBuf(target[i]), oldPass[i], mfwifi::PASS_CAP);
      if (opened && !persistWifiSlot(p, target[i])) {
        rollbackOk = false;
        unrestored |= static_cast<uint8_t>(1u << target[i]);
      }
    }
    // Slots not verifiably restored stay unprovisioned (round 10).
    wifiProvisioned = static_cast<uint8_t>(oldMask & ~unrestored);
    if (opened && !persistWifiMeta(p)) rollbackOk = false;
    error = rollbackOk ? "Wi-Fi save failed; previous settings kept"
                       : "Wi-Fi save failed AND rollback incomplete; re-run provisioning before reboot";
  }
  if (opened) p.end();
  return ok;
}

// Internal builds only (mesflow_factory_wifi_default.h). Persists the 4 Kimex
// factory slots seeded in RAM on a device whose NVS never held Wi-Fi. Commit
// point = "wifi_ssid", written LAST: until it sticks the device still reads as
// fresh and the next boot retries. Writes only Wi-Fi keys. Logs a slot count
// only, never the password.
static void persistSeededWifiDefault(int n) {
  Preferences p;
  const bool opened = p.begin("mesflow_cfg", false);
  bool ok = opened;
  for (int8_t k = 1; ok && k < mfwifi::SLOT_COUNT; ++k) ok = persistWifiSlot(p, k);
  ok = ok && persistWifiMeta(p);
  ok = ok && putVerifiedString(p, "wifi_pass", wifiPassBuf(0));
  ok = ok && putVerifiedString(p, "wifi_ssid", wifiSsidBuf(0));
  if (opened) p.end();
  Serial.printf("[WIFI] Kimex factory networks seeded (internal build, fresh NVS): %d slot(s) %s [%s]\n",
                n, ok ? "stored" : "WRITE FAILED, retry next boot", FACTORY_WIFI_DEFAULT_NOTICE);
}

bool loadDeviceConfig() {
  prefs.begin("mesflow_cfg", true);
  String ssid = prefs.getString("wifi_ssid", "");
  String pass = prefs.getString("wifi_pass", "");
  String server = prefs.getString("server", "");
  String otaAgent = prefs.getString("ota_agent", "");
  String agentOrigin = prefs.getString("agent_origin", "");
  String dataOrigin = prefs.getString("data_origin", "");
  String deviceId = prefs.getString("device_id", DEVICE_ID);
  String deviceName = prefs.getString("device_name", DEVICE_NAME);
  String station = prefs.getString("station", STATION_CODE);
  // Wi-Fi slots: fresh device -> factory labels; legacy 3-slot NVS (no
  // wifi_ver) -> keep slots 0-2 as stored, add labels in slots 3+.
  char ss[mfwifi::SLOT_COUNT][mfwifi::SSID_CAP] = {};
  char pp[mfwifi::SLOT_COUNT][mfwifi::PASS_CAP] = {};
  const bool wifiStored = prefs.isKey("wifi_ssid");
  const uint8_t wifiVer = prefs.getUChar("wifi_ver", 0);
  uint8_t provisioned = prefs.getUChar("wifi_prov", 0);
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) {
    char sk[16], pk[16]; wifiSlotKeys(k, sk, pk);
    copyConfigValue(ss[k], sizeof(ss[k]), k == 0 ? ssid : prefs.getString(sk, ""));
    copyConfigValue(pp[k], sizeof(pp[k]), k == 0 ? pass : prefs.getString(pk, ""));
  }
  prefs.end();
  const bool migrate = wifiStored && wifiVer < mfwifi::SLOT_SCHEMA_VERSION;
  uint8_t seeded = 0;
  if (!wifiStored) {
    mfwifi::freshDefaults(ss, pp, provisioned);
    // Internal build only: never-configured NVS -> the 4 Kimex factory networks.
    seeded = FACTORY_WIFI_DEFAULT_PASSWORD ? mfwifi::seedFactoryLabels(ss, pp, provisioned, FACTORY_WIFI_DEFAULT_PASSWORD) : 0;
  }
  else if (migrate) mfwifi::migrateLegacy(ss, pp, provisioned);
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) {
    strlcpy(wifiSsidBuf(k), ss[k], mfwifi::SSID_CAP);
    strlcpy(wifiPassBuf(k), pp[k], mfwifi::PASS_CAP);
  }
  wifiProvisioned = provisioned;
  if (migrate) migrateWifiSlotsInNvs();
  if (seeded) persistSeededWifiDefault(__builtin_popcount(seeded));
  copyConfigValue(SERVER_BASE, sizeof(SERVER_BASE), server);
  migrateOtaConfig(otaAgent);
  copyConfigValue(OTA_AGENT_BASE, sizeof(OTA_AGENT_BASE), otaAgent);
  copyConfigValue(OTA_AGENT_ORIGIN, sizeof(OTA_AGENT_ORIGIN), agentOrigin);
  copyConfigValue(DATA_ORIGIN, sizeof(DATA_ORIGIN), dataOrigin);
  copyConfigValue(DEVICE_ID, sizeof(DEVICE_ID), deviceId);
  copyConfigValue(DEVICE_NAME, sizeof(DEVICE_NAME), deviceName);
  copyConfigValue(STATION_CODE, sizeof(STATION_CODE), station);
  loadDisplayNumberConfig();
  return WIFI_SSID[0] != '\0';
}

bool saveDeviceConfig() {
  if (!SERVER_BASE[0]) return false;
  if (!prefs.begin("mesflow_cfg", false)) return false;
  bool ok = true;
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) ok &= persistWifiSlot(prefs, k);
  ok = ok && persistWifiMeta(prefs);
  // The server, its Agent and the data origin change only through
  // commitServerSwitch(); this function never moves the kiosk to another server.
  String stored = prefs.getString("server", "");
  if (stored.length() && !mfcred::sameServer(stored.c_str(), SERVER_BASE)) { prefs.end(); return false; }
  if (!stored.length()) ok &= putVerifiedString(prefs, "server", SERVER_BASE);
  ok &= putVerifiedString(prefs, "device_id", DEVICE_ID);
  if (prefs.getString("device_name", "") != DEVICE_NAME)
    ok &= putVerifiedString(prefs, "device_name", DEVICE_NAME);
  ok &= putVerifiedString(prefs, "station", STATION_CODE);
  prefs.putUInt("cfg_ver", 1);
  prefs.end();
  return ok;
}

static bool validServerBase(const String& value) {
  return mfswitch::serverUrlAcceptable(value.c_str(), sizeof(SERVER_BASE));
}

// ---- Server-scoped kiosk credential (mesflow_server_credential_policy.h) ----
// NVS "mesflow": token/station/token_srv = current credential and the server
// that issued it; alt_srv/alt_token/alt_station = one spare credential kept
// when the kiosk is moved to another server (e.g. production -> staging).
bool enrollmentPending = false;
// Last connect refusal that needs a person (admin re-approval, lock, ...).
// Shown on the READY screen; cleared by a successful bind or enrollment.
mfbind::Block bindBlock = mfbind::Block::NONE;
char enrollmentCode[7] = "";
static mfidentity::DisplayChanges identityDisplayChanges;

static void computeEnrollmentCode(char out[7]) {
  uint8_t digest[32];
  mbedtls_sha256_context sha; mbedtls_sha256_init(&sha); mbedtls_sha256_starts(&sha, 0);
  mbedtls_sha256_update(&sha, reinterpret_cast<const unsigned char*>(DEVICE_SECRET), strlen(DEVICE_SECRET));
  mbedtls_sha256_finish(&sha, digest); mbedtls_sha256_free(&sha);
  mfcred::enrollmentCodeFromDigest(digest, out);
}

// USB physical-presence attestation. The device secret is reduced to the
// same SHA-256 key stored by MESFlow; only a challenge-bound HMAC leaves USB.
static bool handleUsbProvisionProof(const String& challenge) {
  if (!mfusb::isHex64(challenge.c_str()) ||
      !mfusb::mayProvision(maintenanceMode, enrollmentPending, rt.bound,
        uiState==UiState::READY || uiState==UiState::OFFLINE,
        hasPendingTransaction(), countPendingOfflineEvents()>0) ||
      otaInstallInProgress || !DEVICE_UUID[0] || !DEVICE_SECRET[0]) {
    Serial.println("[USB-PROVISION] Tu choi: kiosk khong o trang thai enrollment an toan.");
    return false;
  }
  char mac[18], desiredId[32];
  String rawMac=WiFi.macAddress();
  if (!mfusb::canonicalMac(rawMac.c_str(),mac) || !mfusb::deriveDeviceId(mac,desiredId) ||
      !mfusb::factoryOrSameId(DEVICE_ID,desiredId)) {
    Serial.println("[USB-PROVISION] Tu choi: Device ID hien tai khong the doi an toan.");
    return false;
  }
  uint8_t key[32],macDigest[32];
  mbedtls_sha256_context sha; mbedtls_sha256_init(&sha); mbedtls_sha256_starts(&sha,0);
  mbedtls_sha256_update(&sha,reinterpret_cast<const unsigned char*>(DEVICE_SECRET),strlen(DEVICE_SECRET));
  mbedtls_sha256_finish(&sha,key); mbedtls_sha256_free(&sha);
  String message=String("MESFLOW-KIOSK-USB-ENROLLMENT-V1\n")+DEVICE_UUID+"\n"+challenge+"\n"+
    mac+"\n"+desiredId+"\n"+STATION_CODE+"\n"+FW_VERSION;
  const mbedtls_md_info_t* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!md || mbedtls_md_hmac(md,key,sizeof(key),
      reinterpret_cast<const unsigned char*>(message.c_str()),message.length(),macDigest)!=0) {
    memset(key,0,sizeof(key));
    Serial.println("[USB-PROVISION] Khong tao duoc proof."); return false;
  }
  memset(key,0,sizeof(key));
  char proof[65]; for(size_t i=0;i<32;i++) snprintf(proof+i*2,3,"%02x",macDigest[i]);
  DynamicJsonDocument doc(512); doc["type"]="mesflow_usb_proof"; doc["device_uuid"]=DEVICE_UUID;
  doc["device_id"]=desiredId; doc["mac_address"]=mac; doc["station_code"]=STATION_CODE;
  doc["firmware_version"]=FW_VERSION; doc["proof"]=proof;
  Serial.print("MESFLOW_USB_PROOF:"); serializeJson(doc,Serial); Serial.println();
  memset(proof,0,sizeof(proof)); memset(macDigest,0,sizeof(macDigest));
  return true;
}

static bool handleUsbProvisionCommit(const String& requestedId) {
  if (!mfusb::mayProvision(maintenanceMode,enrollmentPending,rt.bound,
      uiState==UiState::READY || uiState==UiState::OFFLINE,
      hasPendingTransaction(),countPendingOfflineEvents()>0) || otaInstallInProgress || !DEVICE_UUID[0]) {
    Serial.println("[USB-PROVISION] Tu choi commit: kiosk khong o trang thai enrollment an toan."); return false;
  }
  char mac[18],desiredId[32]; String rawMac=WiFi.macAddress();
  if (!mfusb::canonicalMac(rawMac.c_str(),mac) || !mfusb::deriveDeviceId(mac,desiredId) ||
      requestedId!=desiredId || !mfusb::factoryOrSameId(DEVICE_ID,desiredId)) {
    Serial.println("[USB-PROVISION] Tu choi commit: Device ID khong khop voi MAC."); return false;
  }
  char oldId[sizeof(DEVICE_ID)]; safeCopy(oldId,sizeof(oldId),DEVICE_ID);
  if (strcmp(oldId,desiredId)!=0) {
    Preferences cfg; cfg.begin("mesflow_cfg",false);
    size_t n=cfg.putString("device_id",desiredId); String verify=cfg.getString("device_id",""); cfg.end();
    if (!n || verify!=desiredId) {
      Preferences restore; restore.begin("mesflow_cfg",false); restore.putString("device_id",oldId); restore.end();
      Serial.println("[USB-PROVISION] Loi luu Device ID; da khoi phuc gia tri truoc."); return false;
    }
    safeCopy(DEVICE_ID,sizeof(DEVICE_ID),desiredId);
  }
  Serial.printf("[USB-PROVISION] DEVICE_ID_SAVED %s\n",desiredId); return true;
}

// Read-only USB identity handshake. Deliberately omits DEVICE_SECRET, kiosk
// tokens, Wi-Fi password and any enrollment proof.
static void handleUsbProvisionHello() {
  DynamicJsonDocument doc(512);
  char mac[18]="";
  mfusb::canonicalMac(WiFi.macAddress().c_str(),mac);
  Preferences cred; cred.begin("mesflow",true);
  bool credentialPresent=rt.kioskToken[0] || cred.getString("token","").length() ||
                         cred.getString("alt_token","").length();
  cred.end();
  doc["device_uuid"]=DEVICE_UUID; doc["mac_address"]=mac;
  doc["device_id"]=DEVICE_ID; doc["station_code"]=STATION_CODE;
  doc["firmware_version"]=FW_VERSION; doc["firmware_build"]=FW_BUILD_ID;
  doc["usb_provision_protocol"]=USB_PROVISION_PROTOCOL; doc["hardware_model"]=HW_MODEL;
  doc["server_url"]=SERVER_BASE; doc["wifi_ssid"]=WIFI_SSID;
  doc["bound"]=rt.bound; doc["credential_present"]=credentialPresent;
  doc["idle"]=(uiState==UiState::READY || uiState==UiState::OFFLINE);
  doc["pending_transaction"]=hasPendingTransaction();
  doc["queued_events"]=(countPendingOfflineEvents()>0);
  doc["ota_in_progress"]=otaInstallInProgress;
  Serial.print("MESFLOW_USB_HELLO:"); serializeJson(doc,Serial); Serial.println();
}

// Accept explicit initial config only on a fresh, unbound and idle device.
// The host supplies identity/server/Wi-Fi/station from its protected manifest;
// firmware never creates or changes the persistent UUID or device secret here.
static bool handleUsbProvisionConfig(const String& encoded) {
  if (encoded.length()<8 || encoded.length()>820) return false;
  String standard=encoded; standard.replace('-', '+'); standard.replace('_','/');
  while (standard.length()%4) standard += '=';
  uint8_t decoded[640]; size_t decodedLength=0;
  if (mbedtls_base64_decode(decoded,sizeof(decoded),&decodedLength,
      reinterpret_cast<const unsigned char*>(standard.c_str()),standard.length())!=0 ||
      decodedLength==0 || decodedLength>=sizeof(decoded)) return false;
  decoded[decodedLength]='\0';
  DynamicJsonDocument doc(768);
  if (deserializeJson(doc,reinterpret_cast<char*>(decoded),decodedLength)) {
    memset(decoded,0,sizeof(decoded)); return false;
  }
  memset(decoded,0,sizeof(decoded));
  char mac[18]="", desiredId[32]="";
  String currentMac=WiFi.macAddress();
  if (!mfusb::canonicalMac(currentMac.c_str(),mac) || !mfusb::deriveDeviceId(mac,desiredId)) return false;
  Preferences cred; cred.begin("mesflow",true);
  bool storedCredential=cred.getString("token","").length() || cred.getString("alt_token","").length();
  cred.end();
  bool safeState=mfusb::mayAutoConfigure(maintenanceMode,rt.bound,
      storedCredential || rt.kioskToken[0],
      uiState==UiState::READY || uiState==UiState::OFFLINE,
      hasPendingTransaction(),countPendingOfflineEvents()>0,otaInstallInProgress,
      DEVICE_UUID[0] && String(doc["expected_uuid"] | "")==DEVICE_UUID &&
        String(doc["mac_address"] | "")==mac,
      mfusb::factoryOrSameId(DEVICE_ID,desiredId));
  String ssid=doc["wifi_ssid"] | "", password=doc["wifi_password"] | "";
  String server=doc["server_url"] | "", station=doc["station_code"] | "";
  if (!safeState || ssid.length()==0 || ssid.length()>32 || password.length()>64 ||
      !server.startsWith("https://") || !validServerBase(server) ||
      station.length()==0 || station.length()>=sizeof(STATION_CODE) ||
      String(doc["device_id"] | "")!=desiredId) return false;

  // Only update first-boot defaults or values already matching the protected manifest.
  // Read the durable primary settings and fail closed on any non-default mismatch.
  Preferences cfg;
  if (!cfg.begin("mesflow_cfg", false)) return false;
  String oldSsid=cfg.getString("wifi_ssid", "");
  String oldPass=cfg.getString("wifi_pass", "");
  String oldServer=cfg.getString("server", "");
  String oldStation=cfg.getString("station", "LASER-01");
  String oldId=cfg.getString("device_id", "ESP32-KIOSK-001");
  // Older firmware compiled the test network in as the primary, so a primary
  // still on that SSID is factory state. No password literal is kept or compared.
  const bool legacyFactoryWifi = oldSsid == mfwifi::TEST_NETWORK_LABEL;
  if ((!legacyFactoryWifi &&
       (!mfusb::configValueUnchangedOrFactoryDefault(oldSsid.c_str(),ssid.c_str(),"") ||
        !mfusb::configValueUnchangedOrFactoryDefault(oldPass.c_str(),password.c_str(),""))) ||
      !mfusb::configValueUnchangedOrFactoryDefault(oldServer.c_str(),server.c_str(),"") ||
      !mfusb::configValueUnchangedOrFactoryDefault(oldStation.c_str(),station.c_str(),"LASER-01") ||
      !mfusb::configValueUnchangedOrFactoryDefault(oldId.c_str(),desiredId,"ESP32-KIOSK-001")) {
    cfg.end(); Serial.println("[USB-PROVISION] Existing config differs; refusing overwrite."); return false;
  }
  bool saved = cfg.putString("wifi_ssid",ssid) > 0 && cfg.putString("wifi_pass",password) > 0 &&
      cfg.putString("server",server) > 0 && cfg.putString("station",station) > 0 &&
      cfg.putString("device_id",desiredId) > 0;
  bool verified = saved && cfg.getString("wifi_ssid","")==ssid && cfg.getString("wifi_pass","")==password &&
      cfg.getString("server","")==server && cfg.getString("station","")==station &&
      cfg.getString("device_id","")==desiredId;
  if (!verified) {
    cfg.putString("wifi_ssid",oldSsid); cfg.putString("wifi_pass",oldPass);
    cfg.putString("server",oldServer); cfg.putString("station",oldStation); cfg.putString("device_id",oldId);
    bool restored=cfg.getString("wifi_ssid","")==oldSsid && cfg.getString("wifi_pass","")==oldPass &&
      cfg.getString("server","")==oldServer && cfg.getString("station","")==oldStation &&
      cfg.getString("device_id","")==oldId;
    cfg.end();
    Serial.println(restored ? "[USB-PROVISION] Config write failed; previous settings restored." :
      "[USB-PROVISION] Config write failed; rollback verification failed; device remains unbound.");
    return false;
  }
  cfg.end();
  copyConfigValue(WIFI_SSID,sizeof(WIFI_SSID),ssid); copyConfigValue(WIFI_PASSWORD,sizeof(WIFI_PASSWORD),password);
  copyConfigValue(SERVER_BASE,sizeof(SERVER_BASE),server); copyConfigValue(STATION_CODE,sizeof(STATION_CODE),station);
  copyConfigValue(DEVICE_ID,sizeof(DEVICE_ID),desiredId);
  Serial.println("USB_CONFIG_APPLIED"); consoleFlushForHandoff(); delay(400); ESP.restart();
  return true;
}


static bool saveCurrentCredential() {
  if (!prefs.begin("mesflow", false)) return false;
  bool ok = true;
  if (rt.kioskToken[0]) {
    ok &= prefs.putString("token", rt.kioskToken) > 0;
    ok &= prefs.putString("token_srv", SERVER_BASE) > 0;
  } else {
    prefs.remove("token"); prefs.remove("token_srv");
  }
  ok &= prefs.putString("station", STATION_CODE) > 0;
  ok &= prefs.getString("token", "") == rt.kioskToken;
  ok &= prefs.getString("token_srv", "") == (rt.kioskToken[0] ? SERVER_BASE : "");
  ok &= prefs.getString("station", "") == STATION_CODE;
  prefs.end();
  return ok;
}

// The server owns the friendly name. Never infer it from legacy DEVICE_ID,
// and never publish a name whose durable write failed.
static bool adoptServerDeviceName(JsonVariantConst value) {
  if (!value.is<const char*>()) return false;
  const JsonString name = value.as<JsonString>();
  const bool changed = mfidentity::adoptName(name.c_str(), name.size(), DEVICE_NAME,
      sizeof(DEVICE_NAME), [](const char* text) {
        Preferences config;
        if (!config.begin("mesflow_cfg", false)) return false;
        bool saved = config.putString("device_name", text) > 0;
        saved &= config.getString("device_name", "") == text;
        config.end();
        return saved;
      });
  if (changed) identityDisplayChanges.renamed();
  return changed;
}

// Only authenticated server responses may supply a display number. A missing
// field on an older server keeps the existing same-server cache.
static bool adoptServerDisplayNumber(JsonVariantConst value) {
  if (!value.is<int32_t>()) return false;
  const int32_t number = value.as<int32_t>();
  if (number <= 0) return false;
  const bool changed = mfidentity::adoptDisplayNumber(static_cast<uint32_t>(number),
      SERVER_BASE, DEVICE_UUID, displayNumberRecord,
      [](const mfidentity::DisplayNumberRecord& record) {
        Preferences config;
        if (!config.begin("mesflow_cfg", false)) return false;
        mfidentity::DisplayNumberRecord readback;
        const bool saved =
            config.putBytes("display_num", &record, sizeof(record)) == sizeof(record) &&
            config.getBytesLength("display_num") == sizeof(readback) &&
            config.getBytes("display_num", &readback, sizeof(readback)) == sizeof(readback) &&
            memcmp(&record, &readback, sizeof(record)) == 0;
        config.end();
        return saved;
      });
  if (changed) identityDisplayChanges.numbered();
  return changed;
}

// ---- Server switch (#60, #57): one journalled, atomic, origin-bound change ----
// Everything that belongs to a server -- its credential slots, its OTA Agent,
// the station, the LittleFS catalog/session cache, the telemetry queue -- moves
// together through mfswitch::commit(): the complete target state is written as
// ONE NVS blob first (the commit point), then local data of the old server is
// purged, then every key is applied with read-back, then the journal is
// removed. setup() replays an interrupted journal before anything reads config.
static bool purgeOriginBoundLocalData();
static bool catalogJobBusy();
static bool hasServerConfig();

struct NvsSwitchStore {
  static const char* nsName(uint8_t ns) { return ns == 0 ? "mesflow" : ns == 1 ? "mesflow_cfg" : "mf_ota"; }
  bool writeJournal(const mfswitch::Journal& j) {
    Preferences p;
    if (!p.begin("mf_switch", false)) return false;
    bool ok = p.putBytes("journal", &j, sizeof(j)) == sizeof(j);
    static mfswitch::Journal back;  // ~3 KB: never on the loop stack
    ok = ok && p.getBytesLength("journal") == sizeof(back) &&
         p.getBytes("journal", &back, sizeof(back)) == sizeof(back) && memcmp(&back, &j, sizeof(j)) == 0;
    p.end();
    return ok;
  }
  bool readJournal(mfswitch::Journal& j, bool& present) {
    Preferences p;
    present = false;
    if (!p.begin("mf_switch", false)) return false;
    present = p.isKey("journal");
    if (present) {
      memset(&j, 0, sizeof(j));
      if (p.getBytesLength("journal") == sizeof(j)) p.getBytes("journal", &j, sizeof(j));
    }
    p.end();
    return true;
  }
  bool removeJournal() {
    Preferences p;
    if (!p.begin("mf_switch", false)) return false;
    p.remove("journal");
    const bool ok = !p.isKey("journal");
    p.end();
    return ok;
  }
  bool apply(const mfswitch::Entry& e) {
    Preferences p;
    if (!p.begin(nsName(e.ns), false)) return false;
    bool ok = false;
    if (e.op == static_cast<uint8_t>(mfswitch::Op::REMOVE)) {
      p.remove(e.key); ok = !p.isKey(e.key);
    } else if (e.op == static_cast<uint8_t>(mfswitch::Op::PUT_U8)) {
      const uint8_t v = static_cast<uint8_t>(atoi(e.value));
      ok = p.putUChar(e.key, v) == 1 && p.getUChar(e.key, static_cast<uint8_t>(v ^ 0xFF)) == v;
    } else {
      ok = putVerifiedString(p, e.key, e.value);
    }
    p.end();
    return ok;
  }
  bool purgeLocalData() { return purgeOriginBoundLocalData(); }
};

static void readStoredCredentials(mfswitch::CredentialSlots& c) {
  memset(&c, 0, sizeof(c));
  Preferences p;
  if (!p.begin("mesflow", true)) return;
  mfswitch::copyText(c.token, sizeof(c.token), p.getString("token", "").c_str());
  mfswitch::copyText(c.tokenServer, sizeof(c.tokenServer), p.getString("token_srv", "").c_str());
  mfswitch::copyText(c.station, sizeof(c.station), p.getString("station", "").c_str());
  mfswitch::copyText(c.altServer, sizeof(c.altServer), p.getString("alt_srv", "").c_str());
  mfswitch::copyText(c.altToken, sizeof(c.altToken), p.getString("alt_token", "").c_str());
  mfswitch::copyText(c.altStation, sizeof(c.altStation), p.getString("alt_station", "").c_str());
  p.end();
}

// Unsent business records of the current data origin. Conservative: when the
// journal cannot be counted (no PSRAM buffers) an existing log counts as unsent.
static bool unsentBusinessRecords() {
  return hasPendingTransaction() || countPendingOfflineEvents() > 0 ||
         (fsReady && !offlineBuffersReady && LittleFS.exists(EVENT_LOG_FILE));
}

// No token use until a reboot (or a maintenance re-apply) completes the switch.
static void enterServerSwitchFailClosed(const char* state) {
  serverSwitchFailClosed = true;
  serverSwitchRecoveryState = state;
  rt.kioskToken[0] = '\0'; rt.bound = false;
  OTA_AGENT_BASE[0] = '\0'; OTA_AGENT_ORIGIN[0] = '\0';
  otaAgentSource = mfota::AgentSource::NONE;
  ++serverChangeGeneration;  // any in-flight catalog job is discarded
  safeCopy(rt.lastError, sizeof(rt.lastError), "SERVER_SWITCH_INCOMPLETE");
}

// RAM follows NVS only after mfswitch::commit() reported APPLIED.
static void adoptSwitchedRuntime(const mfswitch::Journal& j, const mfswitch::Plan& plan,
                                 bool serverChanged, bool migration, bool agentChanged,
                                 const char* agent, bool dataOriginRelabel) {
  if (migration) {
    // Same server over https: credentials, station, caches and queues stay;
    // only the URL (and labels written in the journal) change. The Agent keys
    // are not rewritten: a MANUAL Agent stays paired by host/port, while a
    // MESFLOW-sourced Agent stays inert (its origin never names the new URL)
    // until the server advertises it again over https. Fail-safe by design.
    safeCopy(SERVER_BASE, sizeof(SERVER_BASE), j.server);
    if (plan.bound) {
      safeCopy(rt.kioskToken, sizeof(rt.kioskToken), plan.token);
      rt.bound = true;
      if (plan.station[0]) safeCopy(STATION_CODE, sizeof(STATION_CODE), plan.station);
    }
    if (dataOriginRelabel) safeCopy(DATA_ORIGIN, sizeof(DATA_ORIGIN), j.server);
  } else if (serverChanged) {
    safeCopy(SERVER_BASE, sizeof(SERVER_BASE), j.server);
    safeCopy(rt.kioskToken, sizeof(rt.kioskToken), plan.token);
    rt.bound = plan.bound;
    safeCopy(STATION_CODE, sizeof(STATION_CODE), plan.station);
    safeCopy(DATA_ORIGIN, sizeof(DATA_ORIGIN), j.server);
    dataOriginQuarantined = false;
    serverChangeGeneration = j.generation;  // a catalog job of the old server is never published
    identityDisplayChanges.numbered();      // re-evaluate the display cache for the new server
    enrollmentPending = false; enrollmentCode[0] = '\0';
    clearRuntimeSelection();
    lastCatalogAutoRefreshAt = 0; lastCatalogAutoAttemptAt = 0;  // fetch the new server's catalog now
  }
  if (agentChanged) {
    safeCopy(OTA_AGENT_BASE, sizeof(OTA_AGENT_BASE), agent);
    OTA_AGENT_ORIGIN[0] = '\0';
    otaAgentSource = agent[0] ? mfota::AgentSource::MANUAL : mfota::AgentSource::NONE;
  }
  lastOtaCheckAt = 0; otaCheckSucceeded = false; otaAvailableWaitingIdle = false;
  serverSwitchFailClosed = false; serverSwitchRecoveryState = "NONE";
}

// HTTP mapping (handleMaintenanceApiUrl): APPLIED 200, REFUSED 409,
// NOT_COMMITTED 500 (nothing changed), PENDING_REBOOT 503 (committed; reboot
// finishes it), RECOVERED_REBOOT 503 (an EARLIER interrupted switch was just
// completed; this request was not applied; reboot), RECOVERY_REQUIRED 503 (an
// earlier switch cannot be completed: fail closed, nothing of this request
// applied), REBOOT_REQUIRED 503 (fail-closed runtime with no journal: nothing
// applied; reboot reloads the durable state).
enum class SwitchStatus : uint8_t {
  APPLIED = 0, REFUSED, NOT_COMMITTED, PENDING_REBOOT, RECOVERED_REBOOT, RECOVERY_REQUIRED, REBOOT_REQUIRED
};
static const char* switchStatusName(SwitchStatus s) {
  switch (s) {
    case SwitchStatus::APPLIED: return "APPLIED";
    case SwitchStatus::REFUSED: return "REFUSED";
    case SwitchStatus::NOT_COMMITTED: return "NOT_COMMITTED";
    case SwitchStatus::PENDING_REBOOT: return "PENDING_REBOOT";
    case SwitchStatus::RECOVERED_REBOOT: return "RECOVERED_PREVIOUS_SWITCH";
    case SwitchStatus::RECOVERY_REQUIRED: return "RECOVERY_REQUIRED";
    case SwitchStatus::REBOOT_REQUIRED: return "REBOOT_REQUIRED";
  }
  return "UNKNOWN";
}
static bool switchStatusReboots(SwitchStatus s) {
  return s == SwitchStatus::PENDING_REBOOT || s == SwitchStatus::RECOVERED_REBOOT ||
         s == SwitchStatus::REBOOT_REQUIRED;
}

// setAgent=false (setup/provision paths): the Agent is dropped on a server
// change and kept otherwise. setAgent=true (maintenance): agentUrl ("" = none)
// becomes the MANUAL Agent, which must be HTTPS on the server's own host.
static SwitchStatus commitServerSwitch(const String& newServer, bool setAgent, const String& agentUrl,
                                       String& error) {
  if (!mfswitch::serverUrlAcceptable(newServer.c_str(), sizeof(SERVER_BASE))) {
    error = "API URL phải là https:// (http:// chỉ cho máy chủ LAN nội bộ)";
    return SwitchStatus::REFUSED;
  }
  if (setAgent && !mfota::manualAgentAllowedForServer(agentUrl.c_str(), newServer.c_str())) {
    error = "OTA Agent phải là HTTPS cùng host với API URL (để trống nếu server tự công bố Agent)";
    return SwitchStatus::REFUSED;
  }
  // #63 review blocker 4: never plan from slots an unfinished switch left
  // half-written. An existing journal is completed first (and the request is
  // NOT applied: RAM still holds the pre-recovery state, so reboot); one that
  // cannot be completed keeps the kiosk fail-closed. A fail-closed runtime
  // without a journal is never "NO_CHANGE": it reboots to reload NVS.
  {
    NvsSwitchStore pendingStore;
    static mfswitch::Journal pending;
    bool present = false;
    if (!pendingStore.readJournal(pending, present)) {
      enterServerSwitchFailClosed("JOURNAL_UNREADABLE");
      error = "Không đọc được nhật ký đổi server; KHÔNG áp dụng yêu cầu này";
      return SwitchStatus::RECOVERY_REQUIRED;
    }
    if (present) {
      const mfswitch::Recovery r = mfswitch::recover(pendingStore, pending);
      Serial.printf("[SWITCH] earlier journal before new request: %s\n", mfswitch::recoveryName(r));
      if (r == mfswitch::Recovery::COMPLETED) {
        enterServerSwitchFailClosed("RECOVERED_PENDING_REBOOT");
        error = "Đã hoàn tất lần đổi server trước đó; kiosk khởi động lại. Yêu cầu này CHƯA áp dụng, gửi lại sau";
        return SwitchStatus::RECOVERED_REBOOT;
      }
      enterServerSwitchFailClosed(mfswitch::recoveryName(r));
      error = "Lần đổi server trước chưa hoàn tất được; kiosk giữ trạng thái an toàn. Yêu cầu này KHÔNG áp dụng";
      return SwitchStatus::RECOVERY_REQUIRED;
    }
    if (serverSwitchFailClosed) {
      error = "Kiosk đang ở trạng thái an toàn sau lần đổi server dở dang; khởi động lại rồi gửi lại";
      return SwitchStatus::REBOOT_REQUIRED;
    }
  }
  // In-flight background work captured the old server's URL/token/Agent.
  if (otaCheckTaskRunning || otaInstallInProgress || catalogJobBusy()) {
    error = "Kiosk đang tải catalog/OTA của server hiện tại; thử lại sau ít giây";
    return SwitchStatus::REFUSED;
  }
  // Unsent business records belong to DATA_ORIGIN: switching anywhere else is
  // refused; switching TO their own server keeps them (and ends a quarantine).
  const bool toDataOrigin = DATA_ORIGIN[0] && mfcred::sameServer(DATA_ORIGIN, newServer.c_str());
  const bool busy = unsentBusinessRecords() && !toDataOrigin;
  mfswitch::CredentialSlots stored;
  readStoredCredentials(stored);
  static mfswitch::Plan plan;
  const mfcred::Switch d = mfswitch::plan(SERVER_BASE, newServer.c_str(), rt.kioskToken, STATION_CODE,
                                          stored, busy, plan);
  Serial.printf("[CRED] server %s -> %s: %s\n", SERVER_BASE, newServer.c_str(), mfcred::switchName(d));
  if (d == mfcred::Switch::REFUSE_QUEUE_BUSY) {
    error = "Còn giao dịch/sự kiện offline chưa gửi cho server hiện tại; đồng bộ xong rồi mới đổi server";
    return SwitchStatus::REFUSED;
  }
  if (d == mfcred::Switch::REFUSE_SPARE_OCCUPIED) {
    error = String("Kiosk đang giữ quyền dự phòng của server ") + stored.altServer +
            "; quay lại server đó trước khi chuyển sang server thứ ba";
    return SwitchStatus::REFUSED;
  }
  const bool migration = d == mfcred::Switch::MIGRATE_TO_HTTPS;
  const bool serverChanges = d != mfcred::Switch::NO_CHANGE;
  const String agent = setAgent ? agentUrl : String("");
  // Agent keys: a maintenance request sets them; a real server change drops
  // the old server's Agent; an https migration keeps the Agent as it is.
  const bool agentChanges = setAgent || (serverChanges && !migration);
  if (!serverChanges && (!setAgent || (agent == OTA_AGENT_BASE &&
      otaAgentSource == (agent.length() ? mfota::AgentSource::MANUAL : mfota::AgentSource::NONE))))
    return SwitchStatus::APPLIED;
  // Migration relabels the data origin only when the data is this server's.
  const bool dataOriginRelabel = migration && (!DATA_ORIGIN[0] || mfcred::sameServer(DATA_ORIGIN, SERVER_BASE));
  static mfswitch::Journal j;
  mfswitch::beginJournal(j, serverChanges ? newServer.c_str() : SERVER_BASE, serverChangeGeneration + 1,
                         serverChanges && !migration && !toDataOrigin);
  bool built = true;
  if (serverChanges) {
    built &= mfswitch::addCredentialEntries(j, plan.target);
    built &= mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "server", newServer.c_str());
    if (!migration) {
      built &= mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "station", plan.station);
      built &= mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "data_origin", newServer.c_str());
    } else if (dataOriginRelabel) {
      built &= mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "data_origin", newServer.c_str());
    }
  }
  if (agentChanges) {
    built &= mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "ota_agent", agent.c_str());
    built &= mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "agent_origin", "");
    built &= mfswitch::addEntry(j, mfswitch::Ns::OTA, mfswitch::Op::PUT_U8, "agent_src",
                                agent.length() ? "3" : "0");  // MANUAL : NONE
  }
  if (!built) { error = "Cấu hình server quá dài"; return SwitchStatus::REFUSED; }
  mfswitch::sealJournal(j);
  NvsSwitchStore store;
  const mfswitch::Outcome o = mfswitch::commit(store, j);
  Serial.printf("[SWITCH] %s gen=%lu purge=%u entries=%u\n", mfswitch::outcomeName(o),
                static_cast<unsigned long>(j.generation), j.purgeLocalData, j.count);
  if (o == mfswitch::Outcome::NOT_COMMITTED) {
    error = "Không ghi được nhật ký đổi server; KHÔNG có gì thay đổi";
    return SwitchStatus::NOT_COMMITTED;
  }
  if (o == mfswitch::Outcome::PENDING_REBOOT) {
    enterServerSwitchFailClosed("PENDING_REBOOT");
    error = "Đã ghi nhật ký đổi server nhưng chưa áp dụng xong; kiosk khởi động lại để hoàn tất";
    return SwitchStatus::PENDING_REBOOT;
  }
  adoptSwitchedRuntime(j, plan, serverChanges, migration, agentChanges, agent.c_str(), dataOriginRelabel);
  return SwitchStatus::APPLIED;
}

// Boot, before any config is read: finish an interrupted switch, or fail closed.
static void recoverServerSwitchAtBoot() {
  NvsSwitchStore store;
  static mfswitch::Journal j;
  const mfswitch::Recovery r = mfswitch::recover(store, j);
  serverSwitchRecoveryState = mfswitch::recoveryName(r);
  if (r == mfswitch::Recovery::COMPLETED) {
    serverChangeGeneration = j.generation;
    Serial.printf("[SWITCH] interrupted switch to %s completed at boot\n", j.server);
  } else if (r == mfswitch::Recovery::FAILED || r == mfswitch::Recovery::CORRUPT) {
    serverSwitchFailClosed = true;
    Serial.printf("[SWITCH] recovery %s: kiosk token not used until maintenance re-applies the server URL\n",
                  serverSwitchRecoveryState);
  }
}

// #63 review blocker 1: firmware before ea192e2 stored public servers as
// http://. Such a kiosk is migrated once, through the same journal as any
// switch, to https on the same host: its credential, station, caches, queues
// and Agent are kept and relabelled. If NVS cannot take it the URL stays
// unacceptable: no token is loaded and the transport gate refuses requests.
static void migrateInsecureServerUrlAtBoot() {
  if (serverSwitchFailClosed || !SERVER_BASE[0] || hasServerConfig()) return;
  char upgraded[sizeof(SERVER_BASE)];
  if (!mfswitch::httpsUpgradeOf(SERVER_BASE, upgraded, sizeof(upgraded))) return;
  String error;
  const SwitchStatus st = commitServerSwitch(String(upgraded), false, String(""), error);
  Serial.printf("[SWITCH] boot https migration -> %s: %s %s\n", upgraded, switchStatusName(st), error.c_str());
  if (switchStatusReboots(st)) { delay(300); ESP.restart(); }
}

static bool stampDataOrigin() {
  Preferences cfg;
  if (!cfg.begin("mesflow_cfg", false)) return false;
  const bool ok = putVerifiedString(cfg, "data_origin", SERVER_BASE);
  cfg.end();
  if (ok) safeCopy(DATA_ORIGIN, sizeof(DATA_ORIGIN), SERVER_BASE);
  return ok;
}

static bool quarantineTelemetryQueue();
static bool purgeCatalogCacheFiles();

// Boot, after LittleFS/offline storage and the pending transaction are loaded.
static void applyDataOriginPolicyAtBoot() {
  if (serverSwitchFailClosed || !hasServerConfig()) return;
  const bool unsent = unsentBusinessRecords();
  const mfswitch::OriginAction action = mfswitch::dataOriginAction(DATA_ORIGIN, SERVER_BASE, unsent);
  switch (action) {
    case mfswitch::OriginAction::KEEP:
      return;
    case mfswitch::OriginAction::STAMP_PURGE_CATALOG:
      // Origin unknown (first boot of this firmware): the catalog is refetched
      // from this server; sessions and the business journal are kept.
      if (purgeCatalogCacheFiles()) stampDataOrigin();
      Serial.println("[ORIGIN] unknown data origin: catalog cache dropped, refetching from this server");
      return;
    case mfswitch::OriginAction::PURGE_ALL:
      if (purgeOriginBoundLocalData() && stampDataOrigin()) {
        Serial.printf("[ORIGIN] local data of %s purged for %s\n", DATA_ORIGIN, SERVER_BASE);
        return;
      }
      [[fallthrough]];
    case mfswitch::OriginAction::QUARANTINE:
      dataOriginQuarantined = true;
      workerCacheCount = 0; operationCacheCount = 0;
      quarantineTelemetryQueue();
      Serial.printf("[ORIGIN] QUARANTINE: local data belongs to %s; never sent to %s\n", DATA_ORIGIN, SERVER_BASE);
      return;
  }
}

static const char* otaAgentBase() {
  // Never falls back to SERVER_BASE: MESFlow is not assumed to host Agent routes.
  return mfota::effectiveAgentBase(OTA_AGENT_BASE, otaAgentSource, SERVER_BASE, OTA_AGENT_ORIGIN);
}

// Instance-scoped Agent URL advertised by this kiosk's own MESFlow in the
// heartbeat response. Adopted only when the heartbeat itself used verified TLS
// (mfota::mayAdoptAdvertisedAgent); empty = keep current value.
static void adoptAdvertisedOtaAgent(const char* advertised) {
  if (!advertised || !advertised[0] || otaCheckTaskRunning || otaInstallInProgress) return;
  if (!mfota::mayAdoptAdvertisedAgent(SERVER_BASE, advertised, sizeof(OTA_AGENT_BASE))) {
    if (strcmp(advertised, OTA_AGENT_BASE) != 0)
      Serial.println("[OTA] Ignored advertised Agent URL: heartbeat was not HTTPS");
    return;
  }
  if (strcmp(advertised, OTA_AGENT_BASE) == 0 && otaAgentSource == mfota::AgentSource::MESFLOW &&
      mfcred::sameServer(OTA_AGENT_ORIGIN, SERVER_BASE)) return;
  // An explicit maintenance choice wins only while it is still valid for this
  // server; a stale MANUAL Agent (other host/port) is replaced (#63 review 2).
  if (otaAgentSource == mfota::AgentSource::MANUAL && OTA_AGENT_BASE[0] &&
      mfota::manualAgentAllowedForServer(OTA_AGENT_BASE, SERVER_BASE)) return;
  // Write order (#63 review): whatever a power cut leaves behind, NO stored
  // Agent -- the old one or the new one -- is ever paired with an origin that
  // did not advertise it:
  //   1. verified removal of agent_origin  -> a MESFLOW Agent is now inert
  //   2. verified agent_src = MESFLOW       -> whatever Agent is stored is inert
  //      (source NONE would make an origin-less Agent effective)
  //   3. ota_agent = advertised             -> still inert (no origin)
  //   4. agent_origin = SERVER_BASE         -> the pair becomes effective
  Preferences cfg;
  if (!cfg.begin("mesflow_cfg", false)) return;
  cfg.remove("agent_origin");
  const bool invalidated = !cfg.isKey("agent_origin");
  cfg.end();
  if (!invalidated) { Serial.println("[OTA] Advertised Agent not adopted: NVS write failed"); return; }
  // From here NVS may already hold an inert pairing: RAM follows it (never ahead).
  OTA_AGENT_ORIGIN[0] = '\0';
  Preferences om;
  const uint8_t mesflowSrc = static_cast<uint8_t>(mfota::AgentSource::MESFLOW);
  bool saved = om.begin("mf_ota", false) && om.putUChar("agent_src", mesflowSrc) == 1 &&
               om.getUChar("agent_src", static_cast<uint8_t>(mesflowSrc ^ 0xFF)) == mesflowSrc;
  om.end();
  if (saved) otaAgentSource = mfota::AgentSource::MESFLOW;
  if (saved && cfg.begin("mesflow_cfg", false)) {
    saved = putVerifiedString(cfg, "ota_agent", advertised) &&
            putVerifiedString(cfg, "agent_origin", SERVER_BASE);
    cfg.end();
  } else {
    saved = false;
  }
  if (!saved) {
    Serial.println("[OTA] Advertised Agent not adopted: NVS write failed (current Agent disabled)");
    return;
  }
  safeCopy(OTA_AGENT_BASE, sizeof(OTA_AGENT_BASE), advertised);
  safeCopy(OTA_AGENT_ORIGIN, sizeof(OTA_AGENT_ORIGIN), SERVER_BASE);
  otaAgentSource = mfota::AgentSource::MESFLOW;
  saveOtaAgentSource();
  lastOtaCheckAt = 0; otaCheckSucceeded = false;
  Serial.printf("[OTA] Agent URL from MESFlow instance: %s\n", OTA_AGENT_BASE);
}

static bool hasServerConfig() {
  return SERVER_BASE[0] != '\0' && validServerBase(String(SERVER_BASE));
}

static String setupPage() {
  String page;
  page.reserve(7500);
  page += F("<!doctype html><html><head><meta charset='utf-8'>");
  page += F("<meta name='viewport' content='width=device-width,initial-scale=1'>");
  page += F("<title>MESFlow Kiosk Setup</title><style>");
  page += F("body{font-family:Arial,sans-serif;background:#eef2f6;margin:0;padding:18px;color:#17202a}");
  page += F(".card{max-width:620px;margin:auto;background:white;border-radius:14px;padding:20px;box-shadow:0 3px 18px #0002}");
  page += F("h1{font-size:24px;margin:0 0 6px}.sub{color:#607080;margin-bottom:18px}");
  page += F("label{display:block;font-weight:700;margin-top:14px}input,select,button{width:100%;box-sizing:border-box;padding:12px;margin-top:6px;border-radius:9px;border:1px solid #7c8995;font-size:16px}");
  page += F("button{background:#1769aa;color:white;border:0;font-weight:700;min-height:44px}.secondary{background:#52616b}.row{display:grid;grid-template-columns:1fr auto;gap:8px}.status{white-space:pre-wrap;background:#f4f6f8;padding:12px;border-radius:9px;margin-top:12px}.hint{font-size:13px;color:#667}");
  page += F("button:focus-visible,input:focus-visible,select:focus-visible{outline:3px solid #103f68;outline-offset:3px}.open-network{display:flex;align-items:center;gap:12px;min-height:44px}.open-network input{width:20px;height:20px;margin:0;padding:0}");
  page += F("</style></head><body><div class='card'><h1>MESFlow Kiosk Setup</h1>");
  page += F("<div class='sub'>Cấu hình Wi-Fi bằng điện thoại. ESP32 AP: ");
  page += htmlEscape(setupApSsid); page += F(" · IP 192.168.4.1</div>");
  // Slot picker: SSID names only (never a password). Slot 1 keeps the legacy
  // primary save; slots 2..8 go to /api/config/slot (password or open required).
  page += F("<label for='slot'>Vị trí Wi-Fi (1 = chính)</label><select id='slot' onchange='pickSlot()'>");
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) {
    page += F("<option value='"); page += String(k + 1); page += F("' data-ssid='");
    page += htmlEscape(wifiSsidBuf(k)); page += F("'>"); page += String(k + 1); page += F(": ");
    page += wifiSsidBuf(k)[0] ? htmlEscape(wifiSsidBuf(k)) : String("(trống)");
    if (wifiSsidBuf(k)[0] && !wifiSlotUsable(k)) page += F(" — chưa có mật khẩu");
    page += F("</option>");
  }
  page += F("</select>");
  page += F("<button type='button' onclick='scanWifi()'>Quét Wi-Fi gần đây</button>");
  page += F("<label for='ssid'>Wi-Fi SSID</label><select id='ssid'><option>");
  page += htmlEscape(WIFI_SSID); page += F("</option></select>");
  page += F("<label for='pass'>Mật khẩu Wi-Fi</label><input id='pass' type='password' autocomplete='new-password'>");
  page += F("<div class='hint'>Vị trí 1: để trống để giữ mật khẩu hiện tại. Vị trí 2-8: nhập mật khẩu (hoặc chọn mạng không mật khẩu). Quay lại giữ nguyên cấu hình.</div>");
  page += F("<label class='open-network'><input id='open' type='checkbox'> Mạng không mật khẩu</label>");
  page += F("<button type='button' onclick='saveCfg()'>Lưu, kiểm tra và khởi động lại</button>");
  page += F("<button type='button' class='secondary' onclick='cancelSetup()'>Quay lại, không lưu</button>");
  page += F("<h2>Cấu hình 4 WiFi Kimex</h2><div class='hint'>Một mật khẩu cho KIMEXVN-OFFICE, KIMEX VN, Kimex - Viet Nam, KIMEX-FACTORY. Các WiFi khác giữ nguyên.</div>");
  page += F("<label for='kpass'>Mật khẩu WiFi Kimex</label><input id='kpass' type='password' autocomplete='new-password'>");
  page += F("<button type='button' onclick='saveKimex()'>Lưu 4 WiFi Kimex và khởi động lại</button>");
  page += F("<div id='status' class='status' role='status'>Sẵn sàng.</div></div><script>");
  page += F("async function saveKimex(){let s=document.getElementById('status'),p=document.getElementById('kpass');s.textContent='Đang lưu...';try{let r=await fetch('/api/config/kimex-group',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({password:p.value})});p.value='';let j=await r.json();s.textContent=j.message}catch(x){s.textContent='Lỗi lưu: '+x}}");
  page += F("async function cancelSetup(){let s=document.getElementById('status');try{let r=await fetch('/api/config/cancel',{method:'POST',headers:{'X-Setup-Cancel':'");
  page += setupCancelNonce;
  page += F("'}});let j=await r.json();s.textContent=j.message}catch(x){s.textContent='Nhấn # trên máy để quay lại.'}}");
  page += F("async function scanWifi(){let s=document.getElementById('status');s.textContent='Đang quét...';try{let r=await fetch('/api/wifi/scan');let j=await r.json();let e=document.getElementById('ssid');e.innerHTML='';j.networks.forEach(n=>{let o=document.createElement('option');o.value=n.ssid;o.textContent=n.ssid+' ('+n.rssi+' dBm)'+(n.secure?' 🔒':'');e.appendChild(o)});s.textContent='Đã tìm thấy '+j.networks.length+' mạng.'}catch(x){s.textContent='Lỗi quét Wi-Fi: '+x}}");
  page += F("function pickSlot(){let o=document.getElementById('slot').selectedOptions[0],e=document.getElementById('ssid');e.innerHTML='';let n=document.createElement('option');n.value=o.dataset.ssid;n.textContent=o.dataset.ssid||'(chọn sau khi quét)';e.appendChild(n)}");
  page += F("async function saveSlot(n,s){let o=document.getElementById('open').checked,b={slot:n,ssid:document.getElementById('ssid').value,password:o?'':document.getElementById('pass').value,open:o};try{let r=await fetch('/api/config/slot',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(b)});let j=await r.json();s.textContent=j.message}catch(x){s.textContent='Lỗi lưu: '+x}}");
  page += F("async function saveCfg(){let s=document.getElementById('status');s.textContent='Đang lưu...';let n=+document.getElementById('slot').value;if(n>1)return saveSlot(n,s);let b={ssid:document.getElementById('ssid').value,password:document.getElementById('open').checked?'':document.getElementById('pass').value,preserve_password:!document.getElementById('open').checked};try{let r=await fetch('/api/config/save',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(b)});let j=await r.json();s.textContent=j.message||JSON.stringify(j)}catch(x){s.textContent='Lỗi lưu: '+x}}");
  page += F("</script></body></html>");
  return page;
}

static void sendSetupRedirect() {
  setupWeb.sendHeader("Location", "http://192.168.4.1/", true);
  setupWeb.send(302, "text/plain", "");
}

static void handleWifiScan() {
  int count = WiFi.scanNetworks(false, true);
  DynamicJsonDocument doc(6144);
  JsonArray networks = doc.createNestedArray("networks");
  for (int i = 0; i < count && i < 30; ++i) {
    if (WiFi.SSID(i).length() == 0) continue;
    JsonObject row = networks.createNestedObject();
    row["ssid"] = WiFi.SSID(i);
    row["rssi"] = WiFi.RSSI(i);
    row["secure"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
  }
  WiFi.scanDelete();
  String body; serializeJson(doc, body);
  setupWeb.send(200, "application/json", body);
}

static bool applyConfigJson(JsonDocument& doc, bool allowWifi, String& error) {
  String ssid = doc["ssid"] | "";
  String password = doc["password"] | "";
  String server = doc["server_url"] | SERVER_BASE;
  // A Wi-Fi-only save on a kiosk whose stored public URL is http:// (older
  // firmware) carries the same-host https migration instead of failing.
  if (!doc.containsKey("server_url") && SERVER_BASE[0] && !hasServerConfig()) {
    char upgraded[sizeof(SERVER_BASE)];
    if (mfswitch::httpsUpgradeOf(SERVER_BASE, upgraded, sizeof(upgraded))) server = upgraded;
  }
  String station = doc["station_code"] | STATION_CODE;
  String device = doc["device_id"] | DEVICE_ID;
  String name = doc["device_name"] | DEVICE_NAME;

  ssid.trim(); server.trim(); station.trim(); device.trim(); name.trim();
  if (allowWifi && ssid.length() == 0) { error = "SSID không được để trống"; return false; }
  if (!validServerBase(server)) { error = "Server URL bắt buộc và phải bắt đầu bằng http:// hoặc https://"; return false; }
  if (station.length() == 0 || station.length() >= sizeof(STATION_CODE)) { error = "Station code không hợp lệ"; return false; }
  if (device.length() == 0 || device.length() >= sizeof(DEVICE_ID)) { error = "Device ID không hợp lệ"; return false; }
  if (name.length() == 0 || name.length() >= sizeof(DEVICE_NAME)) { error = "Tên thiết bị không hợp lệ"; return false; }

  if (allowWifi) {
    copyConfigValue(WIFI_SSID, sizeof(WIFI_SSID), ssid);
    copyConfigValue(WIFI_PASSWORD, sizeof(WIFI_PASSWORD), password);
  }
  // Server change: one journalled switch (credential slots, Agent, local data).
  const SwitchStatus switched = commitServerSwitch(server, false, String(""), error);
  if (switchStatusReboots(switched)) { delay(300); ESP.restart(); }
  if (switched != SwitchStatus::APPLIED) return false;
  bool identityChanged = strcmp(STATION_CODE, station.c_str()) != 0 ||
                         strcmp(DEVICE_ID, device.c_str()) != 0;
  copyConfigValue(SERVER_BASE, sizeof(SERVER_BASE), server);
  copyConfigValue(STATION_CODE, sizeof(STATION_CODE), station);
  copyConfigValue(DEVICE_ID, sizeof(DEVICE_ID), device);
  copyConfigValue(DEVICE_NAME, sizeof(DEVICE_NAME), name);

  const char* suppliedToken = doc["kiosk_token"] | "";
  if (suppliedToken[0]) {
    strlcpy(rt.kioskToken, suppliedToken, sizeof(rt.kioskToken));
    rt.bound = true;
  } else if (identityChanged) {
    rt.kioskToken[0] = '\0';
    rt.bound = false;
  }

  if (!saveDeviceConfig()) { error = "Không ghi được cấu hình vào NVS"; return false; }
  saveCurrentCredential();
  return true;
}

static void handlePhoneSlotSave() {
  DynamicJsonDocument doc(1024);
  DynamicJsonDocument response(256);
  String error;
  bool ok = false;
  if (deserializeJson(doc, setupWeb.arg("plain"))) error = "JSON không hợp lệ";
  else ok = setWifiSlotFromRequest(wifiSlotIndexFromJson(doc["slot"].as<JsonVariantConst>()), doc.containsKey("ssid"),
                                   String(doc["ssid"] | ""), String(doc["password"] | ""),
                                   doc["open"] | false, false, error);
  response["ok"] = ok;
  response["message"] = ok ? "Đã lưu vị trí Wi-Fi. ESP32 sẽ khởi động lại sau 2 giây." : error;
  String body; serializeJson(response, body);
  setupWeb.send(ok ? 200 : 400, "application/json", body);
  if (ok) { delay(1200); ESP.restart(); }
}

static void handlePhoneKimexGroupSave() {
  DynamicJsonDocument doc(512);
  DynamicJsonDocument response(256);
  String error;
  bool ok = false;
  if (deserializeJson(doc, setupWeb.arg("plain"))) error = "JSON không hợp lệ";
  else ok = setFactoryGroupPassword(String(doc["password"] | ""), error);
  response["ok"] = ok;
  response["message"] = ok ? "Đã lưu 4 WiFi Kimex. ESP32 sẽ khởi động lại sau 2 giây." : error;
  String body; serializeJson(response, body);
  setupWeb.send(ok ? 200 : 400, "application/json", body);
  if (ok) { delay(1200); ESP.restart(); }
}

static void handlePhoneConfigSave() {
  DynamicJsonDocument doc(2048);
  DeserializationError parse = deserializeJson(doc, setupWeb.arg("plain"));
  DynamicJsonDocument response(512);
  if (parse) {
    response["ok"] = false; response["message"] = "JSON không hợp lệ";
    String body; serializeJson(response, body); setupWeb.send(400, "application/json", body); return;
  }
  String ssid = doc["ssid"] | "";
  String password = doc["password"] | "";
  ssid.trim();
  // The page never embeds the stored password. Preserve it only when explicitly
  // requested for the same SSID; direct API callers keep the existing semantics.
  if ((doc["preserve_password"] | false) && password.length() == 0 && ssid == WIFI_SSID)
    password = WIFI_PASSWORD;
  String error;
  if (ssid.length() == 0 || ssid.length() >= sizeof(WIFI_SSID) || password.length() >= sizeof(WIFI_PASSWORD)) {
    error = "Thông tin Wi-Fi không hợp lệ";
    response["ok"] = false; response["message"] = error;
    String body; serializeJson(response, body); setupWeb.send(400, "application/json", body); return;
  }
  safeCopy(WIFI_SSID, sizeof(WIFI_SSID), ssid.c_str());
  safeCopy(WIFI_PASSWORD, sizeof(WIFI_PASSWORD), password.c_str());
  // Must use the same "mesflow_cfg" namespace that loadDeviceConfig() reads
  // at boot. This handler used to write into the "mesflow" namespace
  // instead, so the phone setup portal would report success but the SSID
  // never actually took effect after reboot -- ESP fell back to the
  // firmware's built-in dev WiFi every time.
  prefs.begin("mesflow_cfg", false);
  const bool saved = prefs.putString("wifi_ssid", WIFI_SSID) > 0;
  prefs.putString("wifi_pass", WIFI_PASSWORD);
  prefs.end();
  if (!saved) {
    response["ok"] = false; response["message"] = "Không lưu được Wi-Fi";
    String body; serializeJson(response, body); setupWeb.send(500, "application/json", body); return;
  }
  response["ok"] = true;
  response["message"] = "Đã lưu. ESP32 sẽ khởi động lại sau 2 giây.";
  String body; serializeJson(response, body); setupWeb.send(200, "application/json", body);
  delay(1200); ESP.restart();
}

// Only the physically opened AP session can cancel; never accept GET, a stale
// session nonce or a request arriving through the station interface.
static void handlePhoneConfigCancel() {
  if (!setupPortalActive || !setupCancelNonce[0] ||
      setupWeb.client().localIP() != WiFi.softAPIP() ||
      !setupWeb.hasHeader("X-Setup-Cancel") ||
      setupWeb.header("X-Setup-Cancel") != setupCancelNonce) {
    setupWeb.send(403, "application/json", "{\"ok\":false,\"message\":\"Phiên cài đặt không hợp lệ\"}");
    return;
  }
  setupWeb.send(200, "application/json", "{\"ok\":true,\"message\":\"Đã hủy. Máy đang quay lại, không lưu.\"}");
  setupCancelRequested = true;  // stop the server only after this callback unwinds
}

static void redrawSetupEntryOwner() {
  if (recoveryMenuActive) drawRecoveryMenu();
  else if (maintenanceMode) drawMaintenanceScreen();
  else redrawProductionUi();
}

// Never refuse silently: the operator sees why "Cài đặt Wi-Fi" did not open.
static void showSetupEntryRefusal(mfsetup::Entry entry) {
  Serial.printf("[SETUP PORTAL] REFUSED: %s\n", mfsetup::name(entry));
  drawSimple("CHƯA MỞ ĐƯỢC WI-FI", mfsetup::reasonText(entry), "THỬ LẠI SAU", "", C_ERR);
  setupRefusalShownAt = millis() | 1u;
}

static void deferSetupEntry(const char* reason) {
  if (!setupEntryDeferred.active) {
    setupEntryDeferred.begin(millis(), reason);
    Serial.printf("[SETUP PORTAL] WAIT: OTA check in flight; opens when it ends (max %lus) reason=%s\n",
                  static_cast<unsigned long>(mfsetup::WAIT_OTA_CHECK_MAX_MS / 1000UL), reason);
  }
  setupRefusalShownAt = 0;
  drawSimple("ĐANG MỞ CÀI ĐẶT WI-FI", "CHỜ VÀI GIÂY", "", "# HỦY", C_INFO);
}

void startSetupPortal(const char* reason) {
  if (setupPortalActive) return;
  const mfsetup::Entry entry = setupPortalEntryDecision();
  if (entry == mfsetup::Entry::WAIT_OTA_CHECK) { deferSetupEntry(reason); return; }
  if (entry != mfsetup::Entry::ALLOW) { setupEntryDeferred.cancel(); showSetupEntryRefusal(entry); return; }
  portENTER_CRITICAL(&otaSleepMux);
  const bool reserved = otaSleepGate.beginSetup();
  portEXIT_CRITICAL(&otaSleepMux);
  if (!reserved) {
    // Raced with a check that just reserved the gate: wait for it as well.
    if (otaCheckTaskRunning) { deferSetupEntry(reason); return; }
    setupEntryDeferred.cancel();
    showSetupEntryRefusal(mfsetup::Entry::REFUSE_OTA_INSTALL);
    return;
  }
  setupEntryDeferred.cancel();
  setupRefusalShownAt = 0;
  Serial.printf("[SETUP PORTAL] OPEN reason=%s\n", reason);
  setupPortalActive = true;
  setupResumePending = false;
  setupCancelRequested = false;
  setupKeyReleaseRequired = setupTouchReleaseRequired = true;
  setupTouchTracking = false;
  wifiSetupHoldActive = wifiSetupHoldTriggered = false;
  wifiSetupHoldStartedAt = 0;
  recoveryMenuActive = recoveryInfoActive = false;
  qrDiagScreen.close();
  maintenanceWeb.stop(); maintenanceWebActive = false;
  maintenanceMode = maintenanceEnteredDuringBoot = false;
  provisionWeb.stop(); discoveryUdp.stop();
  if (mdnsReady) { MDNS.end(); mdnsReady = false; }
  lanProvisionActive = false;
  rt.online = false; otaLinkReady = false;
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(true, false);
  delay(200);
  WiFi.mode(WIFI_AP_STA);
  snprintf(setupApSsid, sizeof(setupApSsid), "MESFlow-Setup-%s", chipSuffix().substring(4).c_str());
  snprintf(setupCancelNonce, sizeof(setupCancelNonce), "%08lx%08lx%08lx%08lx",
           (unsigned long)esp_random(), (unsigned long)esp_random(),
           (unsigned long)esp_random(), (unsigned long)esp_random());
  WiFi.softAP(setupApSsid, SETUP_AP_PASSWORD);
  captiveDns.start(DNS_PORT, "*", WiFi.softAPIP());

  static bool routesRegistered = false;
  if (!routesRegistered) {
    const char* headers[] = {"X-Setup-Cancel"};
    setupWeb.collectHeaders(headers, 1);
    setupWeb.on("/", HTTP_GET, [](){
      setupWeb.sendHeader("Cache-Control", "no-store");
      setupWeb.send(200, "text/html; charset=utf-8", setupPage());
    });
    setupWeb.on("/api/wifi/scan", HTTP_GET, handleWifiScan);
    setupWeb.on("/api/config/save", HTTP_POST, handlePhoneConfigSave);
    setupWeb.on("/api/config/slot", HTTP_POST, handlePhoneSlotSave);
    setupWeb.on("/api/config/kimex-group", HTTP_POST, handlePhoneKimexGroupSave);
    setupWeb.on("/api/config/cancel", HTTP_POST, handlePhoneConfigCancel);
    setupWeb.on("/generate_204", HTTP_ANY, sendSetupRedirect);
    setupWeb.on("/hotspot-detect.html", HTTP_ANY, sendSetupRedirect);
    setupWeb.on("/connecttest.txt", HTTP_ANY, sendSetupRedirect);
    setupWeb.onNotFound(sendSetupRedirect);
    routesRegistered = true;
  }
  setupWeb.begin();

  // Protected AP; its access key is shown only on this local screen.
  char setupKeyLine[40];
  snprintf(setupKeyLine, sizeof(setupKeyLine), "MK: %s", SETUP_AP_PASSWORD);
  drawSimple("CÀI ĐẶT WI-FI", setupApSsid, setupKeyLine, "MỞ 192.168.4.1", C_INFO);
  tft.fillRoundRect(SETUP_BACK_X, SETUP_BACK_Y, SETUP_BACK_W, SETUP_BACK_H, 6, C_PANEL);
  tft.drawRoundRect(SETUP_BACK_X, SETUP_BACK_Y, SETUP_BACK_W, SETUP_BACK_H, 6, C_TEXT);
  drawCenteredTextFit("#: Quay lại", SETUP_BACK_X, SETUP_BACK_Y, SETUP_BACK_W,
                      SETUP_BACK_H, FONT_SECTION, FONT_SECTION - 1, 1, C_TEXT, true);
  Serial.printf("[SETUP PORTAL] reason=%s\n", reason ? reason : "");
}

// LAN provisioning changes Wi-Fi/server config, so it needs physical presence:
// only while the kiosk is in maintenance (USB `maintenance confirm` / keypad).
// Pre-5.6.6 published the token in /api/device/info and the UDP discovery
// broadcast at all times, so anyone on the LAN could reconfigure a kiosk.
static bool provisionAuthorized() {
  return maintenanceMode && provisionWeb.hasHeader("X-Provision-Token") &&
         provisionWeb.header("X-Provision-Token").equalsIgnoreCase(provisionToken);
}

static void sendDeviceInfo(WebServer& web) {
  DynamicJsonDocument doc(1536);
  doc["type"] = "mesflow_kiosk";
  const uint32_t number = effectiveDisplayNumber();
  if (number) doc["display_number"] = number;
  doc["device_id"] = DEVICE_ID;
  doc["device_uuid"] = DEVICE_UUID;
  doc["device_name"] = DEVICE_NAME;
  doc["station_code"] = STATION_CODE;
  doc["firmware"] = APP_VERSION;
  doc["mac"] = WiFi.macAddress();
  doc["ip"] = WiFi.localIP().toString();
  doc["rssi"] = WiFi.RSSI();
  doc["server_url"] = SERVER_BASE;
  doc["configured"] = rt.bound;
  doc["pending_offline_events"] = countPendingOfflineEvents();
  doc["maintenance"] = maintenanceMode;
  if (maintenanceMode) doc["provision_token"] = provisionToken;  // only with physical presence
  String body; serializeJson(doc, body);
  web.send(200, "application/json", body);
}

static void handleLanProvision() {
  DynamicJsonDocument response(768);
  if (!provisionAuthorized()) {
    response["ok"] = false; response["message"] = "Provision token không hợp lệ";
    String body; serializeJson(response, body); provisionWeb.send(403, "application/json", body); return;
  }
  DynamicJsonDocument doc(2048);
  DeserializationError parse = deserializeJson(doc, provisionWeb.arg("plain"));
  if (parse) {
    response["ok"] = false; response["message"] = "JSON không hợp lệ";
    String body; serializeJson(response, body); provisionWeb.send(400, "application/json", body); return;
  }
  String error;
  if (!applyConfigJson(doc, false, error)) {
    response["ok"] = false; response["message"] = error;
    String body; serializeJson(response, body); provisionWeb.send(400, "application/json", body); return;
  }
  response["ok"] = true;
  response["device_id"] = DEVICE_ID;
  response["restart_required"] = true;
  response["message"] = "Đã lưu cấu hình từ MESFlow server";
  String body; serializeJson(response, body); provisionWeb.send(200, "application/json", body);
  delay(800); ESP.restart();
}


// Forward declarations for commands implemented later in this translation unit.
static void clearNamespace(const char* name);
static void forceSetupOnNextBoot();
static void consoleClearToken();
static void consoleClearCache();
static void consoleClearOffline();
bool bindKiosk();
bool sendHeartbeat();
bool syncPendingTransaction(bool userInitiated);

static String maskedToken(const char* token) {
  if (!token || !token[0]) return "EMPTY";
  String t(token);
  if (t.length() <= 8) return "STORED";
  return t.substring(0, 4) + "..." + t.substring(t.length() - 4);
}

// Short human-readable esp_reset_reason(). The raw enum int alone is not
// something anyone reads off a photo correctly under floor conditions.
static const char* resetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:   return "POWERON";     // cold power-up / power cut
    case ESP_RST_EXT:       return "EXT-PIN";
    case ESP_RST_SW:        return "SW";          // our own ESP.restart()
    case ESP_RST_PANIC:     return "PANIC";       // crash (exception/abort)
    case ESP_RST_INT_WDT:   return "INT-WDT";
    case ESP_RST_TASK_WDT:  return "TASK-WDT";    // setup()'s 40s safety net fired
    case ESP_RST_WDT:       return "OTHER-WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";    // supply sagged (scanner LED / WiFi TX spike)
    case ESP_RST_SDIO:      return "SDIO";
    default:                return "UNKNOWN";
  }
}

static String buildRemoteStatusText() {
  String out;
  out.reserve(1600);
  out += "================ MESFLOW STATUS ================\n";
  out += "Firmware : " + String(APP_VERSION) + "\n";
  // See the FORENSICS block near wifiDropCount: this is the evidence that
  // separates "the device rebooted" from "the scan just failed", and if it
  // did reboot, why.
  out += "Reset    : " + String(resetReasonName(bootResetReason)) + " (" + String((int)bootResetReason) + ")\n";
  out += "Uptime   : " + String((millis() - bootAtMs) / 1000UL) + " s\n";
  out += "WiFi drop: " + String(wifiDropCount) + " since boot; longest=" + String(longestWifiOutageMs / 1000UL) + " s";
  if (lastWifiDropAt) {
    out += "; last drop " + String((millis() - lastWifiDropAt) / 1000UL) + " s ago";
    if (lastWifiRecoveredAt >= lastWifiDropAt)
      out += ", recovered after " + String((lastWifiRecoveredAt - lastWifiDropAt) / 1000UL) + " s";
    else out += ", STILL DOWN";
  }
  out += "\n";
  out += "Device   : " + String(DEVICE_ID) + " (" + String(DEVICE_NAME) + ")\n";
  out += "Station  : " + String(STATION_CODE) + "\n";
  out += "Server   : " + String(rt.online ? "ONLINE" : "OFFLINE") + "\n";
  out += "ServerURL: " + String(SERVER_BASE[0] ? SERVER_BASE : "<NOT SET>") + "\n";
  out += "Identity: " + String(DEVICE_UUID[0] ? DEVICE_UUID : "<MISSING>") + "\n";
  out += "WiFi     : " + String(WiFi.status() == WL_CONNECTED ? "CONNECTED" : "DISCONNECTED") + "\n";
  out += "SSID     : " + String(WIFI_SSID[0] ? WIFI_SSID : "<NOT SET>") + "\n";
  if (WiFi.status() == WL_CONNECTED) {
    out += "IP       : " + WiFi.localIP().toString() + "\n";
    out += "RSSI     : " + String(WiFi.RSSI()) + " dBm\n";
  }
  out += "Bound    : " + String(rt.bound ? "YES" : "NO") + "\n";
  if (enrollmentPending) out += "Enroll   : PENDING code=" + String(enrollmentCode) + "\n";
  if (bindBlock != mfbind::Block::NONE) out += "BindBlock: " + String(mfbind::name(bindBlock)) + "\n";
  out += "Online   : " + String(rt.online ? "YES" : "NO") + "\n";
  out += "Token    : " + maskedToken(rt.kioskToken) + "\n";
  out += "UI state : " + String(stateName(uiState)) + "\n";
  out += "HTTP     : " + String(rt.lastHttpStatus) + "\n";
  out += "Last err : " + String(rt.lastError[0] ? rt.lastError : "<none>") + "\n";
  out += "Pending  : " + String(hasPendingTransaction() ? "YES" : "NO") + "\n";
  out += "Touch    : " + String(touchAvailable ? "READY" : "NOT FOUND") + "\n";
  if (keypadAvailable) {
    out += "Keypad   : PCF8574T " + String(keypadMappingReady ? "READY" : "NEEDS CALIBRATION") +
           " @ 0x" + String(keypadAddress, HEX) + "\n";
  } else out += "Keypad   : NOT FOUND\n";
  out += "Scanner  : baud=" + String(scannerBaud) + " bytes=" + String(scannerByteCount) + "\n";
  out += "Queue    : " + String(countPendingOfflineEvents()) + "\n";
  out += "OfflineQ : " + String(countPendingOfflineEvents()) + "\n";
  out += "Cache    : workers=" + String(workerCacheCount) + " operations=" + String(operationCacheCount) + " sessions=" + String(offlineSessionCount) + "\n";
  out += "LittleFS : " + String(fsReady ? "READY" : "NOT READY") + "\n";
  out += "Heap     : " + String(ESP.getFreeHeap()) + " free; largest=" + String(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)) + "\n";
  out += "PSRAM    : total=" + String(ESP.getPsramSize()) + " free=" + String(ESP.getFreePsram()) + " buffers=" + String(offlineBuffersReady ? "READY" : "DISABLED") + "\n";
  out += "Uptime   : " + String(millis() / 1000UL) + " sec\n";
  out += "================================================\n";
  return out;
}

static String remoteHelpText() {
  return String(
    "help | ?                 : danh sach lenh\n"
    "status | diag            : trang thai va chan doan\n"
    "config                    : cau hinh da che mat khau/token\n"
    "logs                      : log chan doan gan nhat\n"
    "bind                      : bind kiosk lai\n"
    "heartbeat                 : gui heartbeat ngay\n"
    "retry | dongbo            : thu dong bo pending transaction\n"
    "reset | r                 : ve man hinh READY\n"
    "touch-test                : mo man hinh test cam ung\n"
    "keypad-calibrate CONFIRM  : hieu chinh lai keypad ngay, khong reboot\n"
    "keypad-test CONFIRM      : test I2C, phim, nhap so, chuyen man hinh\n"
    "keypad-test next         : chuyen man hinh test (web)\n"
    "keypad-test grid         : luoi 3x4, giu * 2s de thoat\n"
    "keypad-test stop         : thoat test, ve READY\n"
    "scan <QR/so>              : gia lap may quet hoac ban phim\n"
    "test-data                 : xem QR da cache tren ESP\n"
    "clear-token CONFIRM       : xoa kiosk token\n"
    "clear-cache CONFIRM       : xoa worker/operation cache\n"
    "clear-offline CONFIRM     : xoa queue offline (nguy hiem)\n"
    "setup CONFIRM             : mo Setup Portal\n"
    "reboot CONFIRM            : khoi dong lai\n"
    "factory-reset CONFIRM     : xoa config/runtime + LittleFS; GIU identity\n"
  );
}

static String executeRemoteCommand(String line, bool& delayedReboot, bool& openSetup) {
  delayedReboot = false;
  openSetup = false;
  line.trim();
  String cmd = line;
  cmd.toLowerCase();
  remoteLogf("WEB command: %s", cmd.c_str());
#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  if (cmd.startsWith("keypad") || cmd.startsWith("test-keypad") || cmd.startsWith("calibrate-keypad"))
    return "Keypad DISABLED: JC peripheral wiring is unverified.\n";
  if (cmd == "touch-test" || cmd == "touch")
    return "Touch DISABLED: JC peripheral wiring is unverified.\n";
#endif

  if (cmd == "help" || cmd == "?") return remoteHelpText();
  if (cmd == "status" || cmd == "diag") return buildRemoteStatusText();
  if (cmd == "logs") return remoteLogsText();
  if (cmd == "config" || cmd == "show-config") {
    return "SSID=" + String(WIFI_SSID[0] ? WIFI_SSID : "<NOT SET>") +
           "\nserver=" + String(SERVER_BASE) +
           "\ndevice=" + String(DEVICE_ID) +
           "\nname=" + String(DEVICE_NAME) +
           "\nstation=" + String(STATION_CODE) +
           "\npassword=********\ntoken=" + maskedToken(rt.kioskToken) + "\n";
  }
  if (cmd == "test-data") {
    String out = "WORKERS (cache):\n";
    for (uint16_t i = 0; i < workerCacheCount && i < 40; ++i) {
      out += String(i + 1) + ". " + workerCache[i].qr + " | " + workerCache[i].code + " | " + workerCache[i].name + "\n";
    }
    if (!workerCacheCount) out += "<chua co cache - co the nhap QR thu cong>\n";
    out += "OPERATIONS (cache):\n";
    for (uint16_t i = 0; i < operationCacheCount && i < 80; ++i) {
      out += String(i + 1) + ". " + operationCache[i].qr + " | " + operationCache[i].name + " | PO=" + operationCache[i].po + "\n";
    }
    if (!operationCacheCount) out += "<chua co cache - co the nhap QR thu cong>\n";
    return out;
  }
  if (cmd.startsWith("scan ")) {
    String payload = line.substring(5);
    payload.trim();
    if (!payload.length()) return "Thieu QR/so. Vi du: scan WF|EMP|E001\n";
    const mfls::Summary summary = mfls::summarize(
        reinterpret_cast<const uint8_t*>(payload.c_str()), payload.length(), SCANNER_FRAME_MAX);
    remoteLogf("VIRTUAL SCAN source=USB_VIRTUAL kind=%s bytes=%u",
               mfls::kindName(summary.kind), static_cast<unsigned>(payload.length()));
    lastInputWasVirtual = true;
    lastInputWasKeypad = false;
    handleSerialLine(payload);
    return String("Da gui input USB_VIRTUAL (bytes=") + String(payload.length()) +
           ", type=" + mfls::kindName(summary.kind) + "); payload da an.\n" + buildRemoteStatusText();
  }
  if (cmd == "touch-test" || cmd == "touch") { setUi(UiState::TOUCH_TEST); return "Da mo man hinh test cam ung.\n"; }
  if (cmd.startsWith("scanner-baud")) return cmd.length() > 13 ? applyScannerBaudCommand(cmd.substring(13)) : String("scanner-baud = ") + String(scannerBaud) + "\n";
  if (cmd == "keypad-test confirm" || cmd == "test-keypad confirm") {
    return startKeypadTestMode()
        ? "Da mo che do TEST BAN PHIM tren LCD. Khi chua co mapping, bam phim de xem cap chan raw. Hieu chinh tren web truoc khi nhap so.\n"
        : "Tu choi: chi test khi READY, PCF8574T co ket noi, khong co giao dich dang cho.\n";
  }
  if (cmd == "keypad-test stop" || cmd == "test-keypad stop") {
    stopKeypadTestMode();
    return "Da thoat TEST BAN PHIM, kiosk ve READY.\n";
  }
  if (cmd == "keypad-test grid" || cmd == "test-keypad grid") {
    return startKeypadGridTest("WEB")
        ? "Da mo TEST LUOI PHIM 3x4 tren LCD; giu * 2 giay de thoat.\n"
        : "Tu choi: can READY, keypad da hieu chinh, khong co giao dich dang cho.\n";
  }
  if (cmd == "keypad-test next" && keypadTestActive) {
    keypadTestPage = (keypadTestPage + 1) % 4;
    drawKeypadTestMode();
    return "Chuyen man hinh test.\n";
  }
  if (cmd == "keypad-calibrate confirm" || cmd == "calibrate-keypad confirm") {
    if (keypadTestActive) stopKeypadTestMode();
    if (!requestRuntimeKeypadCalibration("WEB")) {
      return "Khong the hieu chinh luc nay. Dua kiosk ve READY, dam bao khong co giao dich dang cho va thu lai.\n";
    }
    return "Da nhan lenh. Man hinh kiosk se hieu chinh keypad ngay, khong reboot.\n";
  }
  if (cmd == "bind") return String("bind => ") + (bindKiosk() ? "OK\n" : "FAIL\n") + buildRemoteStatusText();
  if (cmd == "heartbeat") return String("heartbeat => ") + (sendHeartbeat() ? "OK\n" : "FAIL\n") + buildRemoteStatusText();
  if (cmd == "retry" || cmd == "dongbo") {
    if (!hasPendingTransaction()) return "Khong co pending transaction.\n";
    bool ok = syncPendingTransaction(true);
    return String("retry => ") + (ok ? "OK\n" : "FAIL\n") + buildRemoteStatusText();
  }
  if (cmd == "reset" || cmd == "r") {
    clearRuntimeSelection(); demoGoodQty = 0; demoReworkQty = 0; demoDefectQty = 0; rt.lastError[0] = '\0'; setUi(UiState::READY);
    return "Da dua kiosk ve READY.\n";
  }
  if (cmd == "clear-token confirm") { consoleClearToken(); return "Da xoa kiosk token.\n"; }
  if (cmd == "clear-cache confirm") { consoleClearCache(); return "Da xoa cache.\n"; }
  if (cmd == "clear-offline confirm") { consoleClearOffline(); return "Da xoa queue va offline sessions.\n"; }
  if (cmd == "reboot confirm" || cmd == "restart confirm") { delayedReboot = true; return "ESP32 se reboot sau khi gui response.\n"; }
  if (cmd == "factory-reset confirm") {
    clearNamespace("mesflow_cfg"); clearNamespace("mesflow");
    if (LittleFS.begin(true)) LittleFS.format();
    forceSetupOnNextBoot(); delayedReboot = true;
    return "Factory reset da thuc hien. ESP32 se reboot vao Setup Portal.\n";
  }
  return "Lenh khong hop le hoac thieu CONFIRM. Go help de xem danh sach.\n";
}

static String formatUptime(uint32_t seconds) {
  uint32_t days = seconds / 86400UL; seconds %= 86400UL;
  uint32_t hours = seconds / 3600UL; seconds %= 3600UL;
  uint32_t minutes = seconds / 60UL; seconds %= 60UL;
  char buf[48];
  snprintf(buf, sizeof(buf), "%lud %02lu:%02lu:%02lu",
           static_cast<unsigned long>(days), static_cast<unsigned long>(hours),
           static_cast<unsigned long>(minutes), static_cast<unsigned long>(seconds));
  return String(buf);
}

static void handleDeviceHealthApi() {
  DynamicJsonDocument doc(5120);
  const bool wifiOk = WiFi.status() == WL_CONNECTED;
  const uint32_t now = millis();
  const uint32_t heapTotal = ESP.getHeapSize();
  const uint32_t heapFree = ESP.getFreeHeap();
  const uint32_t psramTotal = ESP.getPsramSize();
  const uint32_t psramFree = ESP.getFreePsram();
  size_t fsTotal = 0, fsUsed = 0;
  if (fsReady) { fsTotal = LittleFS.totalBytes(); fsUsed = LittleFS.usedBytes(); }

  doc["ok"] = true;
  doc["updated_ms"] = now;
  JsonObject device = doc.createNestedObject("device");
  device["firmware"] = APP_VERSION;
  device["firmware_version"] = FW_VERSION;
  device["firmware_build"] = FW_BUILD_ID;
  device["usb_provision_protocol"] = USB_PROVISION_PROTOCOL;
  device["hardware_model"] = HW_MODEL;
  device["model"] = "ESP32-S3 N16R8";
  device["device_id"] = DEVICE_ID;
  device["device_name"] = DEVICE_NAME;
  device["station"] = STATION_CODE;
  device["uptime_seconds"] = now / 1000UL;
  device["uptime"] = formatUptime(now / 1000UL);
  device["reset_reason"] = resetReasonName(bootResetReason);
  device["boot_count"] = kioskBootCount;
  device["abnormal_reset_streak"] = abnormalBootStreak;
  device["safe_mode"] = safeDegradedMode;
  device["safe_mode_reason"] = safeDegradedMode ? safeModeReason : "";

  JsonObject cpu = doc.createNestedObject("cpu");
  cpu["frequency_mhz"] = ESP.getCpuFreqMHz();
  cpu["temperature_c"] = temperatureRead();
  cpu["load_supported"] = false;
  cpu["note"] = "CPU load is not estimated to avoid misleading values";

  JsonObject memory = doc.createNestedObject("memory");
  memory["heap_total"] = heapTotal;
  memory["heap_free"] = heapFree;
  memory["heap_min_free"] = ESP.getMinFreeHeap();
  memory["heap_largest_block"] = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  memory["psram_total"] = psramTotal;
  memory["psram_free"] = psramFree;
  memory["background_deferred"] = backgroundMemoryGuard.deferred();
  memory["low_memory_deferrals"] = lowMemoryDeferrals;

  JsonObject storage = doc.createNestedObject("storage");
  storage["flash_size"] = ESP.getFlashChipSize();
  storage["littlefs_ready"] = fsReady;
  storage["littlefs_total"] = fsTotal;
  storage["littlefs_used"] = fsUsed;
  storage["littlefs_free"] = fsTotal >= fsUsed ? fsTotal - fsUsed : 0;

  JsonObject network = doc.createNestedObject("network");
  network["wifi_connected"] = wifiOk;
  network["ssid"] = wifiOk ? WiFi.SSID() : String(WIFI_SSID);
  network["rssi"] = wifiOk ? WiFi.RSSI() : -127;
  network["ip"] = wifiOk ? WiFi.localIP().toString() : "0.0.0.0";
  network["gateway"] = wifiOk ? WiFi.gatewayIP().toString() : "0.0.0.0";
  network["dns"] = wifiOk ? WiFi.dnsIP().toString() : "0.0.0.0";
  network["mac"] = WiFi.macAddress();
  network["server_url"] = SERVER_BASE;
  network["data_origin"] = DATA_ORIGIN;
  network["data_origin_quarantined"] = dataOriginQuarantined;
  network["server_switch_recovery"] = serverSwitchRecoveryState;
  network["server_switch_fail_closed"] = serverSwitchFailClosed;
  network["ota_agent_origin"] = OTA_AGENT_ORIGIN;
  network["server_online"] = rt.online;
  network["last_http_status"] = rt.lastHttpStatus;
  NetworkPhaseRecord phaseRecord{};
  const bool phaseValid = readNetworkPhase(phaseRecord);
  network["last_network_phase"] = phaseValid ? networkPhaseName(phaseRecord.phase) : "UNAVAILABLE";
  network["last_network_request"] = phaseValid ? networkRequestName(phaseRecord.request) : "UNAVAILABLE";
  network["network_phase_age_ms"] = phaseValid ? now - phaseRecord.atMs : 0;
  network["previous_boot_network_phase"] = previousBootNetworkPhaseValid
      ? networkPhaseName(previousBootNetworkPhase.phase) : "UNAVAILABLE";
  network["previous_boot_network_request"] = previousBootNetworkPhaseValid
      ? networkRequestName(previousBootNetworkPhase.request) : "UNAVAILABLE";
  network["dns_worker_ready"] = dnsWorkerTask != nullptr;
  network["dns_worker_busy"] = dnsWorkerIsBusy();
  uint32_t dnsLastMs = 0;
  portENTER_CRITICAL(&httpMetricsMux); dnsLastMs = dnsLastResolveDurationMs; portEXIT_CRITICAL(&httpMetricsMux);
  network["dns_last_resolve_ms"] = dnsLastMs;
  network["dns_worker_stack_high_water_bytes"] = dnsWorkerTask ? uxTaskGetStackHighWaterMark(dnsWorkerTask) : 0;
  uint32_t httpLastMs = 0, httpMaxMs = 0;
  portENTER_CRITICAL(&httpMetricsMux);
  httpLastMs = httpLastRequestDurationMs; httpMaxMs = httpMaxRequestDurationMs;
  portEXIT_CRITICAL(&httpMetricsMux);
  network["http_last_request_ms"] = httpLastMs;
  network["http_max_request_ms"] = httpMaxMs;
  const bool businessSyncPending = hasPendingTransaction() || countPendingOfflineEvents() > 0;
  const bool heartbeatFresh = lastHeartbeatTransportOk && lastHeartbeatSuccessAt &&
      now - lastHeartbeatSuccessAt <= 2UL * HEARTBEAT_MS;
  const mflink::HealthStatus linkHealth = mflink::classifyHealth(
      wifiOk, safeDegradedMode, businessSyncPending, heartbeatFresh, rt.online);
  network["server_online"] = linkHealth.serverOnline;
  network["heartbeat_last_http_status"] = lastHeartbeatHttpStatus;
  network["heartbeat_last_attempt_age_ms"] = lastHeartbeatAt ? now - lastHeartbeatAt : 0;
  network["heartbeat_last_success_age_ms"] = lastHeartbeatSuccessAt ? now - lastHeartbeatSuccessAt : 0;
  network["heartbeat_transport_reachable"] = linkHealth.transportReachable;
  network["transport_state"] = !wifiOk ? "WIFI_DOWN" :
      (heartbeatFresh ? "API_REACHABLE" : (lastHeartbeatAt ? "API_UNREACHABLE" : "UNKNOWN"));
  network["operational_status"] = mflink::operationalStatusName(linkHealth.operational);

  JsonObject hardware = doc.createNestedObject("hardware");
  hardware["lcd"] = "ILI9341 READY";
  hardware["touch"] = touchAvailable ? "FT6336G READY" : "NOT FOUND";
  hardware["keypad"] = !keypadAvailable ? "NOT FOUND" :
      (keypadCalibrationInProgress ? "PCF8574T CALIBRATING" :
       (keypadMappingReady ? "PCF8574T READY" : "PCF8574T NEEDS CALIBRATION"));
  hardware["keypad_address"] = keypadAddress;
  hardware["keypad_calibrated"] = keypadMappingReady;
  hardware["keypad_test_active"] = keypadTestActive;
  hardware["keypad_test_page"] = keypadTestPage;
  hardware["keypad_test_presses"] = keypadTestPressCount;
  hardware["keypad_test_raw_pair"] = keypadTestRawPair;
  hardware["keypad_test_digits"] = keypadTestDigits;
  hardware["keypad_test_last_key"] = String(keypadTestLastKey);
  hardware["keypad_test_scan_us"] = keypadTestScanLastUs;
  hardware["keypad_test_scan_max_us"] = keypadTestScanMaxUs;
  hardware["keypad_test_draw_us"] = keypadTestDrawLastUs;
  hardware["keypad_test_draw_max_us"] = keypadTestDrawMaxUs;
  hardware["keypad_test_loop_gap_max_ms"] = keypadTestLoopMaxGapMs;
  hardware["scanner_uart_configured"] = true;
  hardware["scanner_status"] = "UART1: RX GPIO44, TX disabled, " + String(scannerBaud) + " 8N1";
  hardware["usb_serial_status"] = "READY";
  hardware["last_input_source"] = lastInputAtMs == 0 ? "NONE" :
      (lastInputWasVirtual ? "WEB VIRTUAL" : (lastInputWasKeypad ? "I2C KEYPAD" : "SERIAL/SCANNER"));
  hardware["last_input_age_ms"] = lastInputAtMs == 0 ? 0 : now - lastInputAtMs;
  hardware["input_event_count"] = inputEventCount;
  hardware["last_input_preview"] = lastInputPreview;
  hardware["scanner_window_enabled"] = scannerRest.enabled;
  hardware["scanner_suppressed"] = scannerSuppressed;
  hardware["scanner_clock_valid"] = scannerRestClockValid;
  hardware["scanner_byte_count"] = scannerByteCount;
  hardware["scanner_last_byte_age_ms"] = scannerLastByteAt ? now - scannerLastByteAt : 0;
  hardware["scanner_frame_count"] = scannerFrameCount;
  hardware["scanner_suppressed_byte_count"] = scannerSuppressedByteCount;
  hardware["scanner_baud_mode"] = scannerUartPolicy.manual ? "MANUAL_FIXED" : "AUTO";
  hardware["scanner_baud_confirmed"] = scannerUartPolicy.confirmed;
  hardware["scanner_baud_proven"] = scannerUartPolicy.proven;
  hardware["scanner_uart_error_events"] = scannerUartPolicy.errorEvents;
  hardware["scanner_uart_line_error_events"] = scannerUartPolicy.lineEvents;
  hardware["scanner_uart_overflow_events"] = scannerUartPolicy.overflowEvents;
  hardware["scanner_uart_zero_byte_error_events"] = scannerUartPolicy.zeroByteErrorEvents;
  hardware["scanner_uart_error_observations"] = scannerUartPolicy.observations;
  hardware["scanner_uart_error_streak"] = scannerUartPolicy.streak;
  hardware["scanner_uart_recoveries"] = scannerUartPolicy.recoveries;
  hardware["last_scan_kind"] = mfls::kindName(lastScan.summary.kind);
  hardware["last_scan_source"] = lastScan.count ? mfls::sourceName(lastScan.source) : "NONE";
  hardware["last_scan_result"] = scannerSuppressed ? "REST_SUPPRESSED" : mfls::resultName(lastScan.result);
  hardware["last_scan_preview"] = lastScan.count ? lastScan.summary.preview : "";
  hardware["last_scan_bytes"] = lastScan.frameBytes;
  hardware["last_scan_count"] = lastScan.count;
  hardware["last_scan_age_ms"] = lastScan.count ? now - lastScan.atMs : 0;
  hardware["last_scan_lookup_ms"] = lastScan.lookupMs;
  hardware["last_scan_elapsed_ms"] = lastScan.elapsedMs;
  hardware["last_scan_http_status"] = lastScan.httpStatus;
  hardware["last_scan_frame_error"] = lastScan.result == mfls::Result::FRAME_ERROR;
  hardware["free_heap"] = heapFree;
  hardware["min_free_heap"] = ESP.getMinFreeHeap();
  hardware["largest_free_block"] = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  hardware["main_task_stack_high_water_bytes"] = uxTaskGetStackHighWaterMark(nullptr);
  hardware["psram_total"] = psramTotal;
  hardware["psram_free"] = psramFree;
  hardware["littlefs_total_bytes"] = fsTotal;
  hardware["littlefs_used_bytes"] = fsUsed;
  hardware["littlefs_free_bytes"] = fsTotal >= fsUsed ? fsTotal - fsUsed : 0;
  hardware["telemetry_queue_count"] = actionQueueCount();
  hardware["telemetry_dropped_count"] = actionQueueDropped;
  hardware["background_memory_deferred"] = backgroundMemoryGuard.deferred();
  hardware["low_memory_deferrals"] = lowMemoryDeferrals;
  hardware["offline_ack_records"] = countTerminalOfflineRecords();
  hardware["offline_oldest_age_seconds"] = oldestPendingOfflineAgeSeconds();
  hardware["offline_sync_attempts"] = offlineSyncAttempts;
  hardware["offline_sync_http_status"] = lastOfflineSyncHttpStatus;
  hardware["offline_sync_result"] = lastOfflineSyncResult;
  hardware["offline_sync_retries"] = offlineSyncFailures;
  hardware["offline_last_ack_epoch"] = lastOfflineAckAtEpoch;
  hardware["loop_alive_age_ms"] = now - lastLoopAliveAt;
  hardware["main_loop_gap_max_ms"] = maxMainLoopGapMs;
  hardware["background_last_work"] = mfbackground::name(backgroundTurn.lastWork());
  hardware["background_last_ms"] = backgroundTurn.lastMs();
  hardware["background_max_work"] = mfbackground::name(backgroundTurn.maxWork());
  hardware["background_max_ms"] = backgroundTurn.maxMs();
  hardware["background_dispatch_count"] = backgroundTurn.dispatchCount();
  hardware["background_over_100ms_count"] = backgroundTurn.slowCount();

  JsonObject mes = doc.createNestedObject("mes");
  mes["bound"] = rt.bound;
  mes["online"] = linkHealth.serverOnline;
  mes["operational_status"] = mflink::operationalStatusName(linkHealth.operational);
  mes["transport_reachable"] = linkHealth.transportReachable;
  mes["sync_state"] = businessSyncPending ? "SYNC_PENDING" : "SYNC_IDLE";
  mes["ui_state"] = stateName(uiState);
  mes["workers"] = workerCacheCount;
  mes["operations"] = operationCacheCount;
  mes["offline_queue"] = countPendingOfflineEvents();
  mes["telemetry_queue"] = actionQueueCount();
  mes["telemetry_dropped"] = actionQueueDropped;
  mes["offline_oldest_age_seconds"] = oldestPendingOfflineAgeSeconds();
  mes["offline_sync_result"] = lastOfflineSyncResult;
  mes["offline_sync_http_status"] = lastOfflineSyncHttpStatus;
  mes["offline_sync_attempts"] = offlineSyncAttempts;
  mes["offline_sync_retries"] = offlineSyncFailures;
  mes["offline_last_ack_epoch"] = lastOfflineAckAtEpoch;
  mes["storage_status"] = !fsReady ? "MOUNT_FAILED" : (offlineJournalHealthy ? "READY" : "JOURNAL_FAULT_PRESERVED");
  mes["telemetry_storage_status"] = actionQueueHealthy ? "READY" : "RECOVERY_FAILED_PRESERVED";
  mes["telemetry_storage_reason"] = mfqueue::failureName(actionQueueDiagnostic.failure);
  mes["telemetry_storage_file"] = mfqueue::fileName(actionQueueDiagnostic.file);
  mes["telemetry_storage_file_issue"] = mfqueue::fileIssueName(actionQueueDiagnostic.fileIssue);
  mes["telemetry_storage_record_index"] = actionQueueDiagnostic.recordIndex;
  mes["telemetry_storage_file_size"] = actionQueueDiagnostic.fileSize;
  mes["telemetry_storage_expected_bytes"] = actionQueueDiagnostic.expectedBytes;
  mes["telemetry_storage_written_bytes"] = actionQueueDiagnostic.writtenBytes;
  mes["safe_mode"] = safeDegradedMode;
  mes["safe_mode_reason"] = safeModeReason;
  mes["pending_transaction"] = hasPendingTransaction();
  mes["last_error"] = rt.lastError;

  int score = 100;
  if (!wifiOk) score -= 30; else if (WiFi.RSSI() < -80) score -= 15; else if (WiFi.RSSI() < -70) score -= 7;
  if (!rt.online) score -= 25;
  if (!touchAvailable) score -= 10;
  if (heapTotal && heapFree * 100UL / heapTotal < 15) score -= 15;
  if (countPendingOfflineEvents() > 0) score -= 5;
  if (score < 0) score = 0;
  doc["health_score"] = score;
  doc["health_note"] = "UART scanner on board P2: RX GPIO44, TX GPIO43, 9600 8N1";

  String body; serializeJson(doc, body);
  provisionWeb.send(200, "application/json", body);
  lastHealthRequestAtMs = now;
}

static String webConsolePage() {
  return String(F(R"HTML(<!doctype html><html lang="vi"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>MESFlow Device Manager</title><style>
:root{--bg:#f1f5f9;--card:#fff;--text:#0f172a;--muted:#64748b;--line:#e2e8f0;--primary:#2563eb;--ok:#16a34a;--warn:#d97706;--err:#dc2626}*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font-family:Arial,sans-serif}.wrap{max-width:1200px;margin:auto;padding:16px}.top{display:flex;justify-content:space-between;align-items:center;gap:12px;flex-wrap:wrap;border-top:4px solid var(--primary);padding-top:12px}.pill{padding:6px 12px;border-radius:99px;background:#fef3c7;color:#92400e;font-weight:700}.tabs{display:flex;gap:6px;flex-wrap:wrap;margin:14px 0}.tabs button{background:#fff;color:#334155;border:1px solid var(--line)}.tabs button.active{background:var(--primary);color:#fff}.panel{display:none}.panel.active{display:block}.cards{display:grid;grid-template-columns:repeat(4,1fr);gap:10px}.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:14px;margin-bottom:12px;box-shadow:0 2px 8px rgba(15,23,42,.04)}.metric{border-left:4px solid #94a3b8}.metric.ok{border-left-color:var(--ok)}.metric.warn{border-left-color:var(--warn)}.metric.err{border-left-color:var(--err)}.metric small,.muted{color:var(--muted)}.metric b{display:block;font-size:18px;margin-top:5px}.kv{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:8px 18px}.kv div{padding:8px 0;border-bottom:1px solid var(--line)}.kv span{display:block;color:var(--muted);font-size:12px}.grid2{display:grid;grid-template-columns:1fr 1fr;gap:12px}input,select,button{font:inherit;border-radius:8px;border:1px solid #cbd5e1;padding:10px;background:#fff;color:var(--text)}input,select{width:100%}button{cursor:pointer;background:var(--primary);color:#fff;border:0;font-weight:700}.secondary{background:#64748b}.danger{background:#dc2626}.row,.actions{display:flex;gap:8px;flex-wrap:wrap}.row input{flex:1}.terminal{white-space:pre-wrap;word-break:break-word;min-height:300px;max-height:560px;overflow:auto;background:#0f172a;color:#dbe4ee;padding:14px;border-radius:8px;font:14px/1.45 Consolas,monospace}.bar{height:9px;background:#e2e8f0;border-radius:99px;overflow:hidden;margin-top:7px}.bar i{display:block;height:100%;background:#2563eb;width:0}.health{font-size:34px;font-weight:800}.log-ok{color:#86efac}.log-warn{color:#fcd34d}.log-err{color:#fca5a5}.log-info{color:#7dd3fc}@media(max-width:800px){.cards{grid-template-columns:1fr 1fr}.grid2{grid-template-columns:1fr}}@media(max-width:460px){.cards{grid-template-columns:1fr}.kv{grid-template-columns:1fr}}</style></head><body><div class="wrap">
<div class="top"><div><h2 style="margin:0">MESFlow Web Device Manager</h2><div class="muted">Thông tin kỹ thuật chỉ hiển thị trên Web Console</div></div><span id="conn" class="pill">Đang kết nối...</span></div>
<div class="tabs"><button class="active" data-tab="dashboard">Dashboard</button><button data-tab="network">Network</button><button data-tab="hardware">Hardware</button><button data-tab="mes">MES</button><button data-tab="scanner">Máy quét ảo</button><button data-tab="logs">Logs & Diagnostics</button></div>
<section id="dashboard" class="panel active"><div class="cards"><div class="card metric" id="healthCard"><small>Device Health</small><b id="health">--</b></div><div class="card metric"><small>Firmware</small><b id="firmware">--</b></div><div class="card metric"><small>Uptime</small><b id="uptime">--</b></div><div class="card metric"><small>CPU</small><b id="cpu">--</b></div></div><div class="grid2"><div class="card"><b>Memory</b><div class="kv"><div><span>Heap free</span><strong id="heapFree">--</strong></div><div><span>Heap min</span><strong id="heapMin">--</strong></div><div><span>Largest block</span><strong id="heapLargest">--</strong></div><div><span>PSRAM free / total</span><strong id="psram">--</strong></div></div></div><div class="card"><b>Storage</b><div class="kv"><div><span>Flash</span><strong id="flash">--</strong></div><div><span>LittleFS</span><strong id="littlefs">--</strong></div><div><span>LittleFS used</span><strong id="fsUsed">--</strong></div><div><span>Model</span><strong id="model">--</strong></div></div></div></div></section>
<section id="network" class="panel"><div class="grid2"><div class="card"><b>Wi-Fi</b><div class="kv"><div><span>Status</span><strong id="wifiStatus">--</strong></div><div><span>SSID</span><strong id="ssid">--</strong></div><div><span>RSSI</span><strong id="rssi">--</strong></div><div><span>IP</span><strong id="ip">--</strong></div><div><span>Gateway</span><strong id="gateway">--</strong></div><div><span>DNS</span><strong id="dns">--</strong></div><div><span>MAC</span><strong id="mac">--</strong></div></div></div><div class="card"><b>MES Server</b><div class="kv"><div><span>URL</span><strong id="serverUrl">--</strong></div><div><span>Status</span><strong id="serverStatus">--</strong></div><div><span>Last HTTP</span><strong id="httpStatus">--</strong></div></div><div class="actions" style="margin-top:12px"><button onclick="quick('heartbeat')">Test server</button><button class="secondary" onclick="quick('bind')">Bind lại</button></div></div></div></section>
<section id="hardware" class="panel"><div class="grid2"><div class="card"><b>Thiết bị</b><div class="kv"><div><span>LCD</span><strong id="lcd">--</strong></div><div><span>Touch</span><strong id="touch">--</strong></div><div><span>I2C keypad</span><strong id="keypad">--</strong></div><div><span>UART scanner</span><strong id="uartScanner">--</strong></div><div><span>USB Serial</span><strong id="usbSerial">--</strong></div></div><div class="actions" style="margin-top:12px"><button class="danger" onclick="if(confirm('Hiệu chỉnh lại keypad ngay? Kiosk sẽ tạm khóa thao tác và không khởi động lại.'))quick('keypad-calibrate CONFIRM')">Hiệu chỉnh lại keypad</button><button onclick="quick('keypad-test CONFIRM')">Test kết nối &amp; nhập số</button><button onclick="quick('keypad-test next')">Trang tiếp</button><button onclick="quick('keypad-test stop')">Thoát test</button></div></div><div class="card"><b>Input activity</b><div><span>Chế độ kiểm tra</span><strong id="keypadTestState">--</strong></div><div class="kv"><div><span>Nguồn gần nhất</span><strong id="inputSource">--</strong></div><div><span>Lần cuối</span><strong id="inputAge">--</strong></div><div><span>Tổng sự kiện</span><strong id="inputCount">--</strong></div><div><span>Dữ liệu gần nhất</span><strong id="inputPreview">--</strong></div></div><p class="muted">Keypad PCF8574T và cảm ứng dùng chung I2C GPIO16/GPIO15. Bảy dây keypad có thể cắm vào P0..P7 theo thứ tự bất kỳ sau khi hiệu chỉnh. Máy quét UART dùng RX GPIO44, 9600 8N1.</p></div></div></section>
<section id="mes" class="panel"><div class="cards"><div class="card metric"><small>Bind</small><b id="bound">--</b></div><div class="card metric"><small>Workers</small><b id="workers">--</b></div><div class="card metric"><small>Operations</small><b id="operations">--</b></div><div class="card metric"><small>Offline queue</small><b id="queue">--</b></div></div><div class="card"><div class="kv"><div><span>Device ID</span><strong id="deviceId">--</strong></div><div><span>Station</span><strong id="station">--</strong></div><div><span>UI state</span><strong id="uiState">--</strong></div><div><span>Pending transaction</span><strong id="pending">--</strong></div><div><span>Last error</span><strong id="lastError">--</strong></div></div><div class="actions" style="margin-top:12px"><button onclick="refreshMesCatalog()">Tải catalog từ MES</button><button class="secondary" onclick="window.open('/api/device/catalog-debug','_blank')">Xem catalog debug</button><button class="secondary" onclick="window.open('/api/device/catalog-raw','_blank')">Xem JSON gốc</button><button class="secondary" onclick="quick('retry')">Đồng bộ lại</button></div></div></section>
<section id="scanner" class="panel"><div class="card"><b>Máy quét ảo</b><p class="muted">Dùng dữ liệu thật từ MES để test luồng kiosk.</p><div class="grid2"><div><select id="workerQr"><option value="">-- Chọn QR nhân viên --</option></select><input id="workerCustom" style="margin-top:7px" placeholder="Hoặc nhập WF|EMP|..."><button style="margin-top:7px" onclick="sendVirtual('worker')">Quét nhân viên</button></div><div><select id="opQr"><option value="">-- Chọn QR operation --</option></select><input id="opCustom" style="margin-top:7px" placeholder="Hoặc nhập WF|OP|..."><button style="margin-top:7px" onclick="sendVirtual('op')">Quét operation</button></div></div><div class="row" style="margin-top:10px"><input id="qty" inputmode="numeric" value="1"><button onclick="sendQty()">Gửi số</button><button class="secondary" onclick="quick('scan 1')">Xác nhận</button><button class="secondary" onclick="quick('scan 2')">Sửa lại</button><button class="secondary" onclick="quick('reset')">READY</button></div></div></section>
<section id="logs" class="panel"><div class="card"><div class="row"><input id="cmd" value="status" onkeydown="if(event.key==='Enter')runCmd()"><button onclick="runCmd()">Gửi</button><button class="secondary" onclick="refreshLogs()">Làm mới log</button><button class="secondary" onclick="clearOut()">Xóa</button></div></div><div class="card"><div id="out" class="terminal">Đang kết nối tới ESP32...</div></div></section>
</div><script>
const $=id=>document.getElementById(id),out=$('out');let timer=null;function esc(t){return String(t??'').replace(/[&<>]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;'}[c]))}function paint(t){return esc(t).split('\n').map(x=>{let c=/ERROR|FAIL|LOI|HTTP 5/i.test(x)?'log-err':/WARN|OFFLINE|RETRY/i.test(x)?'log-warn':/ OK|CONNECTED|ONLINE|READY/i.test(x)?'log-ok':/^>|INFO|BIND|HEARTBEAT/i.test(x)?'log-info':'';return '<span class="'+c+'">'+x+'</span>'}).join('\n')}function append(t){out.innerHTML+=paint(t);out.scrollTop=out.scrollHeight}function clearOut(){out.innerHTML=''}function setConn(ok){let e=$('conn');e.textContent=ok?'Đã kết nối':'Mất kết nối';e.style.background=ok?'#dcfce7':'#fee2e2';e.style.color=ok?'#166534':'#991b1b'}function fmtBytes(n){n=Number(n||0);if(n>=1048576)return (n/1048576).toFixed(2)+' MB';if(n>=1024)return (n/1024).toFixed(1)+' KB';return n+' B'}function age(ms){if(!ms)return 'Chưa có';let s=Math.floor(ms/1000);return s<60?s+' giây trước':Math.floor(s/60)+' phút trước'}function val(id,v){$(id).textContent=v??'--'}
document.querySelectorAll('.tabs button').forEach(b=>b.onclick=()=>{document.querySelectorAll('.tabs button').forEach(x=>x.classList.remove('active'));document.querySelectorAll('.panel').forEach(x=>x.classList.remove('active'));b.classList.add('active');$(b.dataset.tab).classList.add('active')});
async function health(){try{let r=await fetch('/api/device/health',{cache:'no-store'});let j=await r.json();if(!r.ok)throw Error('HTTP '+r.status);setConn(true);val('health',j.health_score+'/100');$('healthCard').className='card metric '+(j.health_score>=85?'ok':j.health_score>=60?'warn':'err');val('firmware',j.device.firmware);val('uptime',j.device.uptime);val('cpu',j.cpu.frequency_mhz+' MHz · '+Number(j.cpu.temperature_c).toFixed(1)+'°C');val('heapFree',fmtBytes(j.memory.heap_free)+' / '+fmtBytes(j.memory.heap_total));val('heapMin',fmtBytes(j.memory.heap_min_free));val('heapLargest',fmtBytes(j.memory.heap_largest_block));val('psram',fmtBytes(j.memory.psram_free)+' / '+fmtBytes(j.memory.psram_total));val('flash',fmtBytes(j.storage.flash_size));val('littlefs',j.storage.littlefs_ready?'READY':'NOT READY');val('fsUsed',fmtBytes(j.storage.littlefs_used)+' / '+fmtBytes(j.storage.littlefs_total));val('model',j.device.model);val('wifiStatus',j.network.wifi_connected?'CONNECTED':'DISCONNECTED');val('ssid',j.network.ssid);val('rssi',j.network.rssi+' dBm');val('ip',j.network.ip);val('gateway',j.network.gateway);val('dns',j.network.dns);val('mac',j.network.mac);val('serverUrl',j.network.server_url);val('serverStatus',j.network.server_online?'ONLINE':'OFFLINE');val('httpStatus',j.network.last_http_status);val('lcd',j.hardware.lcd);val('touch',j.hardware.touch);val('keypad',j.hardware.keypad+(j.hardware.keypad_address?' @ 0x'+Number(j.hardware.keypad_address).toString(16).toUpperCase():''));
val('keypadTestState',(j.hardware.keypad_test_active?'ĐANG TEST — trang '+(j.hardware.keypad_test_page+1):'CHƯA BẬT')+' | lần bấm '+j.hardware.keypad_test_presses+' | số '+(j.hardware.keypad_test_digits||'--'));
val('uartScanner',j.hardware.scanner_uart_configured?'CONFIGURED':j.hardware.scanner_status);val('usbSerial',j.hardware.usb_serial_status);val('inputSource',j.hardware.last_input_source);val('inputAge',age(j.hardware.last_input_age_ms));val('inputCount',j.hardware.input_event_count);val('inputPreview',j.hardware.last_input_preview||'--');val('bound',j.mes.bound?'YES':'NO');val('workers',j.mes.workers);val('operations',j.mes.operations);val('queue',j.mes.offline_queue);val('deviceId',j.device.device_id);val('station',j.device.station);val('uiState',j.mes.ui_state);val('pending',j.mes.pending_transaction?'YES':'NO');val('lastError',j.mes.last_error||'Không có')}catch(e){setConn(false)}}
async function api(command,silent=false){try{let r=await fetch('/api/device/console',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({command})});let j=await r.json();if(!r.ok)throw Error(j.message||('HTTP '+r.status));setConn(true);if(!silent)append('> '+command+'\n'+j.output+'\n');return j}catch(e){setConn(false);if(!silent)append('[ERROR] '+e+'\n')}}function runCmd(){let c=$('cmd').value.trim();if(c)api(c)}function quick(c){$('cmd').value=c;return api(c)}async function refreshLogs(){let a=await api('status',true),l=await api('logs',true);if(a&&l)out.innerHTML=paint(a.output+'\n--- RECENT LOGS ---\n'+l.output)}
async function loadTestData(){try{let r=await fetch('/api/device/test-data',{cache:'no-store'});if(!r.ok)throw Error('HTTP '+r.status);let j=await r.json(),w=$('workerQr'),o=$('opQr');w.innerHTML='<option value="">-- Chọn QR nhân viên --</option>';o.innerHTML='<option value="">-- Chọn QR operation --</option>';(j.workers||[]).forEach(x=>w.add(new Option((x.code||x.qr)+' - '+(x.name||''),x.qr)));(j.operations||[]).forEach(x=>o.add(new Option((x.name||x.qr)+(x.po?' · '+x.po:''),x.qr)));if(!(j.workers||[]).length&&!(j.operations||[]).length)append('[WARN] Cache QR đang trống. Bấm Tải catalog từ MES.\n');else append('[OK] Đã nạp '+(j.workers||[]).length+' nhân viên, '+(j.operations||[]).length+' operation vào danh sách.\n')}catch(e){append('[ERROR] Không tải được QR: '+e+'\n')}}async function refreshMesCatalog(){try{append('[INFO] Đang tải catalog từ MES...\n');let r=await fetch('/api/device/catalog-refresh',{method:'POST'}),j=await r.json();if(!r.ok||!j.ok)throw Error(j.message||('HTTP '+r.status));append('[OK] '+j.workers+' nhân viên, '+j.operations+' operation · '+(j.message||'OK')+'\n');await loadTestData();await health()}catch(e){append('[ERROR] '+e+'\n')}}function sendVirtual(type){let v=$(type==='worker'?'workerCustom':'opCustom').value.trim()||$(type==='worker'?'workerQr':'opQr').value;if(!v)return append('[WARN] Chưa chọn QR.\n');quick('scan '+v).then(health)}function sendQty(){let v=$('qty').value.trim();if(!/^\d+$/.test(v))return append('[WARN] Số lượng không hợp lệ.\n');quick('scan '+v).then(health)}
health();loadTestData();refreshLogs();timer=setInterval(health,5000);
</script></body></html>)HTML"));
}

// Web commands that affect the kiosk are acknowledged immediately and then
// executed from loop(). This prevents the synchronous WebServer handler from
// waiting through a MES lookup/START/FINISH HTTP transaction.
static String pendingWebCommand;
static bool pendingWebCommandReady = false;
static uint32_t lastWebCommandAcceptedAt = 0;

static bool isDeferredWebCommand(const String& lower) {
  return lower.startsWith("scan ") || lower == "reset" || lower == "r" ||
         lower == "touch-test" || lower == "touch";
}

static void servicePendingWebCommand() {
  if (!pendingWebCommandReady) return;
  String command = pendingWebCommand;
  pendingWebCommand = "";
  pendingWebCommandReady = false;
  bool delayedReboot = false, openSetup = false;
  String output = executeRemoteCommand(command, delayedReboot, openSetup);
  remoteLogf("WEB async completed: %s", command.c_str());
  Serial.printf("[WEB ASYNC] %s\n%s", command.c_str(), output.c_str());
}

static void handleRemoteConsoleApi() {
  // Console LAN v3.6.0: khong can token. Lenh nguy hiem van bat buoc CONFIRM.
  DynamicJsonDocument req(512), resp(4096);
  DeserializationError err = deserializeJson(req, provisionWeb.arg("plain"));
  if (err) { provisionWeb.send(400, "application/json", "{\"ok\":false,\"message\":\"JSON khong hop le\"}"); return; }
  String command = req["command"] | "";
  String lower = command; lower.trim(); lower.toLowerCase();
  if (isDeferredWebCommand(lower)) {
    if (pendingWebCommandReady) {
      provisionWeb.send(409, "application/json", "{\"ok\":false,\"message\":\"ESP dang xu ly lenh truoc\"}");
      return;
    }
    pendingWebCommand = command;
    pendingWebCommandReady = true;
    lastWebCommandAcceptedAt = millis();
    DynamicJsonDocument queued(512);
    queued["ok"] = true; queued["queued"] = true; queued["command"] = command;
    queued["output"] = "Da nhan lenh; ESP se xu ly ngay trong loop ke tiep.\n";
    String queuedBody; serializeJson(queued, queuedBody);
    provisionWeb.send(202, "application/json", queuedBody);
    return;
  }
  bool delayedReboot = false, openSetup = false;
  String output = executeRemoteCommand(command, delayedReboot, openSetup);
  resp["ok"] = true; resp["command"] = command; resp["output"] = output;
  String body; serializeJson(resp, body);
  provisionWeb.send(200, "application/json", body);
  (void)openSetup;
  if (delayedReboot) { delay(500); ESP.restart(); }
}


struct CatalogDebugState {
  String stage = "never-run";
  String url;
  String contentType;
  String preview;
  String parseError;
  int httpStatus = 0;
  int declaredLength = -1;
  int written = -1;
  size_t actualLength = 0;
  uint16_t workersJson = 0;
  uint16_t operationsJson = 0;
  uint16_t workersLoaded = 0;
  uint16_t operationsLoaded = 0;
  uint32_t elapsedMs = 0;
  uint32_t freeHeapBefore = 0;
  uint32_t freeHeapAfter = 0;
  uint32_t freePsramBefore = 0;
  uint32_t freePsramAfter = 0;
};
static CatalogDebugState catalogDebug;  // loopTask only
static const char* CATALOG_TEMP_PATH = "/catalog_debug.tmp";
// The worker writes ONLY these staged paths; loopTask renames them over the
// live cache files at apply, so no two tasks ever write the same file.
static const char* WORKER_CACHE_STAGED_FILE = "/workers.bin.staged";
static const char* OP_CACHE_STAGED_FILE = "/operations.bin.staged";

// Catalog refresh (#46/#50). runCatalogJob() is the single implementation of
// download -> parse -> staged cache build. It reads only its input snapshot and
// writes only its output + staged files, so it can run on the background
// catalog task. applyCatalogJob() (loopTask only) publishes the result.
constexpr uint8_t kCatalogJobLogLines = 16;
constexpr size_t kCatalogJobLogLen = 120;
struct CatalogJobInput {
  char url[sizeof(SERVER_BASE) + 80] = "";  // path + working-set query
  char stationCode[sizeof(STATION_CODE)] = "";
  char deviceId[sizeof(DEVICE_ID)] = "";
  char deviceUuid[sizeof(DEVICE_UUID)] = "";
  char token[128] = "";
  char wifiSsid[sizeof(WIFI_SSID)] = "";
  uint16_t workerCapacity = 0;
  uint16_t operationCapacity = 0;
  uint32_t allocCaps = 0;
  char lastGeneratedAt[40] = "";     // working-set payload applied last (stale guard)
  void (*kick)() = nullptr;           // loopTask WDT feed (sync path only)
  mfcatjob::Owner* owner = nullptr;   // progress + cooperative cancel
};
struct CatalogJobOutput {
  bool ok = false;
  char message[192] = "";
  const char* stage = "never-run";    // string literals only
  int httpStatus = 0;
  int declaredLength = -1;
  int written = -1;
  size_t actualLength = 0;
  char contentType[48] = "";
  char preview[161] = "";
  char parseError[40] = "";
  uint16_t workersJson = 0, operationsJson = 0;
  uint32_t elapsedMs = 0, freeHeapBefore = 0, freeHeapAfter = 0, freePsramBefore = 0, freePsramAfter = 0;
  char revision[sizeof(offlineSnapshotRevision)] = "unknown";
  char generatedAt[40] = "";
  CachedWorker* workers = nullptr;
  CachedOperation* operations = nullptr;
  uint16_t workerCount = 0, operationCount = 0;
  bool filesStaged = false;
  char logs[kCatalogJobLogLines][kCatalogJobLogLen] = {};
  uint8_t logCount = 0;
};

static void catalogJobLog(CatalogJobOutput& out, const char* format, ...) {
  if (out.logCount >= kCatalogJobLogLines) return;
  char message[kCatalogJobLogLen - 16];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof(message), format, args);
  va_end(args);
  snprintf(out.logs[out.logCount++], kCatalogJobLogLen, "%s", message);
}
static void catalogJobStage(CatalogJobOutput& out, const char* stage) {
  out.stage = stage;
  catalogJobLog(out, "CATDBG stage=%s t=%lu heap=%u psram=%u", stage, static_cast<unsigned long>(millis()),
                static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getFreePsram()));
}
static void catalogJobFail(CatalogJobOutput& out, const char* stage, const char* message) {
  catalogJobStage(out, stage);
  safeCopy(out.message, sizeof(out.message), message);
}

// Synchronous (fallback) refresh only: loopTask is blocked, so it feeds its
// watchdog after observed progress. The background task never feeds it.
static inline void feedCatalogProgressWatchdog() {
  if (mainTaskWdtReady) esp_task_wdt_reset();
}
static inline void catalogKick(const CatalogJobInput& in) { if (in.kick) in.kick(); }
static inline bool catalogCancelled(const CatalogJobInput& in) {
  return in.owner && in.owner->cancelRequested();
}

struct CatalogHttpSource {
  WiFiClient* stream;
  HTTPClient* http;
  size_t available() { return stream ? static_cast<size_t>(stream->available()) : 0; }
  int read(uint8_t* buffer, size_t length) { return stream ? stream->read(buffer, length) : -1; }
  bool connected() { return http && http->connected(); }
};

struct CatalogFileSink {
  File* file;
  mfcatjob::Owner* owner;
  size_t total = 0;
  size_t write(const uint8_t* buffer, size_t length) {
    const size_t n = file ? file->write(buffer, length) : 0;
    total += n;
    if (owner) owner->noteBytes(static_cast<uint32_t>(total));
    return n;
  }
};

static void freeCatalogJobArrays(CatalogJobOutput& out) {
  if (out.workers) heap_caps_free(out.workers);
  if (out.operations) heap_caps_free(out.operations);
  out.workers = nullptr; out.operations = nullptr;
  out.workerCount = 0; out.operationCount = 0;
}

static void runCatalogJob(const CatalogJobInput& in, CatalogJobOutput& out) {
  const uint32_t started = millis();
  out.freeHeapBefore = ESP.getFreeHeap();
  out.freePsramBefore = ESP.getFreePsram();
  catalogJobStage(out, "precheck");
  if (WiFi.status() != WL_CONNECTED) { catalogJobFail(out, "fail-wifi", "WiFi chua ket noi"); return; }
  out.workers = static_cast<CachedWorker*>(heap_caps_calloc(in.workerCapacity, sizeof(CachedWorker), in.allocCaps));
  out.operations = static_cast<CachedOperation*>(heap_caps_calloc(in.operationCapacity, sizeof(CachedOperation), in.allocCaps));
  if (!out.workers || !out.operations) {
    freeCatalogJobArrays(out);
    catalogJobFail(out, "fail-stage-alloc", "Khong cap phat duoc bo dem catalog moi");
    return;
  }
  catalogJobLog(out, "CATDBG url=%s wifi=%s rssi=%d", in.url, in.wifiSsid, WiFi.RSSI());
  catalogJobStage(out, "http-begin");

  MesHttpSession net;
  // GET() itself cannot feed the watchdog: connect + header wait are bounded
  // to fit inside one WDT period (static_assert in the policy header).
  if (!net.begin(String(in.url), mfcatalog::kConnectTimeoutMs, mfcatalog::kHeaderTimeoutMs, 35, true, false,
                 NetworkRequestKind::CATALOG)) {
    catalogJobFail(out, "fail-http-begin", "http.begin that bai");
    return;
  }
  HTTPClient& http = net.http();
  http.addHeader("X-Station-ID", in.stationCode);
  http.addHeader("X-Device-ID", in.deviceId);
  if (in.deviceUuid[0]) http.addHeader("X-Device-UUID", in.deviceUuid);
  if (in.token[0]) http.addHeader("X-Kiosk-Token", in.token);
  http.addHeader("Accept", "application/json");
  http.addHeader("Cache-Control", "no-cache");

  const uint32_t httpStartedAt = beginHttpPhase(NetworkRequestKind::CATALOG);
  catalogKick(in);
  const int status = http.GET();
  finishHttpPhase(httpStartedAt, NetworkRequestKind::CATALOG);
  catalogKick(in);
  const int declaredLength = http.getSize();
  out.httpStatus = status;
  out.declaredLength = declaredLength;
  safeCopy(out.contentType, sizeof(out.contentType), http.header("Content-Type").c_str());
  catalogJobLog(out, "CATDBG headers status=%d declared=%d", status, declaredLength);
  catalogJobStage(out, "http-response");
  if (status < 200 || status >= 300) {
    snprintf(out.message, sizeof(out.message), "%s",
             status > 0 ? (String("MES HTTP ") + status).c_str() : HTTPClient::errorToString(status).c_str());
    net.end();
    return;
  }
  if (catalogCancelled(in)) { net.end(); catalogJobFail(out, "cancelled", "Huy cap nhat catalog"); return; }

  const char* tempPath = CATALOG_TEMP_PATH;
  LittleFS.remove(tempPath);
  File temp = LittleFS.open(tempPath, "w");
  if (!temp) { net.end(); catalogJobFail(out, "fail-temp-open", "Khong tao duoc /catalog.tmp"); return; }

  // Download first, parse second. Bounded, non-blocking copy (mfcatalog).
  catalogJobStage(out, "body-download");
  CatalogHttpSource source{http.getStreamPtr(), &http};
  CatalogFileSink sink{&temp, in.owner};
  // Checked internal-heap scratch, allocated after GET/TLS.
  uint8_t* copyBuffer = static_cast<uint8_t*>(
      heap_caps_malloc(mfcatalog::kCopyBufferBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (!copyBuffer) {
    temp.close(); net.end(); LittleFS.remove(tempPath);
    catalogJobFail(out, "fail-copy-buffer", "Khong cap phat duoc bo dem tai catalog");
    return;
  }
  size_t copied = 0;
  void (*kick)() = in.kick;
  mfcatjob::Owner* owner = in.owner;
  const mfcatalog::CopyResult copyResult = mfcatalog::copyBody(
      source, sink, static_cast<long>(declaredLength), mfcatalog::CopyLimits{},
      []() { return static_cast<uint32_t>(millis()); },
      [kick]() { if (kick) kick(); },
      []() { delay(1); },
      [owner]() { return owner && owner->cancelRequested(); },
      copyBuffer, mfcatalog::kCopyBufferBytes, copied);
  heap_caps_free(copyBuffer);
  const int written = copyResult == mfcatalog::CopyResult::OK ? static_cast<int>(copied) : -1;
  catalogJobLog(out, "CATDBG copy result=%s bytes=%u t=%lu", mfcatalog::copyResultName(copyResult),
                static_cast<unsigned>(copied), static_cast<unsigned long>(millis()));
  temp.flush();
  const size_t actualLength = temp.size();
  out.written = written;
  out.actualLength = actualLength;
  temp.close();
  net.end();

  if (written < 0 || actualLength == 0) {
    snprintf(out.message, sizeof(out.message), "Tai body that bai: %s, bytes=%u",
             mfcatalog::copyResultName(copyResult), static_cast<unsigned>(actualLength));
    out.stage = copyResult == mfcatalog::CopyResult::CANCELLED ? "cancelled" : "fail-body";
    LittleFS.remove(tempPath);
    return;
  }

  catalogJobStage(out, "body-saved");
  File input = LittleFS.open(tempPath, "r");
  if (!input) { LittleFS.remove(tempPath); catalogJobFail(out, "fail-temp-reopen", "Khong mo lai duoc catalog.tmp"); return; }

  DynamicJsonDocument filter(1024);
  filter["workers"][0]["qr"] = true;
  filter["workers"][0]["employee_no"] = true;
  filter["workers"][0]["name"] = true;
  filter["revision"] = true;
  filter["operations"][0]["id"] = true;
  filter["operations"][0]["code"] = true;
  filter["operations"][0]["station_code"] = true;
  filter["operations"][0]["qr"] = true;
  filter["operations"][0]["name"] = true;
  filter["operations"][0]["po"] = true;
  filter["operations"][0]["part"] = true;
  // Server-owned working set (MESFlow kiosk_working_set). Same row keys plus
  // the server's alias evidence; older servers simply omit the object.
  filter["generated_at"] = true;
  // Keep `working_set` whole whatever its type, so a malformed value (array,
  // null, scalar) is SEEN and rejected instead of filtered away and mistaken
  // for an old server. It is bounded by our capacity (<= ~174 KB worst case).
  filter["working_set"] = true;

  const size_t jsonCapacity = (psramFound() && ESP.getFreePsram() > 128U * 1024U)
                                ? 384U * 1024U : 96U * 1024U;
  PsramJsonDocument doc(jsonCapacity);
  if (doc.capacity() == 0) {
    input.close();
    catalogJobFail(out, "fail-json-alloc", "Khong cap phat JSON doc");
    return;
  }

  // Parse from one PSRAM copy of the saved body: deserializeJson() over a
  // LittleFS File reads byte-by-byte (10.4 s measured for 324,771 bytes).
  // Strings are copied into `doc` (const input), so the buffer is freed here.
  DeserializationError err;
  char* body = psramFound()
      ? static_cast<char*>(heap_caps_malloc(actualLength + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))
      : nullptr;
  size_t bodyRead = 0;
  if (body) {
    while (bodyRead < actualLength) {
      const size_t chunk = actualLength - bodyRead < 8192U ? actualLength - bodyRead : 8192U;
      const size_t got = input.read(reinterpret_cast<uint8_t*>(body) + bodyRead, chunk);
      if (!got) break;
      bodyRead += got;
      catalogKick(in);
    }
  }
  if (body && bodyRead == actualLength) {
    body[bodyRead] = '\0';
    catalogJobLog(out, "CATDBG parse source=PSRAM bytes=%u", static_cast<unsigned>(bodyRead));
    err = deserializeJson(doc, static_cast<const char*>(body), bodyRead,
                          DeserializationOption::Filter(filter));
  } else {
    catalogJobLog(out, "CATDBG parse source=FILE psram_copy=%u/%u", static_cast<unsigned>(bodyRead),
                  static_cast<unsigned>(actualLength));
    input.seek(0);
    err = deserializeJson(doc, input, DeserializationOption::Filter(filter));
  }
  if (body) heap_caps_free(body);
  input.close();
  catalogKick(in);
  File previewFile = LittleFS.open(tempPath, "r");
  if (previewFile) {
    const size_t n = previewFile.readBytes(out.preview, sizeof(out.preview) - 1);
    out.preview[n] = 0;
    previewFile.close();
  }
  if (err) {
    safeCopy(out.parseError, sizeof(out.parseError), err.c_str());
    snprintf(out.message, sizeof(out.message), "JSON %s; bytes=%u", err.c_str(), static_cast<unsigned>(actualLength));
    catalogJobStage(out, "fail-json-parse");
    return;
  }
  catalogJobStage(out, "json-parsed");
  if (catalogCancelled(in)) { catalogJobFail(out, "cancelled", "Huy cap nhat catalog"); return; }

  JsonArray workers = doc["workers"].as<JsonArray>();
  // Thin consumer: this firmware never presents a base, so a working-set
  // server always answers REPLACE with at most our capacity, already chosen
  // and ordered by the server. Anything else is refused (keep old cache).
  bool acceptCatalogOperations(const CatalogJobInput&, CatalogJobOutput&, JsonDocument&, const char*,
                               JsonArray&);  // defined below, noinline; rejects => previous cache stays
  JsonArray operations;
  if (!acceptCatalogOperations(in, out, doc, tempPath, operations)) return;
  safeCopy(out.revision, sizeof(out.revision), doc["revision"] | "unknown");
  out.workersJson = workers.size();
  out.operationsJson = operations.size();
  catalogJobLog(out, "CATDBG arrays workers=%u operations=%u", static_cast<unsigned>(workers.size()),
                static_cast<unsigned>(operations.size()));
  if (workers.isNull() || operations.isNull()) {
    LittleFS.remove(tempPath);
    catalogJobFail(out, "fail-invalid-root", "JSON khong co workers/operations");
    return;
  }

  CachedWorker* workerCache = out.workers;           // staged, job-owned
  CachedOperation* operationCache = out.operations;  // staged, job-owned
  uint16_t workerCacheCount = 0, operationCacheCount = 0;
  const uint16_t workerCacheCapacity = in.workerCapacity;
  const uint16_t operationCacheCapacity = in.operationCapacity;
  uint32_t epoch = currentEpoch();
  if (!epoch) epoch = 1;

  for (JsonObject x : workers) {
    const char* qr = x["qr"] | "";
    if (!qr[0] || workerCacheCount >= workerCacheCapacity) continue;
    CachedWorker& w = workerCache[workerCacheCount++];
    memset(&w, 0, sizeof(w));
    safeCopy(w.qr, sizeof(w.qr), qr);
    safeCopy(w.code, sizeof(w.code), x["employee_no"] | "");
    safeCopy(w.name, sizeof(w.name), x["name"] | "");
    w.cachedEpoch = epoch;
    sealObject(w);
  }

  for (JsonObject x : operations) {
    const char* qr = x["qr"] | "";
    CachedOperation incoming{};
    const char* station = x["station_code"] | in.stationCode;
    if (!station[0]) station = in.stationCode; // Older unbound snapshot compatibility.
    if (strcmp(station, in.stationCode) || !mfoc::copyIdentity(incoming.station, station)) continue;
    incoming.operationId = x["id"] | 0;
    if (incoming.operationId < 0) incoming.operationId = 0;
    if (!incoming.operationId) incoming.operationId = mfoc::operationId(qr);
    mfoc::copyIdentity(incoming.qr, qr);
    mfoc::copyIdentity(incoming.code, x["code"] | "");
    if (!incoming.qr[0] && !incoming.operationId) continue;
    safeCopy(incoming.name, sizeof(incoming.name), x["name"] | "");
    safeCopy(incoming.po, sizeof(incoming.po), x["po"] | "");
    safeCopy(incoming.part, sizeof(incoming.part), x["part"] | "");
    incoming.cachedEpoch = epoch;
    // Server evidence covers rows we never receive (bit semantics = mfoc).
    incoming.ambiguousAliases |= static_cast<uint32_t>(x["alias_flags"] | 0) & 7U;
    // Inspect even overflow rows: dropping a duplicate must not make a legacy
    // alias appear unique in the bounded cache.
    for (uint16_t i = 0; i < operationCacheCount; ++i) {
      mfoc::noteCollisions(operationCache[i], incoming);
      mfoc::noteCollisions(incoming, operationCache[i]);
    }
    if (operationCacheCount < operationCacheCapacity) operationCache[operationCacheCount++] = incoming;
  }
  for (uint16_t i = 0; i < operationCacheCount; ++i) sealObject(operationCache[i]);
  out.workerCount = workerCacheCount;
  out.operationCount = operationCacheCount;
  catalogKick(in);

  if (!workerCacheCount && !operationCacheCount) {
    catalogJobFail(out, "fail-empty", "API tra JSON hop le nhung khong co QR");
    return;
  }

  catalogJobStage(out, "cache-stage");
  const bool ws = saveArray(WORKER_CACHE_STAGED_FILE, workerCache, workerCacheCount);
  catalogKick(in);
  const bool os = saveArray(OP_CACHE_STAGED_FILE, operationCache, operationCacheCount);
  catalogKick(in);
  catalogJobLog(out, "CATDBG cache staged workers=%u operations=%u ws=%d os=%d",
                workerCacheCount, operationCacheCount, ws, os);
  if (!ws || !os) {
    LittleFS.remove(WORKER_CACHE_STAGED_FILE);
    LittleFS.remove(OP_CACHE_STAGED_FILE);
    catalogJobFail(out, "fail-cache-stage", "Tai duoc nhung luu cache that bai");
    return;
  }
  out.filesStaged = true;
  out.elapsedMs = millis() - started;
  out.freeHeapAfter = ESP.getFreeHeap();
  out.freePsramAfter = ESP.getFreePsram();
  snprintf(out.message, sizeof(out.message), "OK; HTTP %d; %u bytes; %lu ms", status,
           static_cast<unsigned>(actualLength), static_cast<unsigned long>(out.elapsedMs));
  out.ok = true;
  catalogJobStage(out, "staged");
}

bool validateWorkingSetReplace(const CatalogJobInput&, CatalogJobOutput&, JsonDocument&, JsonObject,
                               JsonArray, const char*);
// Decides which operation rows this payload may publish. Old server (no
// `working_set` key): the legacy `operations`. Otherwise the payload must be
// a valid REPLACE in full, or the job fails and the previous cache stays.
bool __attribute__((noinline)) acceptCatalogOperations(
    const CatalogJobInput& in, CatalogJobOutput& out, JsonDocument& doc, const char* tempPath,
    JsonArray& operations) {
  bool workingSetKey = false;
  for (JsonPair kv : doc.as<JsonObject>())
    if (!strcmp(kv.key().c_str(), "working_set")) { workingSetKey = true; break; }
  JsonObject workingSet = doc["working_set"].as<JsonObject>();
  const bool serverWorkingSet = !workingSet.isNull();
  if (mfws::shapeVerdict(workingSetKey, serverWorkingSet) != mfws::Verdict::OK) {
    LittleFS.remove(tempPath);
    catalogJobFail(out, "fail-working-set-invalid", "Working set bi tu choi: BAD_SHAPE");
    return false;
  }
  if (serverWorkingSet && strcmp(workingSet["mode"] | "", "REPLACE") != 0) {
    LittleFS.remove(tempPath);
    catalogJobFail(out, "fail-working-set-mode", "Working set khong phai REPLACE");
    return false;
  }
  operations = serverWorkingSet ? workingSet["upserts"].as<JsonArray>()
                               : doc["operations"].as<JsonArray>();
  if (serverWorkingSet)
    catalogJobLog(out, "CATDBG working_set seq=%u eligible=%u selected=%u cap=%u",
                  static_cast<unsigned>(workingSet["seq"] | 0), static_cast<unsigned>(workingSet["eligible_total"] | 0),
                  static_cast<unsigned>(operations.size()), static_cast<unsigned>(in.operationCapacity));
  return !serverWorkingSet || validateWorkingSetReplace(in, out, doc, workingSet, operations, tempPath);
}

// Kept out of runCatalogJob's frame (noinline) so its locals are not live on
// the catalog task stack while TLS runs in the caller.
bool __attribute__((noinline)) validateWorkingSetReplace(
    const CatalogJobInput& in, CatalogJobOutput& out, JsonDocument& doc, JsonObject workingSet,
    JsonArray operations, const char* tempPath) {
    // Whole-or-nothing: validate metadata and EVERY row before anything is
    // staged. A rejected REPLACE keeps the previous cache (and never touches
    // the journal or offline sessions, which live in other files).
    // Integers must BE JSON integers: 320.5 or "320" is rejected, never
    // truncated/coerced into a valid-looking value.
    auto strictInt = [](JsonVariantConst v, long invalid) { return v.is<long>() ? v.as<long>() : invalid; };
    mfws::Meta meta;
    meta.mode = workingSet["mode"] | "";
    meta.schema = strictInt(workingSet["schema"], 0L);
    meta.revision = workingSet["revision"] | "";
    meta.capacity = strictInt(workingSet["capacity"], -1L);
    meta.selectedTotal = strictInt(workingSet["selected_total"], -1L);
    // `seq` must be PRESENT: null (REPLACE-only client) or a positive integer.
    // ArduinoJson reports a missing member as null, so test the key itself.
    bool seqPresent = false;
    for (JsonPair kv : workingSet)
      if (!strcmp(kv.key().c_str(), "seq")) { seqPresent = true; break; }
    meta.seqValid = seqPresent && (workingSet["seq"].isNull() || strictInt(workingSet["seq"], 0L) > 0);
    meta.eligibleTotal = strictInt(workingSet["eligible_total"], -1L);
    meta.rows = operations.isNull() ? 0 : operations.size();
    meta.generatedAt = doc["generated_at"] | "";
    mfws::Verdict verdict = operations.isNull() ? mfws::Verdict::COUNT_MISMATCH
                                                : mfws::checkMeta(meta, in.operationCapacity, in.lastGeneratedAt);
    int32_t* ids = nullptr;
    if (verdict == mfws::Verdict::OK && meta.rows) {
      ids = static_cast<int32_t*>(heap_caps_malloc(meta.rows * sizeof(int32_t), in.allocCaps));
      if (!ids) { LittleFS.remove(tempPath); catalogJobFail(out, "fail-working-set-alloc", "Khong cap phat kiem tra working set"); return false; }
      size_t n = 0;
      for (JsonObject x : operations) {
        mfws::Row r;
        r.id = strictInt(x["id"], 0L);
        r.qr = x["qr"] | "";
        r.code = x["code"] | "";
        r.station = x["station_code"] | "";
        r.hasAlias = x["alias_flags"].is<long>();
        r.alias = strictInt(x["alias_flags"], -1L);
        verdict = mfws::checkRow(r, in.stationCode, sizeof(CachedOperation::qr));
        if (verdict != mfws::Verdict::OK) break;
        ids[n++] = static_cast<int32_t>(r.id);
      }
      if (verdict == mfws::Verdict::OK && mfws::hasDuplicate(ids, n)) verdict = mfws::Verdict::DUPLICATE_ID;
    }
    if (ids) heap_caps_free(ids);
    if (verdict != mfws::Verdict::OK) {
      LittleFS.remove(tempPath);
      char why[96];
      snprintf(why, sizeof(why), "Working set bi tu choi: %s (rows=%u cap=%u)", mfws::name(verdict),
               static_cast<unsigned>(meta.rows), static_cast<unsigned>(in.operationCapacity));
      catalogJobFail(out, "fail-working-set-invalid", why);
      return false;
    }
    safeCopy(out.generatedAt, sizeof(out.generatedAt), meta.generatedAt);
    return true;
}

static mfcatjob::Owner catalogJobOwner;
static CatalogJobInput catalogJobInput;     // owned per mfcatjob::Owner state
static uint32_t catalogJobServerGeneration = 0;  // serverChangeGeneration when the job was prepared
static CatalogJobOutput catalogJobOutput;   // owned per mfcatjob::Owner state
static uint32_t catalogJobAppliedCount = 0, catalogJobDiscardedCount = 0;

static bool catalogJobBusy() { return catalogJobOwner.busy(); }

static bool prepareCatalogJob(CatalogJobInput& in, CatalogJobOutput& out, void (*kick)()) {
  out = CatalogJobOutput();
  if (!fsReady) { catalogJobFail(out, "fail-littlefs", "LittleFS chua san sang"); return false; }
  if (!offlineBuffersReady && !allocateOfflineBuffers()) {
    catalogJobFail(out, "fail-cache-buffers", "Khong cap phat duoc cache HEAP/PSRAM");
    return false;
  }
  in = CatalogJobInput();
  // Normalize SERVER_BASE so a saved URL ending in '/' does not create '//api/...'.
  String base = String(SERVER_BASE);
  base.trim();
  while (base.endsWith("/")) base.remove(base.length() - 1);
  // Ask the server for exactly what fits: it chooses and orders the rows.
  safeCopy(in.url, sizeof(in.url), (base + "/api/kiosk/offline-snapshot?working_set=1&capacity=" +
                                    String(static_cast<unsigned>(operationCacheCapacity))).c_str());
  safeCopy(in.stationCode, sizeof(in.stationCode), STATION_CODE);
  safeCopy(in.deviceId, sizeof(in.deviceId), DEVICE_ID);
  safeCopy(in.deviceUuid, sizeof(in.deviceUuid), DEVICE_UUID);
  safeCopy(in.token, sizeof(in.token), rt.kioskToken);
  safeCopy(in.wifiSsid, sizeof(in.wifiSsid), WIFI_SSID);
  in.workerCapacity = workerCacheCapacity;
  in.operationCapacity = operationCacheCapacity;
  safeCopy(in.lastGeneratedAt, sizeof(in.lastGeneratedAt), lastWorkingSetGeneratedAt);
  const bool usePsram = psramFound() && ESP.getFreePsram() > 256U * 1024U;
  in.allocCaps = usePsram ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  in.kick = kick;
  in.owner = &catalogJobOwner;
  catalogJobServerGeneration = serverChangeGeneration;  // same moment as the url/token snapshot
  return true;
}

// loopTask only. Publishes (or discards) a finished job and releases the slot.
static bool applyCatalogJob(CatalogJobOutput& out, String& message, uint16_t& workersLoaded,
                            uint16_t& operationsLoaded, bool discard) {
  catalogDebug = CatalogDebugState();
  catalogDebug.stage = out.stage;
  catalogDebug.url = catalogJobInput.url;
  catalogDebug.contentType = out.contentType;
  catalogDebug.preview = out.preview;
  catalogDebug.parseError = out.parseError;
  catalogDebug.httpStatus = out.httpStatus;
  catalogDebug.declaredLength = out.declaredLength;
  catalogDebug.written = out.written;
  catalogDebug.actualLength = out.actualLength;
  catalogDebug.workersJson = out.workersJson;
  catalogDebug.operationsJson = out.operationsJson;
  catalogDebug.elapsedMs = out.elapsedMs;
  catalogDebug.freeHeapBefore = out.freeHeapBefore;
  catalogDebug.freeHeapAfter = out.freeHeapAfter;
  catalogDebug.freePsramBefore = out.freePsramBefore;
  catalogDebug.freePsramAfter = out.freePsramAfter;
  for (uint8_t i = 0; i < out.logCount; ++i) remoteLogf("%s", out.logs[i]);
  workersLoaded = 0; operationsLoaded = 0;
  const bool publish = out.ok && out.filesStaged && out.workers && out.operations && !discard;
  if (!publish) {
    freeCatalogJobArrays(out);
    LittleFS.remove(WORKER_CACHE_STAGED_FILE);
    LittleFS.remove(OP_CACHE_STAGED_FILE);
    message = discard && out.ok ? String("Bo ket qua catalog qua han; giu cache cu") : String(out.message);
    if (discard && out.ok) { catalogDebug.stage = "discarded-stale"; ++catalogJobDiscardedCount; }
    remoteLogf("CATALOG KEEP-OLD-CACHE reason=%s", message.c_str());
    return false;
  }
  // Files first (each rename is atomic in LittleFS), then memory: both sides
  // hold a complete, sealed snapshot at every step.
  // LittleFS rename replaces an existing file atomically; only if that is
  // refused fall back to remove + rename (no power-loss gap on the normal path).
  auto replaceFile = [](const char* staged, const char* live) {
    if (LittleFS.rename(staged, live)) return true;
    LittleFS.remove(live);
    return LittleFS.rename(staged, live);
  };
  const bool wn = replaceFile(WORKER_CACHE_STAGED_FILE, WORKER_CACHE_FILE);
  const bool on = replaceFile(OP_CACHE_STAGED_FILE, OP_CACHE_FILE);
  CachedWorker* oldWorkers = workerCache;
  CachedOperation* oldOperations = operationCache;
  workerCache = out.workers; workerCacheCount = out.workerCount;
  operationCache = out.operations; operationCacheCount = out.operationCount;
  out.workers = nullptr; out.operations = nullptr;
  if (oldWorkers) heap_caps_free(oldWorkers);
  if (oldOperations) heap_caps_free(oldOperations);
  safeCopy(offlineSnapshotRevision, sizeof(offlineSnapshotRevision), out.revision);
  if (out.generatedAt[0]) safeCopy(lastWorkingSetGeneratedAt, sizeof(lastWorkingSetGeneratedAt), out.generatedAt);
  prefs.begin("mesflow", false); prefs.putString("snap_rev", offlineSnapshotRevision); prefs.end();
  workersLoaded = workerCacheCount; operationsLoaded = operationCacheCount;
  catalogDebug.workersLoaded = workersLoaded;
  catalogDebug.operationsLoaded = operationsLoaded;
  catalogDebug.stage = (wn && on) ? "success" : "success-file-rename-failed";
  ++catalogJobAppliedCount;
  message = String(out.message) + "; " + catalogJobInput.url;
  remoteLogf("CATALOG OK workers=%u operations=%u bytes=%u ms=%lu files=%d/%d", workersLoaded, operationsLoaded,
             static_cast<unsigned>(out.actualLength), static_cast<unsigned long>(out.elapsedMs), wn, on);
  Serial.printf("[CATALOG] workers=%u operations=%u bytes=%u ms=%lu applied=background\n", workersLoaded,
                operationsLoaded, static_cast<unsigned>(out.actualLength), static_cast<unsigned long>(out.elapsedMs));
  return true;
}

// Synchronous refresh (no-PSRAM fallback and host harnesses): same job, same
// apply, on loopTask with progress-gated watchdog feeding.
static bool refreshCatalogFromMes(String& message, uint16_t& workersLoaded, uint16_t& operationsLoaded) {
  workersLoaded = 0; operationsLoaded = 0;
  if (!catalogJobOwner.tryBegin(millis())) { message = "Catalog dang cap nhat"; return false; }
  bool ok = prepareCatalogJob(catalogJobInput, catalogJobOutput, feedCatalogProgressWatchdog);
  if (ok) runCatalogJob(catalogJobInput, catalogJobOutput);
  catalogJobOwner.finish(catalogJobOutput.ok, millis());
  ok = applyCatalogJob(catalogJobOutput, message, workersLoaded, operationsLoaded, false);
  catalogJobOwner.consume();
  return ok;
}

static void catalogJobTask(void*) {
  runCatalogJob(catalogJobInput, catalogJobOutput);
  catalogJobOwner.finish(catalogJobOutput.ok, millis());
  vTaskDelete(nullptr);
}

// Background refresh: loopTask only claims the slot, snapshots inputs and
// starts the worker; scanning, LCD, heartbeat and web keep running.
static bool startCatalogRefreshAsync(String& message) {
  if (!psramFound()) { message = "no PSRAM: synchronous refresh only"; return false; }
  if (otaCheckTaskRunning || otaInstallInProgress) { message = "OTA dang chay"; return false; }
  if (!backgroundMemoryAllowed()) { message = "Thieu bo nho cho catalog"; return false; }
  if (!catalogJobOwner.tryBegin(millis())) { message = "Catalog dang cap nhat"; return false; }
  if (!prepareCatalogJob(catalogJobInput, catalogJobOutput, nullptr)) {
    catalogJobOwner.finish(false, millis());
    message = catalogJobOutput.message;
    return true;  // FAILED result is serviced (and logged) by the loop
  }
  // HTTPS + ArduinoJson: same stack/core/priority as the existing OTA check task.
  if (xTaskCreatePinnedToCore(catalogJobTask, "mesflow-catalog", 24576, nullptr, 1, nullptr, 0) != pdPASS) {
    catalogJobFail(catalogJobOutput, "fail-task-create", "Khong tao duoc tac vu catalog");
    catalogJobOwner.finish(false, millis());
  }
  message = "queued";
  return true;
}

// loopTask, every iteration: O(1) unless a finished result is waiting.
static void serviceCatalogJob() {
  const mfcatjob::State state = catalogJobOwner.state();
  if (state == mfcatjob::State::IDLE || state == mfcatjob::State::RUNNING) {
    if (state == mfcatjob::State::RUNNING &&
        (otaInstallInProgress || catalogJobServerGeneration != serverChangeGeneration))
      catalogJobOwner.requestCancel();
    return;
  }
  const uint32_t now = millis();
  // A result fetched from the previous server is never published for the new one.
  const bool serverChanged = catalogJobServerGeneration != serverChangeGeneration;
  const bool discard = catalogJobOwner.readyExpired(now) || serverChanged;
  if (state == mfcatjob::State::READY && !discard) {
    mfcatjob::ApplyInputs in;
    in.uiReady = uiState == UiState::READY;
    in.pendingTransaction = hasPendingTransaction();
    in.scannerDispatchInProgress = scannerDispatchInProgress;
    in.scannerFramePending = scannerFrameObservedBytes > 0;
    in.otaInstalling = otaInstallInProgress;
    if (!mfcatjob::applyAllowed(in)) return;
  }
  String message; uint16_t workers = 0, operations = 0;
  const bool ok = applyCatalogJob(catalogJobOutput, message, workers, operations, discard);
  catalogJobOwner.consume();
  if (ok) {
    lastCatalogAutoRefreshAt = now;
    Serial.printf("[OFFLINE] snapshot revision=%s workers=%u operations=%u\n", offlineSnapshotRevision, workers, operations);
  } else {
    Serial.printf("[OFFLINE] snapshot refresh failed: %s\n", message.c_str());
  }
}

// ---- Origin-bound local data (#60) ----
static const char* EVENT_LOG_PREV_ORIGIN_FILE = "/offline_events.prev_origin.log";
static const char* EVENT_LOG_PREV_ORIGIN_BAK_FILE = "/offline_events.prev_origin.bak";
static const char* ACTION_QUEUE_QUARANTINE_PATH = "/kiosk_action_queue.prev_origin.jsonl";

static bool removeIfPresent(const char* path) {
  if (!LittleFS.exists(path)) return true;
  LittleFS.remove(path);
  return !LittleFS.exists(path);
}
static bool moveAside(const char* from, const char* to) {
  if (!LittleFS.exists(from)) return true;
  if (!removeIfPresent(to)) return false;
  return LittleFS.rename(from, to) && !LittleFS.exists(from);
}

static bool purgeCatalogCacheFiles() {
  workerCacheCount = 0; operationCacheCount = 0;   // RAM first: never served again
  if (!LittleFS.begin(false)) return false;
  bool ok = removeIfPresent(WORKER_CACHE_FILE) && removeIfPresent(OP_CACHE_FILE);
  ok &= removeIfPresent(WORKER_CACHE_STAGED_FILE) && removeIfPresent(OP_CACHE_STAGED_FILE);
  ok &= removeIfPresent(CATALOG_TEMP_PATH);
  ok &= removeIfPresent((String(WORKER_CACHE_FILE) + ".tmp").c_str());
  ok &= removeIfPresent((String(OP_CACHE_FILE) + ".tmp").c_str());
  return ok;
}

// The old server's diagnostics are never sent to the new one. Kept aside (one
// generation) for forensics, not deleted.
static bool quarantineTelemetryQueue() {
  if (!LittleFS.begin(false)) return false;
  bool ok = moveAside(ACTION_QUEUE_PATH, ACTION_QUEUE_QUARANTINE_PATH);
  ok &= removeIfPresent(ACTION_QUEUE_TMP_PATH) && removeIfPresent(ACTION_QUEUE_BAK_PATH);
  return ok;
}

// Everything on the kiosk that belongs to one server. Called by the switch
// journal (commit and boot replay: idempotent) and by the boot origin check.
static bool purgeOriginBoundLocalData() {
  offlineSessionCount = 0; clearOpenOps();
  pendingOfflineCountCacheValid = false;
  safeCopy(offlineSnapshotRevision, sizeof(offlineSnapshotRevision), "unknown");
  bool ok = purgeCatalogCacheFiles();
  if (!ok) return false;
  ok &= removeIfPresent(SESSION_FILE) && removeIfPresent((String(SESSION_FILE) + ".tmp").c_str());
  // Business journal: unsent records refuse the switch before the commit, so
  // only acknowledged history is left. Archived, never deleted, never synced.
  ok &= moveAside(EVENT_LOG_FILE, EVENT_LOG_PREV_ORIGIN_FILE);
  ok &= moveAside(EVENT_LOG_BAK_FILE, EVENT_LOG_PREV_ORIGIN_BAK_FILE);
  ok &= removeIfPresent(EVENT_LOG_TMP_FILE);
  ok &= quarantineTelemetryQueue();
  Preferences cred;
  if (cred.begin("mesflow", false)) { cred.remove("snap_rev"); ok &= !cred.isKey("snap_rev"); cred.end(); }
  else ok = false;
  return ok;
}

static void handleCatalogDebugApi() {
  DynamicJsonDocument doc(4096);
  doc["version"] = APP_VERSION;
  doc["stage"] = catalogDebug.stage;
  doc["url"] = catalogDebug.url;
  doc["http_status"] = catalogDebug.httpStatus;
  doc["content_type"] = catalogDebug.contentType;
  doc["declared_length"] = catalogDebug.declaredLength;
  doc["written"] = catalogDebug.written;
  doc["actual_length"] = catalogDebug.actualLength;
  doc["preview"] = catalogDebug.preview;
  doc["parse_error"] = catalogDebug.parseError;
  doc["workers_json"] = catalogDebug.workersJson;
  doc["operations_json"] = catalogDebug.operationsJson;
  doc["workers_loaded"] = catalogDebug.workersLoaded;
  doc["operations_loaded"] = catalogDebug.operationsLoaded;
  doc["elapsed_ms"] = catalogDebug.elapsedMs;
  doc["free_heap_before"] = catalogDebug.freeHeapBefore;
  doc["free_heap_after"] = catalogDebug.freeHeapAfter;
  doc["free_psram_before"] = catalogDebug.freePsramBefore;
  doc["free_psram_after"] = catalogDebug.freePsramAfter;
  doc["job_state"] = mfcatjob::stateName(catalogJobOwner.state());
  doc["job_bytes"] = catalogJobOwner.bytes();
  doc["job_age_ms"] = catalogJobOwner.busy() ? millis() - catalogJobOwner.startedAt() : 0;
  doc["job_overdue"] = catalogJobOwner.overdue(millis());
  doc["job_starts"] = catalogJobOwner.starts();
  doc["job_applied"] = catalogJobAppliedCount;
  doc["job_discarded"] = catalogJobDiscardedCount;
  doc["temp_exists"] = !catalogJobOwner.running() && LittleFS.exists(CATALOG_TEMP_PATH);
  doc["temp_size"] = !catalogJobOwner.running() && LittleFS.exists(CATALOG_TEMP_PATH) ? LittleFS.open(CATALOG_TEMP_PATH, "r").size() : 0;
  doc["logs"] = remoteLogsText();
  String body; serializeJsonPretty(doc, body);
  provisionWeb.send(200, "application/json; charset=utf-8", body);
}

static void handleCatalogRawApi() {
  if (catalogJobOwner.running()) { provisionWeb.send(409, "text/plain", "Catalog refresh in progress"); return; }
  if (!LittleFS.exists(CATALOG_TEMP_PATH)) { provisionWeb.send(404, "text/plain", "No catalog raw file. Run catalog refresh first."); return; }
  File f = LittleFS.open(CATALOG_TEMP_PATH, "r");
  if (!f) { provisionWeb.send(500, "text/plain", "Cannot open catalog raw file"); return; }
  provisionWeb.streamFile(f, "application/json");
  f.close();
}

static void handleCatalogRefreshApi() {
  // PSRAM boards: start the background refresh and return immediately; the
  // outcome appears in /api/device/catalog-debug (job_state, stage, logs).
  if (psramFound()) {
    String message; const bool queued = startCatalogRefreshAsync(message);
    DynamicJsonDocument doc(384); doc["ok"]=queued; doc["queued"]=queued; doc["message"]=message;
    doc["job_state"]=mfcatjob::stateName(catalogJobOwner.state());
    String body; serializeJson(doc,body); provisionWeb.send(queued?202:409,"application/json",body);
    return;
  }
  String message; uint16_t workersLoaded=0, operationsLoaded=0; bool ok=refreshCatalogFromMes(message,workersLoaded,operationsLoaded);
  DynamicJsonDocument doc(512); doc["ok"]=ok; doc["message"]=message; doc["workers"]=workersLoaded; doc["operations"]=operationsLoaded; doc["source"]=String(SERVER_BASE)+"/api/demo-codes";
  String body; serializeJson(doc,body); provisionWeb.send(ok?200:502,"application/json",body);
}

static void handleTestDataApi() {
  DynamicJsonDocument doc(24576);
  doc["ok"] = true;
  JsonArray workers = doc.createNestedArray("workers");
  for (uint16_t i = 0; i < workerCacheCount && i < 40; ++i) {
    JsonObject x = workers.createNestedObject();
    x["qr"] = workerCache[i].qr; x["code"] = workerCache[i].code; x["name"] = workerCache[i].name;
  }
  JsonArray operations = doc.createNestedArray("operations");
  for (uint16_t i = 0; i < operationCacheCount && i < 80; ++i) {
    JsonObject x = operations.createNestedObject();
    x["qr"] = operationCache[i].qr; x["name"] = operationCache[i].name; x["po"] = operationCache[i].po; x["part"] = operationCache[i].part;
  }
  doc["ui_state"] = stateName(uiState);
  String body; serializeJson(doc, body);
  provisionWeb.send(200, "application/json", body);
}

void startLanProvisioning() {
  if (lanProvisionActive || WiFi.status() != WL_CONNECTED) return;
  refreshProvisionToken();
  // WebServer.stop() retains handlers across portal entry/cancel cycles.
  static bool routesRegistered = false;
  if (!routesRegistered) {
    const char* headers[] = {"X-Provision-Token"};
    provisionWeb.collectHeaders(headers, 1);
    provisionWeb.on("/", HTTP_GET, [](){ provisionWeb.send(200, "text/html; charset=utf-8", webConsolePage()); });
    provisionWeb.on("/api/device/info", HTTP_GET, [](){ sendDeviceInfo(provisionWeb); });
    provisionWeb.on("/api/device/health", HTTP_GET, handleDeviceHealthApi);
    provisionWeb.on("/console", HTTP_GET, [](){ provisionWeb.send(200, "text/html; charset=utf-8", webConsolePage()); });
    provisionWeb.on("/api/device/console", HTTP_POST, handleRemoteConsoleApi);
    provisionWeb.on("/api/device/test-data", HTTP_GET, handleTestDataApi);
    provisionWeb.on("/api/device/catalog-refresh", HTTP_POST, handleCatalogRefreshApi);
    provisionWeb.on("/api/device/catalog-debug", HTTP_GET, handleCatalogDebugApi);
    provisionWeb.on("/api/device/catalog-raw", HTTP_GET, handleCatalogRawApi);
#if MESFLOW_UI_SCREENSHOT
    provisionWeb.on("/debug/screenshot", HTTP_GET, handleDebugScreenshot);
    provisionWeb.on("/debug/ui-state", HTTP_GET, handleDebugUiState);
    provisionWeb.on("/debug/screens", HTTP_GET, handleDebugScreens);
    provisionWeb.on("/debug/show-screen", HTTP_GET, handleDebugShowScreen);
#endif
    provisionWeb.on("/api/device/provision", HTTP_POST, handleLanProvision);
    provisionWeb.on("/api/device/reboot", HTTP_POST, [](){
      if (!provisionAuthorized()) { provisionWeb.send(403, "application/json", "{\"ok\":false}"); return; }
      provisionWeb.send(200, "application/json", "{\"ok\":true}"); delay(300); ESP.restart();
    });
    routesRegistered = true;
  }
  provisionWeb.begin();
  discoveryUdp.begin(DISCOVERY_PORT);
  String host = buildMdnsHostname();
  safeCopy(mdnsHostname, sizeof(mdnsHostname), host.c_str());
  if (MDNS.begin(host.c_str())) {
    mdnsReady = true;
    MDNS.addService("mesflow-kiosk", "tcp", PROVISION_HTTP_PORT);
    MDNS.addServiceTxt(String("mesflow-kiosk"), String("tcp"), String("device_id"), String(DEVICE_ID));
    MDNS.addServiceTxt(String("mesflow-kiosk"), String("tcp"), String("firmware"), String(APP_VERSION));
  } else mdnsReady = false;
  lanProvisionActive = true;
  Serial.printf("[WEB] Console http://%s:%u/  mDNS=http://%s.local:%u/\n", WiFi.localIP().toString().c_str(), PROVISION_HTTP_PORT, host.c_str(), PROVISION_HTTP_PORT);
  remoteLogf("WEB CONSOLE http://%s:%u/", WiFi.localIP().toString().c_str(), PROVISION_HTTP_PORT);
}

static void broadcastDiscovery() {
  if (!lanProvisionActive || WiFi.status() != WL_CONNECTED) return;
  DynamicJsonDocument doc(1024);
  doc["type"] = "mesflow_kiosk_discovery";
  doc["device_id"] = DEVICE_ID;
  doc["device_uuid"] = DEVICE_UUID;
  doc["device_name"] = DEVICE_NAME;
  doc["station_code"] = STATION_CODE;
  doc["firmware"] = APP_VERSION;
  doc["mac"] = WiFi.macAddress();
  doc["ip"] = WiFi.localIP().toString();
  doc["http_port"] = PROVISION_HTTP_PORT;
  doc["configured"] = rt.bound;
  doc["rssi"] = WiFi.RSSI();
  if (maintenanceMode) doc["provision_token"] = provisionToken;  // only with physical presence
  char body[1024]; size_t len = serializeJson(doc, body, sizeof(body));
  IPAddress broadcast = WiFi.localIP();
  IPAddress mask = WiFi.subnetMask();
  for (uint8_t i = 0; i < 4; ++i) broadcast[i] = WiFi.localIP()[i] | static_cast<uint8_t>(~mask[i]);
  discoveryUdp.beginPacket(broadcast, DISCOVERY_PORT);
  discoveryUdp.write(reinterpret_cast<const uint8_t*>(body), len);
  discoveryUdp.endPacket();
}

void serviceDeviceManagement() {
  if (setupPortalActive) {
    captiveDns.processNextRequest();
    setupWeb.handleClient();
    delay(2);
    return;
  }
  if (WiFi.status() == WL_CONNECTED) {
    if (!lanProvisionActive) startLanProvisioning();
    provisionWeb.handleClient();
    if (millis() - lastDiscoveryAt >= DISCOVERY_INTERVAL_MS) {
      lastDiscoveryAt = millis();
      broadcastDiscovery();
    }
  }
}

String waitLabel(const char* base, uint8_t frame) {
  String label = base ? String(base) : String("");
  uint8_t dots = frame % 4;
  for (uint8_t i = 0; i < dots; ++i) label += ".";
  return label;
}

void drawAnimatedHeader(const char* base, uint8_t frame, uint16_t color = C_TEXT) {
  // Chi ve lai vung tieu de de tao hieu ung, tranh chop toan man hinh.
  tft.fillRect(0, 37, SW, 63, C_BG);
  String label = waitLabel(base, frame);
  printCenteredFit(label.c_str(), 57, 3, color, true);
}

bool touchReadRegister(uint8_t reg, uint8_t* data, size_t len) {
#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  (void)reg; (void)data; (void)len;
  return false;
#else
  touchWire.beginTransmission(TOUCH_ADDR);
  touchWire.write(reg);
  if (touchWire.endTransmission(false) != 0) return false;
  size_t got = touchWire.requestFrom((int)TOUCH_ADDR, (int)len);
  if (got != len) { while (touchWire.available()) touchWire.read(); return false; }
  for (size_t i = 0; i < len; ++i) data[i] = touchWire.read();
  return true;
#endif
}

bool initTouch() {
#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  touchAvailable = false;
  Serial.println("[TOUCH] DISABLED: JC compile-only profile has no verified touch wiring.");
  return false;
#else
  pinMode(TOUCH_RST, OUTPUT);
  pinMode(TOUCH_INT, INPUT_PULLUP);

  // FT6336G reset: hold low, release, then allow controller to boot.
  digitalWrite(TOUCH_RST, LOW);
  delay(20);
  digitalWrite(TOUCH_RST, HIGH);
  delay(180);

  touchWire.begin(TOUCH_SDA, TOUCH_SCL, 100000);
  delay(10);

  Serial.printf("[I2C] Touch bus SDA=%d SCL=%d\n", TOUCH_SDA, TOUCH_SCL);
  bool foundAny = false;
  for (uint8_t addr = 1; addr < 127; ++addr) {
    touchWire.beginTransmission(addr);
    if (touchWire.endTransmission() == 0) {
      foundAny = true;
      Serial.printf("[I2C] Found device: 0x%02X%s\n", addr,
                    addr == TOUCH_ADDR ? " (FT6336G expected)" : "");
    }
    delay(1);
  }
  if (!foundAny) Serial.println("[I2C] No devices found on touch bus");

  touchWire.beginTransmission(TOUCH_ADDR);
  touchAvailable = (touchWire.endTransmission() == 0);

  if (touchAvailable) {
    uint8_t chipId = 0, fwId = 0, vendorId = 0;
    bool chipOk = touchReadRegister(0xA3, &chipId, 1);
    bool fwOk = touchReadRegister(0xA6, &fwId, 1);
    bool vendorOk = touchReadRegister(0xA8, &vendorId, 1);
    Serial.printf("[TOUCH] FT6336G READY addr=0x%02X INT=%d", TOUCH_ADDR, digitalRead(TOUCH_INT));
    if (chipOk) Serial.printf(" chip=0x%02X", chipId);
    if (fwOk) Serial.printf(" fw=0x%02X", fwId);
    if (vendorOk) Serial.printf(" vendor=0x%02X", vendorId);
    Serial.println();
    remoteLogf("TOUCH FT6336G READY addr=0x%02X chip=0x%02X fw=0x%02X", TOUCH_ADDR, chipId, fwId);
  } else {
    Serial.printf("[TOUCH] FT6336G NOT FOUND at 0x%02X; check SDA/SCL/RST/power\n", TOUCH_ADDR);
    remoteLogf("TOUCH FT6336G NOT FOUND addr=0x%02X", TOUCH_ADDR);
  }
  return touchAvailable;
#endif
}

bool readTouchPoint(uint16_t& x, uint16_t& y) {
  if (!touchAvailable) return false;
  uint8_t b[5] = {0};
  // FT6336G: 0x02=touch count, 0x03..0x06=point-1 X/Y high+low.
  if (!touchReadRegister(0x02, b, sizeof(b))) return false;
  if ((b[0] & 0x0F) == 0) return false;
  uint16_t rawX = ((uint16_t)(b[1] & 0x0F) << 8) | b[2];
  uint16_t rawY = ((uint16_t)(b[3] & 0x0F) << 8) | b[4];
  // LCD rotation 0: FT6336G raw coordinates are expected in 240x320 portrait.
  x = constrain(rawX, 0, SW - 1);
  y = constrain(rawY, 0, SH - 1);
  return true;
}

bool pointIn(int16_t x, int16_t y, int16_t bx, int16_t by, int16_t bw, int16_t bh) {
  return x >= bx && x < bx + bw && y >= by && y < by + bh;
}

void drawTouchButton(int16_t x, int16_t y, int16_t w, int16_t h,
                     const char* label, uint16_t accent, uint16_t count = 0) {
  tft.fillRoundRect(x, y, w, h, 6, C_PANEL);
  tft.drawRoundRect(x, y, w, h, 6, accent);
  printCentered(label, x + w / 2, y + 8, 1, C_TEXT, true);
  if (count) {
    char n[12]; snprintf(n, sizeof(n), "%u", count);
    printCentered(n, x + w / 2, y + 24, 1, accent, true);
  }
}

void drawTouchTestScreen() {
  tft.fillScreen(C_BG);
  printCenteredFit("KIỂM TRA CẢM ỨNG", 12, 2, C_INFO, true);
  char stat[42]; snprintf(stat, sizeof(stat), "LAN CHAM: %lu  X:%u Y:%u", (unsigned long)touchCount, touchX, touchY);
  printCenteredFit(stat, 36, 1, C_MUTED, false);

  drawTouchButton(10, 58, 102, 48, "NUT 1", C_INFO, touchButtonCount[0]);
  drawTouchButton(128, 58, 102, 48, "NUT 2", C_OK, touchButtonCount[1]);
  drawTouchButton(10, 116, 102, 48, "NUT 3", C_WARN, touchButtonCount[2]);
  drawTouchButton(128, 116, 102, 48, "NUT 4", C_ERR, touchButtonCount[3]);

  printText(12, 181, "VUỐT THANH:", 1, C_MUTED, true);
  tft.drawRoundRect(12, 198, 216, 22, 5, C_PANEL_2);
  int16_t fillW = map(touchSliderValue, 0, 100, 0, 212);
  if (fillW > 0) tft.fillRoundRect(14, 200, fillW, 18, 4, C_INFO);
  char pct[12]; snprintf(pct, sizeof(pct), "%d%%", touchSliderValue);
  printCentered(pct, SW / 2, 204, 1, C_TEXT, true);

  tft.drawRect(12, 231, 150, 66, C_PANEL_2);
  printText(17, 236, "VẼ/KÉO TAY Ở ĐÂY", 1, C_MUTED, false);
  drawTouchButton(174, 231, 56, 66, "THOAT", C_WARN);
  printCenteredFit("Chạm nút, vuốt và vẽ để kiểm tra", 304, 1, C_MUTED, false);
}

void refreshTouchTestHeader() {
  tft.fillRect(0, 28, SW, 25, C_BG);
  char stat[42]; snprintf(stat, sizeof(stat), "LAN CHAM: %lu  X:%u Y:%u", (unsigned long)touchCount, touchX, touchY);
  printCenteredFit(stat, 36, 1, C_MUTED, false);
}

void handleTouch() {
  uint16_t x = 0, y = 0;
  bool down = readTouchPoint(x, y);
  if (setupTouchReleaseRequired) {
    if (!down) setupTouchReleaseRequired = false;
    touchWasDown = down;
    cancelTouchActive = false;
    return;
  }
  if (!down) { touchWasDown = false; return; }
  touchX = x; touchY = y;

  if (uiState == UiState::TOUCH_TEST) {
    // Continuous zones: slider and drawing pad.
    if (pointIn(x, y, 12, 194, 216, 32)) {
      touchSliderValue = constrain(map((int)x, 14, 226, 0, 100), 0, 100);
      tft.fillRect(13, 199, 214, 20, C_BG);
      tft.drawRoundRect(12, 198, 216, 22, 5, C_PANEL_2);
      int16_t fillW = map(touchSliderValue, 0, 100, 0, 212);
      if (fillW > 0) tft.fillRoundRect(14, 200, fillW, 18, 4, C_INFO);
      char pct[12]; snprintf(pct, sizeof(pct), "%d%%", touchSliderValue);
      printCentered(pct, SW / 2, 204, 1, C_TEXT, true);
    } else if (pointIn(x, y, 13, 232, 148, 64)) {
      tft.fillCircle(x, y, 2, C_INFO);
    }
  }

  lastUserActionAt = millis();
  const bool cancellable = uiState != UiState::READY && uiState != UiState::TOUCH_TEST;
  const bool inCancelZone = pointIn(x, y, 0, 270, 90, 50);
  if (cancellable && inCancelZone) {
    if (!cancelTouchActive) {
      cancelTouchActive = true;
      cancelTouchStartedAt = millis();
    } else if (millis() - cancelTouchStartedAt >= UI_CANCEL_HOLD_MS) {
      cancelTouchActive = false;
      recoverUiFromStuck("USER_HOLD_CANCEL", true);
      return;
    }
  } else {
    cancelTouchActive = false;
  }

  if (touchWasDown) return;
  touchWasDown = true;
  ++touchCount;
  remoteLogf("TOUCH x=%u y=%u state=%s", x, y, stateName(uiState));

  // The error footer is a normal tap target. A short tap must be enough to
  // return to the employee-card scan screen; long-hold remains supported.
  if (uiState == UiState::ERROR_STATE && inCancelZone) {
    recoverUiFromStuck("USER_TAPPED_ERROR_BACK", true);
    return;
  }

  if (uiState != UiState::TOUCH_TEST) return;

  if (pointIn(x, y, 10, 58, 102, 48)) { ++touchButtonCount[0]; drawTouchButton(10,58,102,48,"NUT 1",C_INFO,touchButtonCount[0]); }
  else if (pointIn(x, y, 128, 58, 102, 48)) { ++touchButtonCount[1]; drawTouchButton(128,58,102,48,"NUT 2",C_OK,touchButtonCount[1]); }
  else if (pointIn(x, y, 10, 116, 102, 48)) { ++touchButtonCount[2]; drawTouchButton(10,116,102,48,"NUT 3",C_WARN,touchButtonCount[2]); }
  else if (pointIn(x, y, 128, 116, 102, 48)) { ++touchButtonCount[3]; drawTouchButton(128,116,102,48,"NUT 4",C_ERR,touchButtonCount[3]); }
  else if (pointIn(x, y, 174, 231, 56, 66)) { setUi(UiState::READY); return; }
  refreshTouchTestHeader();
}

static const char* lastScanResultShort(mfls::Result result) {
  switch (result) {
    case mfls::Result::LOOKUP: return "DANG TRA CUU";
    case mfls::Result::SUCCESS: return "HTTP 200";
    case mfls::Result::NOT_FOUND: return "404 KHONG TIM";
    case mfls::Result::API_ERROR: return "LOI API";
    case mfls::Result::REJECTED: return "TU CHOI";
    case mfls::Result::REST: return "TAM NGHI";
    case mfls::Result::UNKNOWN: return "QR KHONG NHAN";
    case mfls::Result::FRAME_ERROR: return "FRAME LOI";
    case mfls::Result::DUPLICATE: return "QUET LAP";
    case mfls::Result::SAFE_MODE: return "SAFE MODE";
    default: return "WAIT";
  }
}

static uint16_t lastScanResultColor(mfls::Result result) {
  if (result == mfls::Result::SUCCESS) return C_OK;
  if (result == mfls::Result::NOT_FOUND || result == mfls::Result::API_ERROR ||
      result == mfls::Result::FRAME_ERROR || result == mfls::Result::REJECTED) return C_ERR;
  if (result == mfls::Result::REST || result == mfls::Result::LOOKUP ||
      result == mfls::Result::SAFE_MODE) return C_WARN;
  return C_MUTED;
}

static const char* lastScanSourceShort(mfls::Source source) {
  switch (source) {
    case mfls::Source::UART: return "UART";
    case mfls::Source::USB_VIRTUAL: return "USB-V";
    case mfls::Source::USB_SERIAL: return "USB-S";
    case mfls::Source::KEYPAD: return "KEY";
  }
  return "?";
}

static void drawLastScanHeaderRow() {
  lastScanRenderCache.setScreenOwner(lastScanDisplayOwnsScreen());
  if (!lastScanRenderCache.ownsScreen()) return;
  char preview[16]; safeCopy(preview, sizeof(preview), lastScan.summary.preview);
  if (strncmp(preview, "EMP ", 4) == 0) memmove(preview + 3, preview + 4, strlen(preview + 4) + 1);
  else if (strncmp(preview, "OPID ", 5) == 0) {
    memmove(preview + 2, preview + 5, strlen(preview + 5) + 1);
    preview[0] = 'I'; preview[1] = 'D';
  }
  char row[64];
  const uint32_t now = millis();
  const bool privacyExpired = lastScan.count && now - lastScan.atMs >= 60000UL;
  const bool hasPreview = lastScan.count && !privacyExpired;
  const char* result = scannerSuppressed ? "TAM NGHI QUET" : lastScanResultShort(lastScan.result);
  if (!lastScan.count) {
    if (scannerSuppressed)
      snprintf(row, sizeof(row), "TAM NGHI QUET %02u:%02u-%02u:%02u · CHUA CO FRAME",
               scannerRest.start / 60, scannerRest.start % 60,
               scannerRest.end / 60, scannerRest.end % 60);
    else snprintf(row, sizeof(row), "UART CHUA NHAN MA · %lu BYTE",
                  static_cast<unsigned long>(scannerByteCount));
  } else if (!scannerSuppressed && lastScan.result == mfls::Result::UNKNOWN) {
    mfls::formatUnknownStatusRow(row, sizeof(row), lastScan.source,
                                 lastScan.frameBytes, 0);
  } else if (hasPreview) {
    const char* source = lastScanSourceShort(lastScan.source);
    snprintf(row, sizeof(row), "%s %s %s %uB", source, preview, result,
             static_cast<unsigned>(lastScan.frameBytes));
  } else {
    snprintf(row, sizeof(row), "%s LAST %uB %s", lastScanSourceShort(lastScan.source),
             static_cast<unsigned>(lastScan.frameBytes), result);
  }
  const uint16_t color = lastScanResultColor(scannerSuppressed ? mfls::Result::REST : lastScan.result);
  const mflcd::Rect& box = HEADER_LAYOUT.lastScan.bounds;
  lastScanRenderCache.paintHeader(row, color, [&]() {
    tft.fillRect(0, box.y, SW, box.height, C_BG);
    drawTextBox(row, box.x, box.y, box.width, box.height,
                HEADER_LAYOUT.lastScan.maxScale, HEADER_LAYOUT.lastScan.minScale, 1,
                TextAlign::LEFT, color, true);
  });
}

static bool lastScanDisplayOwnsScreen() {
  const mflcd::ScreenOwner screen =
      uiState == UiState::BOOT ? mflcd::ScreenOwner::BOOT :
      uiState == UiState::WIFI ? mflcd::ScreenOwner::WIFI_SETUP :
      uiState == UiState::BINDING ? mflcd::ScreenOwner::BINDING :
      uiState == UiState::TOUCH_TEST ? mflcd::ScreenOwner::TOUCH_DIAGNOSTIC :
                                      mflcd::ScreenOwner::PRODUCTION;
  return mflcd::lastScanMayDraw(
      screen, {maintenanceMode, setupPortalActive, keypadTestActive,
               keypadCalibrationRequested || keypadCalibrationInProgress,
               recoveryMenuActive, recoveryCountdownShown >= 0,
               enrollmentPending, otaInstallInProgress});
}

static void refreshLastScanDisplay() {
  lastScanRenderCache.setScreenOwner(lastScanDisplayOwnsScreen());
  if (!lastScanRenderCache.ownsScreen()) return;
  drawLastScanHeaderRow();
  if (uiState == UiState::READY) drawLastScanReadyDetail();
}

static void drawFirmwareBuildLabel() {
  const char* suffix = strrchr(FW_BUILD_ID, '.');
  suffix = suffix ? suffix + 1 : FW_BUILD_ID;
  if (*suffix == 'g') ++suffix;
  char label[24];
  snprintf(label, sizeof(label), "%.6s %.6s", FW_VERSION, suffix);
  const mflcd::Rect& box = HEADER_LAYOUT.build.bounds;
  tft.fillRect(box.x, box.y, box.width, box.height, C_BG);
  drawTextBox(label, box.x, box.y, box.width, box.height,
              HEADER_LAYOUT.build.maxScale, HEADER_LAYOUT.build.minScale, 1,
              TextAlign::LEFT, C_MUTED, false);
}

static void serviceLastScanDisplay() {
  const bool ownsScreen = lastScanDisplayOwnsScreen();
  const bool ownershipChanged = lastScanRenderCache.setScreenOwner(ownsScreen);
  if (!ownsScreen) return;
  const bool privacyJustExpired = lastScan.count &&
      millis() - lastScan.atMs >= 60000UL && !lastScanPrivacyExpiredDisplayed;
  if (privacyJustExpired) lastScanPrivacyExpiredDisplayed = true;
  if (ownershipChanged || privacyJustExpired)
    refreshLastScanDisplay();
}

static void drawLastScanReadyDetail() {
  lastScanRenderCache.setScreenOwner(lastScanDisplayOwnsScreen());
  if (!lastScanRenderCache.ownsScreen()) return;
  char line[64];
  const uint32_t frameAgeSeconds = lastScan.count
      ? (millis() - lastScan.atMs) / 1000UL : 0;
  mfls::formatReadyDetailRow(line, sizeof(line), lastScan.count > 0,
                             scannerSuppressed, scannerByteCount, 0,
                             lastScan.source, lastScan.result,
                             lastScan.summary.preview,
                             lastScan.frameBytes, frameAgeSeconds);
  const char* restNotice = scannerSuppressed ? "TẠM NGHỈ QUÉT" : "";
  const uint16_t restColor = scannerSuppressed ? C_WARN : C_BG;
  lastScanRenderCache.paintRestNotice(restNotice, restColor, [&]() {
    tft.fillRect(SCREEN_LEFT_MARGIN, 204, 216, 24, C_BG);
    if (scannerSuppressed) {
      drawCenteredTextFit("TẠM NGHỈ QUÉT", SCREEN_LEFT_MARGIN, 204, 216, 24,
                          FONT_HEADER, FONT_HEADER, 1, C_WARN, true);
    }
  });
  const uint16_t color = lastScan.result == mfls::Result::UNKNOWN ? C_WARN : C_MUTED;
  lastScanRenderCache.paintReadyDetail(line, color, [&]() {
    tft.fillRect(SCREEN_LEFT_MARGIN, 230, 216, 24, C_BG);
    drawCenteredTextFit(line, SCREEN_LEFT_MARGIN, 230, 216, 24,
                        FONT_HEADER, FONT_HEADER, 1,
                        color, false);
  });
}

void drawIndustrialHeader(uint16_t statusColor = C_OK) {
  // One consistent header on every production screen.
  tft.fillRect(0, 0, SW, HEADER_H, C_BG);
  // Use the Vietnamese font and UTF-8 aware fitting for editable names.
  const mflcd::Rect& name = HEADER_LAYOUT.deviceName.bounds;
  drawTextBox(DEVICE_NAME, name.x, name.y, name.width, name.height,
              HEADER_LAYOUT.deviceName.maxScale, HEADER_LAYOUT.deviceName.minScale,
              1, TextAlign::LEFT, C_TEXT, true);
  char displayNumber[11], label[20];
  mfidentity::formatDisplayNumber(effectiveDisplayNumber(), displayNumber);
  snprintf(label, sizeof(label), "ID %s", displayNumber);
  const mflcd::Rect& number = HEADER_LAYOUT.deviceNumber.bounds;
  drawTextBox(label, number.x, number.y, number.width, number.height,
              HEADER_LAYOUT.deviceNumber.maxScale,
              HEADER_LAYOUT.deviceNumber.minScale, 1, TextAlign::LEFT,
              C_INFO, true);
  if (lastScanDisplayOwnsScreen()) {
    lastScanRenderCache.invalidateHeader();
    drawLastScanHeaderRow();
  }
  drawFirmwareBuildLabel();
  identityDisplayChanges.drawn();
  // Worker screens expose only signal strength; detailed network state remains
  // in hidden Maintenance and logs.
  tft.drawFastHLine(10, HEADER_H - 1, SW - 20, C_PANEL_2);
  serviceNetworkIndicator(true);
}

void drawPanel(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t border = C_PANEL_2) {
  tft.fillRoundRect(x, y, w, h, 10, C_PANEL);
  tft.drawRoundRect(x, y, w, h, 10, border);
}

void drawActionButton(const char* label, int16_t y, uint16_t color = C_HEADER) {
  tft.fillRoundRect(18, y, SW - 36, 44, 8, color);
  tft.drawRoundRect(18, y, SW - 36, 44, 8, C_INFO);
  printCenteredFit(label, y + 14, 2, C_TEXT, true);
}

void drawIdQrIcon(int16_t cx, int16_t cy, uint16_t color = C_HEADER) {
  // Single-weight blue line icon: employee badge + QR.
  tft.drawRoundRect(cx - 45, cy - 42, 58, 78, 7, color);
  tft.drawCircle(cx - 16, cy - 19, 10, color);
  tft.drawRoundRect(cx - 30, cy - 3, 28, 27, 6, color);
  tft.drawFastHLine(cx - 8, cy + 8, 13, color);
  tft.drawFastHLine(cx - 8, cy + 16, 13, color);
  tft.drawRect(cx + 20, cy - 20, 48, 48, color);
  tft.drawRect(cx + 25, cy - 15, 12, 12, color);
  tft.drawRect(cx + 47, cy - 15, 12, 12, color);
  tft.drawRect(cx + 25, cy + 7, 12, 12, color);
  tft.fillRect(cx + 45, cy + 5, 5, 5, color);
  tft.fillRect(cx + 54, cy + 13, 5, 5, color);
  tft.fillRect(cx + 61, cy + 4, 4, 14, color);
}

void drawRobotIcon(int16_t cx, int16_t cy, uint16_t color = C_HEADER) {
  // Abstract production-operation icon in the same line style.
  tft.drawCircle(cx + 31, cy - 30, 8, color);
  tft.drawLine(cx + 25, cy - 24, cx + 6, cy - 5, color);
  tft.drawCircle(cx, cy, 8, color);
  tft.drawLine(cx - 6, cy + 6, cx - 26, cy + 27, color);
  tft.drawCircle(cx - 31, cy + 32, 8, color);
  tft.drawFastHLine(cx - 68, cy + 52, 122, color);
  tft.drawRoundRect(cx - 63, cy + 28, 27, 22, 4, color);
  tft.drawRoundRect(cx + 18, cy + 30, 31, 20, 4, color);
  tft.fillCircle(cx - 52, cy + 56, 4, color);
  tft.fillCircle(cx + 29, cy + 56, 4, color);
}

void drawCheckIcon(int16_t cx, int16_t cy) {
  tft.drawCircle(cx, cy, 38, C_HEADER);
  tft.drawCircle(cx, cy, 35, C_INFO);
  tft.drawLine(cx - 18, cy, cx - 5, cy + 14, C_HEADER);
  tft.drawLine(cx - 5, cy + 14, cx + 23, cy - 17, C_HEADER);
  tft.drawLine(cx - 18, cy + 1, cx - 5, cy + 15, C_INFO);
  tft.drawLine(cx - 5, cy + 15, cx + 23, cy - 16, C_INFO);
}

void drawStatusGlyph(int16_t cx, int16_t cy, uint16_t color, char glyph) {
  // Color parameter is retained for compatibility, but the icon stays blue.
  (void)color;
  tft.drawCircle(cx, cy, 33, C_HEADER);
  tft.drawCircle(cx, cy, 30, C_INFO);
  char text[2] = {glyph, '\0'};
  printCentered(text, cx, cy - 13, 4, C_HEADER, true);
}

void drawReady(uint8_t frame) {
  (void)frame;
  // A keypad/scanner test owns the LCD; network/offline transitions must not
  // paint READY over it. Both tests redraw the production UI when they exit.
  if (keypadTestActive || qrDiagScreen.active) return;
  lastScanRenderCache.invalidate();
  lastScanPrivacyExpiredDisplayed = lastScan.count &&
      millis() - lastScan.atMs >= 60000UL;
  if (!rt.bound && enrollmentPending && enrollmentCode[0]) {
    // Fresh server: the admin approves THIS kiosk by matching this code on
    // /kiosk-management. Not a secret (derived from a hash, shown on both sides).
    tft.fillScreen(C_BG);
    drawIndustrialHeader(C_WARN);
    drawPageTitle("CHỜ DUYỆT KIOSK", C_WARN);
    drawCenteredTextFit(enrollmentCode, SCREEN_LEFT_MARGIN, 110, 216, 48, FONT_VALUE, FONT_VALUE - 1, 1, C_TEXT, true);
    drawCenteredTextFit("Duyệt mã này tại Quản lý kiosk", SCREEN_LEFT_MARGIN, 176, 216, 36, FONT_HEADER, FONT_HEADER, 2, C_MUTED);
    drawFooter("", "");
    return;
  }
  if (!rt.bound && bindBlock != mfbind::Block::NONE) {
    // The server refused this kiosk: scans cannot work until an admin acts.
    // Name + 8-char identity prefix (public id, never the token or secret).
    char idLine[48];
    snprintf(idLine, sizeof(idLine), "%s  ID %.8s", DEVICE_NAME, DEVICE_UUID);
    tft.fillScreen(C_BG);
    drawIndustrialHeader(C_ERR);
    drawPageTitle(mfbind::title(bindBlock), C_ERR);
    drawCenteredTextFit("Quét thẻ chưa dùng được", SCREEN_LEFT_MARGIN, 104, 216, 30, FONT_SECTION, FONT_SECTION, 1, C_TEXT);
    drawCenteredTextFit(idLine, SCREEN_LEFT_MARGIN, 140, 216, 30, FONT_SECTION, FONT_SECTION, 1, C_TEXT);
    drawCenteredTextFit(mfbind::instruction(bindBlock), SCREEN_LEFT_MARGIN, 178, 216, 40, FONT_HEADER, FONT_HEADER, 2, C_WARN);
    drawFooter("mesflow.net > Trạm kiosk", "");
    return;
  }
  tft.fillScreen(C_BG);
  drawIndustrialHeader(rt.online ? C_OK : C_ERR);
  drawPageTitle(rt.online ? "QUÉT THẺ NHÂN VIÊN" : "MẤT KẾT NỐI", rt.online ? C_TEXT : C_ERR);
  drawCenteredTextFit(scannerSuppressed ? "ĐƯA MÃ: ĐANG TẠM NGHỈ" : "Đưa mã vào máy quét",
                      SCREEN_LEFT_MARGIN, 154, 216, 36, FONT_SECTION, FONT_SECTION, 1,
                      scannerSuppressed ? C_WARN : C_MUTED);
  drawLastScanReadyDetail();
  if(!fsReady||!offlineJournalHealthy)drawFooter("LỖI LƯU TRỮ — GIỮ NGUYÊN DỮ LIỆU","BÁO QUẢN LÝ");
  else if(!backgroundMemoryAllowed())drawFooter("BỘ NHỚ THẤP — TẠM DỪNG TÁC VỤ NỀN","");
  else drawFooter("", "");
}

static void scannerRestDisplayChanged() {
  if (!lastScanDisplayOwnsScreen()) return;
  if (uiState == UiState::READY) drawReady(0);
  else drawLastScanHeaderRow();
}

void drawLoading(const char* title, const char* line) {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_INFO);
  drawPageTitle(title, C_TEXT);
  if (line && line[0]) drawCenteredTextFit(line, SCREEN_LEFT_MARGIN, 150, 216, 36, FONT_SECTION, FONT_SECTION, 1, C_MUTED, true);
}

void drawWorker(uint8_t frame = 0) {
  (void)frame;
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_OK);
  drawSectionLabel("NHÂN VIÊN");
  if (openOpCount == 0) {
    drawCenteredTextFit(rt.workerName[0] ? rt.workerName : rt.workerCode, SCREEN_LEFT_MARGIN, 82, 216, 58, FONT_VALUE, FONT_VALUE - 1, 2, C_TEXT, true);
    drawCenteredTextFit("QUÉT CÔNG ĐOẠN", SCREEN_LEFT_MARGIN, 166, 216, 58, FONT_TITLE, FONT_TITLE - 1, 2, C_INFO, true);
  } else {
    drawCenteredTextFit(rt.workerName[0] ? rt.workerName : rt.workerCode, SCREEN_LEFT_MARGIN, 70, 216, 30, FONT_SECTION, FONT_SECTION - 1, 1, C_TEXT, true);
    char head[40]; snprintf(head, sizeof(head), "ĐANG CHẠY %u VIỆC", openOpCount);
    drawCenteredTextFit(head, SCREEN_LEFT_MARGIN, 108, 216, 28, FONT_SECTION, FONT_SECTION - 1, 1, C_WARN, true);
    const uint8_t shown = openOpCount < 3 ? openOpCount : 3;
    for (uint8_t i = 0; i < shown; i++)
      drawCenteredTextFit(openOps[i].opName, SCREEN_LEFT_MARGIN, 144 + i * 25, 216, 24, FONT_SECTION, FONT_SECTION - 1, 1, C_MUTED, false);
    drawCenteredTextFit("QUÉT MÃ: CHỐT / THÊM VIỆC", SCREEN_LEFT_MARGIN, 220, 216, 26, FONT_SECTION, FONT_SECTION - 1, 1, C_INFO, true);
  }
  drawFooter("* HỦY", "");
}

void drawOperation() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_OK);
  drawSectionLabel("CÔNG ĐOẠN");
  drawCenteredTextFit(rt.operationName[0] ? rt.operationName : "CÔNG ĐOẠN", SCREEN_LEFT_MARGIN, 78, 216, 78, FONT_VALUE, FONT_VALUE - 1, 2, C_TEXT, true);
  char context[82]; snprintf(context, sizeof(context), "%s  %s", rt.po, rt.part);
  drawCenteredTextFit(context, SCREEN_LEFT_MARGIN, 184, 216, 34, FONT_SECTION, FONT_SECTION - 1, 1, C_MUTED);
  drawFooter("* QUAY LẠI", "# BẮT ĐẦU");
}

void drawStartSuccess() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_OK);
  drawSectionLabel("ĐANG LÀM");
  drawCenteredTextFit(rt.workerName, SCREEN_LEFT_MARGIN, 70, 216, 50, FONT_VALUE, FONT_VALUE - 1, 2, C_TEXT, true);
  drawCenteredTextFit(rt.operationName, SCREEN_LEFT_MARGIN, 132, 216, 58, FONT_VALUE, FONT_VALUE - 1, 2, C_TEXT, true);
  char context[82]; snprintf(context, sizeof(context), "%s  %s", rt.po, rt.part);
  drawCenteredTextFit(context, SCREEN_LEFT_MARGIN, 208, 216, 30, FONT_SECTION, FONT_SECTION - 1, 1, C_MUTED);
  drawFooter("* HỦY", "# KẾT THÚC");
}

void drawQtyInput(const char* title, int value) {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_INFO);
  drawPageTitle(title);
  char number[18]; snprintf(number, sizeof(number), "%d", value);
  drawCenteredTextFit(number, SCREEN_LEFT_MARGIN, 135, 216, 96, FONT_QUANTITY, FONT_QUANTITY - 1, 1, C_TEXT, true);
  drawFooter("* XÓA", "# TIẾP");
}

void drawAskRework() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_INFO);
  drawKeyValueRow("LỖI TỔNG", demoDefectQty, 46);
  drawCenteredTextFit("CÓ LỖI SỬA ĐƯỢC?", SCREEN_LEFT_MARGIN, 86, 216, 58,
                      FONT_TITLE, FONT_TITLE - 1, 2, C_TEXT, true);
  // Repairable defects are rare: '#' (the key used everywhere to go on) means
  // NO and continues; '1' opens the repairable-quantity input (user, 2026-10-07).
  drawOptionRow("#", "KHÔNG, TIẾP TỤC", 164);
  drawOptionRow("1", "CÓ, NHẬP SỐ", 208);
  drawFooter("* QUAY LẠI", "# TIẾP");
}

void drawConfirmQty() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_INFO);
  drawPageTitle("XÁC NHẬN");
  drawKeyValueRow("Đạt", demoGoodQty, 118);
  drawKeyValueRow("Lỗi tổng", demoDefectQty, 158);
  drawFooterTwoActions("* QUAY LẠI", "# XÁC NHẬN");
}

void drawFinishSuccess() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_OK);
  drawPageTitle("ĐÃ LƯU", C_OK);
  drawKeyValueRow("Đạt", demoGoodQty, 140);
  drawKeyValueRow("Lỗi tổng", demoDefectQty, 178);
}

// Worker-facing summary follows backend semantics directly: defect is total
// defective output, rework is its repairable subset, and scrap is derived.
void drawWorkerQtyConfirmation() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_INFO);
  drawPageTitle("XÁC NHẬN");
  drawKeyValueRow("Đạt", demoGoodQty, 112);
  if (demoReworkQty > 0) {
    drawKeyValueRow("Lỗi tổng", demoDefectQty, 146);
    drawKeyValueRow("Sửa được", demoReworkQty, 180);
    drawKeyValueRow("Phế", demoDefectQty - demoReworkQty, 214);
  } else {
    drawKeyValueRow("Lỗi tổng", demoDefectQty, 154);
  }
  drawFooter("* QUAY LẠI", "# XÁC NHẬN");
}

void drawFinishRetry() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_ERR);
  drawPageTitle("CHƯA GỬI ĐƯỢC", C_ERR);
  drawCenteredTextFit(rt.lastError[0] ? rt.lastError : "MẤT KẾT NỐI MÁY CHỦ",
                      SCREEN_LEFT_MARGIN, 128, 216, 82,
                      FONT_SECTION, FONT_SECTION - 1, 3, C_TEXT, true);
  drawFooterTwoActions("* QUAY LẠI", "# THỬ LẠI");
}

void drawWorkerFinishSuccess() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_OK);
  drawPageTitle("ĐÃ GHI NHẬN", C_OK);
  // The operator must be able to check whose work was finished before
  // the kiosk returns to the home screen. Reuse existing in-memory details.
  drawCenteredTextFit(rt.workerName, SCREEN_LEFT_MARGIN, 117, 216, 39,
                      FONT_SECTION, FONT_SECTION - 1, 2, C_TEXT, true);
  drawCenteredTextFit(rt.operationName, SCREEN_LEFT_MARGIN, 163, 216, 47,
                      FONT_SECTION, FONT_SECTION - 1, 2, C_INFO, true);
  char qty[40]; snprintf(qty, sizeof(qty), "Đạt: %d", demoGoodQty);
  drawCenteredTextFit(qty, SCREEN_LEFT_MARGIN, 215, 216, 33,
                      FONT_SECTION, FONT_SECTION, 1, C_TEXT, true);
  drawCenteredTextFit("QUÉT THẺ MỚI ĐỂ TIẾP TỤC", SCREEN_LEFT_MARGIN, 256, 216, 22,
                      FONT_HEADER, FONT_HEADER, 1, C_MUTED, true);
}

static String maintenancePage() {
  String page; page.reserve(2200);
  const String ip = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : "CHƯA KẾT NỐI";
  const String host = mdnsReady ? String(mdnsHostname) + ".local" : "KHÔNG SẴN SÀNG";
  page += F("<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>");
  page += F("<title>MESFlow Maintenance</title><style>body{font-family:Arial;background:#07111f;color:#fff;margin:0;padding:18px}.c{max-width:560px;margin:auto}input,button{width:100%;box-sizing:border-box;padding:12px;margin:6px 0 14px;font-size:16px}button{background:#2878d0;color:#fff;border:0}small{color:#9fb0c5}code{word-break:break-all}</style></head><body><div class='c'>");
  page += F("<h1>MESFlow Kiosk Maintenance</h1><p><small>Device</small><br><code>"); page += htmlEscape(DEVICE_ID);
  const String ssid = WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String(WIFI_SSID);
  page += F("</code></p><p><small>WiFi</small><br>"); page += htmlEscape(ssid.c_str());
  page += F("</p><p><small>IP</small><br>"); page += htmlEscape(ip.c_str());
  page += F("</p><p><small>Hostname</small><br>"); page += htmlEscape(host.c_str());
  page += F("</p><p><small>Firmware</small><br>"); page += htmlEscape(APP_VERSION);
  page += F("</p><hr><label>MESFlow API URL</label><input id='url' value='"); page += htmlEscape(SERVER_BASE);
  page += F("'><label>Deploy Agent OTA URL</label><input id='ota' value='"); page += htmlEscape(OTA_AGENT_BASE);
  page += F("'><button onclick='saveUrl()'>Luu API URL</button><pre id='s'></pre><script>async function saveUrl(){let s=document.getElementById('s');try{let r=await fetch('/maintenance/api-url',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({server_url:document.getElementById('url').value,ota_agent_url:document.getElementById('ota').value})});let j=await r.json();s.textContent=j.message||JSON.stringify(j)}catch(e){s.textContent=String(e)}}</script></div></body></html>");
  return page;
}

static void handleMaintenanceApiUrl() {
  if (!maintenanceMode) { maintenanceWeb.send(403, "application/json", "{\"ok\":false}"); return; }
  lastMaintenanceActivityAt = millis();
  DynamicJsonDocument doc(512);
  if (deserializeJson(doc, maintenanceWeb.arg("plain"))) {
    maintenanceWeb.send(400, "application/json", "{\"ok\":false,\"message\":\"JSON khong hop le\"}"); return;
  }
  String url = doc["server_url"] | ""; url.trim();
  String otaUrl = doc["ota_agent_url"] | ""; otaUrl.trim();
  if (!validServerBase(url)) {
    maintenanceWeb.send(400, "application/json",
        "{\"ok\":false,\"outcome\":\"REFUSED\",\"changed\":false,\"message\":\"API URL phai la https:// (http:// chi cho may chu LAN noi bo)\"}");
    return;
  }
  // Checked BEFORE any credential switch: the kiosk sends this server's token
  // to the Agent, so a manual Agent must be HTTPS on the server's own host.
  if (!mfota::manualAgentAllowedForServer(otaUrl.c_str(), url.c_str())) {
    Serial.printf("[OTA] Agent %s refused for server %s\n", otaUrl.c_str(), url.c_str());
    maintenanceWeb.send(409, "application/json",
        "{\"ok\":false,\"outcome\":\"REFUSED\",\"changed\":false,\"message\":\"OTA Agent phai la HTTPS cung host voi API URL (de trong neu server tu cong bo Agent)\"}");
    return;
  }
  // The HTTP status says exactly what is durable (#57): 200 = applied,
  // 409 = refused and 500 = not committed (nothing changed), 503 = committed
  // but unfinished: the kiosk reboots and setup() completes the journal.
  String error;
  const SwitchStatus st = commitServerSwitch(url, true, otaUrl, error);
  DynamicJsonDocument out(768);
  out["ok"] = st == SwitchStatus::APPLIED;
  out["outcome"] = switchStatusName(st);
  // request_applied: this request's target is (or will be after the reboot) durable.
  out["request_applied"] = st == SwitchStatus::APPLIED || st == SwitchStatus::PENDING_REBOOT;
  // changed: did durable state change during this call? null = unknown (an
  // earlier journal could only be partly replayed).
  if (st == SwitchStatus::RECOVERY_REQUIRED) out["changed"] = nullptr;
  else out["changed"] = st == SwitchStatus::APPLIED || st == SwitchStatus::PENDING_REBOOT ||
                        st == SwitchStatus::RECOVERED_REBOOT;
  out["fail_closed"] = serverSwitchFailClosed;
  out["message"] = st == SwitchStatus::APPLIED ? String("Da luu API URL") : error;
  const bool reboot = switchStatusReboots(st);
  if (reboot) out["rebooting"] = true;
  String o; serializeJson(out, o);
  maintenanceWeb.send(st == SwitchStatus::APPLIED ? 200 : st == SwitchStatus::REFUSED ? 409 :
                      st == SwitchStatus::NOT_COMMITTED ? 500 : 503, "application/json", o);
  if (reboot) { delay(800); ESP.restart(); }
}

static void drawMaintenanceScreen() {
  tft.fillScreen(C_BG); drawIndustrialHeader(WiFi.status() == WL_CONNECTED ? C_OK : C_ERR);
  drawCenteredTextFit("BẢO TRÌ", SCREEN_LEFT_MARGIN, 54, 216, 28, FONT_TITLE, FONT_TITLE - 1, 1, C_TEXT, true);
  drawTextBox("WI-FI", 18, 86, 42, 20, FONT_HEADER, FONT_HEADER, 1, TextAlign::LEFT, C_MUTED, true);
  const String ssid = WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String(WIFI_SSID);
  drawTextBox(ssid.c_str(), 66, 83, 156, 24, FONT_SECTION, FONT_SECTION - 1, 1, TextAlign::LEFT, C_TEXT, true);
  drawTextBox("IP", 18, 112, 34, 20, FONT_HEADER, FONT_HEADER, 1, TextAlign::LEFT, C_MUTED, true);
  const String ip = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : "CHƯA KẾT NỐI";
  drawTextBox(ip.c_str(), 54, 108, 168, 24, FONT_SECTION, FONT_SECTION - 1, 1, TextAlign::LEFT, C_INFO, true);
  drawTextBox("WEB", 18, 140, 42, 20, FONT_HEADER, FONT_HEADER, 1, TextAlign::LEFT, C_MUTED, true);
  const String web = mdnsReady ? String(mdnsHostname) + ".local" : "KHÔNG SẴN SÀNG";
  drawTextBox(web.c_str(), 62, 137, 160, 22, FONT_HEADER, FONT_HEADER, 1, TextAlign::LEFT, C_TEXT, true);
  drawTextBox("TRẠNG THÁI",18,170,90,20,FONT_HEADER,FONT_HEADER,1,TextAlign::LEFT,C_MUTED,true);
  // TEMP DIAGNOSTIC (2026-08-22): offlineMode==false does not by itself mean
  // OP/worker scans take the online path -- that gate also checks
  // serverLinkState (WIFI_DOWN/UNREACHABLE), which had no visible readout
  // anywhere, so a queue-is-empty kiosk could still be silently forced into
  // offline-only cache lookups (error code -44) with nothing on screen
  // explaining why. Surface it here -- remove once root-caused.
  const char* linkText = offlineMode ? "OFFLINE" :
      serverLinkState == ServerLinkState::WIFI_DOWN ? "WIFIDOWN" :
      serverLinkState == ServerLinkState::UNREACHABLE ? "UNREACH" :
      serverLinkState == ServerLinkState::UNKNOWN ? "UNKNOWN" : "ONLINE";
  const uint16_t linkColor = offlineMode || serverLinkState == ServerLinkState::WIFI_DOWN ||
      serverLinkState == ServerLinkState::UNREACHABLE ? C_WARN :
      serverLinkState == ServerLinkState::UNKNOWN ? C_MUTED : C_OK;
  drawTextBox(linkText,112,167,110,22,FONT_SECTION,FONT_SECTION,1,TextAlign::LEFT,linkColor,true);
  char pendingText[16];snprintf(pendingText,sizeof(pendingText),"%u",maintenancePendingOverride>=0?(unsigned)maintenancePendingOverride:(unsigned)countPendingOfflineEvents());
  drawTextBox("CHỜ ĐỒNG BỘ",18,201,110,20,FONT_HEADER,FONT_HEADER,1,TextAlign::LEFT,C_MUTED,true);
  drawTextBox(pendingText,150,198,72,22,FONT_SECTION,FONT_SECTION,1,TextAlign::LEFT,C_TEXT,true);
  char syncTime[12]="--:--";if(lastOfflineSyncEpoch){time_t raw=lastOfflineSyncEpoch;struct tm info;if(localtime_r(&raw,&info))snprintf(syncTime,sizeof(syncTime),"%02d:%02d",info.tm_hour,info.tm_min);}
  drawTextBox("SYNC CUỐI",18,222,90,18,FONT_HEADER,FONT_HEADER,1,TextAlign::LEFT,C_MUTED,true);
  drawTextBox(syncTime,150,219,72,20,FONT_HEADER,FONT_HEADER,1,TextAlign::LEFT,C_TEXT,true);
  drawTextBox("1  WI-FI",18,246,92,22,FONT_OPTION,FONT_OPTION,1,TextAlign::LEFT,C_TEXT,true);
  drawTextBox("2  ĐỒNG BỘ",120,246,102,22,FONT_OPTION,FONT_OPTION,1,TextAlign::LEFT,C_TEXT,true);
  drawFooterTwoActions("", "# THOÁT");
  safeCopy(maintenanceLastIp, sizeof(maintenanceLastIp), ip.c_str());
}

static void redrawProductionUi() {
  switch (uiState) {
    case UiState::READY: drawReady(); break;
    case UiState::WORKER_OK: drawWorker(); break;
    case UiState::OPERATION_OK: drawOperation(); break;
    case UiState::START_SUCCESS: drawStartSuccess(); break;
    case UiState::INPUT_GOOD: drawQtyInput("SẢN PHẨM ĐẠT", demoGoodQty); break;
    case UiState::INPUT_DEFECT: drawQtyInput("SẢN PHẨM LỖI", demoDefectQty); break;
    case UiState::ASK_REWORK: drawAskRework(); break;
    case UiState::INPUT_REWORK: drawQtyInput("LỖI SỬA ĐƯỢC", demoReworkQty); break;
    case UiState::CONFIRM_QTY: drawWorkerQtyConfirmation(); break;
    case UiState::FINISH_RETRY: drawFinishRetry(); break;
    case UiState::ERROR_STATE: drawError(); break;
    default: drawReady(); break;
  }
}

// Background bind/heartbeat may run during a worker flow. Repaint only idle
// screens, without setUi() or clearing any worker/operation/quantity state.
static void refreshDeviceIdentityDisplay() {
  const bool idle = uiState == UiState::READY || uiState == UiState::OFFLINE;
  // loop() calls this every tick. Check pending display work before touching
  // the LittleFS journal, and keep all cheap busy guards ahead of that scan.
  if (identityDisplayChanges.needed(idle, false) == mfidentity::Refresh::NONE) return;
  const bool busy = rt.hasWorker || rt.hasOperation || maintenanceMode || setupPortalActive ||
      keypadCalibrationRequested || keypadCalibrationInProgress || keypadTestActive ||
      recoveryMenuActive || otaInstallInProgress || otaCheckTaskRunning ||
      hasPendingTransaction() || countPendingOfflineEvents() > 0;
  const mfidentity::Refresh refresh = identityDisplayChanges.needed(idle, busy);
  if (refresh == mfidentity::Refresh::NONE) return;
  if (refresh == mfidentity::Refresh::APPROVAL) redrawProductionUi();
  else drawIndustrialHeader();
  drawTopClock(true);
}

static void enterMaintenanceMode(bool duringBoot) {
  if (maintenanceMode) return;
  maintenanceMode = true; maintenanceEnteredDuringBoot = duringBoot;
  lastMaintenanceActivityAt = millis();
  Serial.printf("[MAINT] ENTER boot=%d idle_timeout_s=%lu\n", duringBoot ? 1 : 0,
                static_cast<unsigned long>(mfmt::MAINTENANCE_IDLE_TIMEOUT_MS / 1000UL));
  wifiSetupHoldTriggered = true;
  static bool routesRegistered = false;
  if (!routesRegistered) {
    auto serveMaintenancePage = [](){ lastMaintenanceActivityAt = millis(); maintenanceWeb.send(200, "text/html; charset=utf-8", maintenancePage()); };
    maintenanceWeb.on("/", HTTP_GET, serveMaintenancePage);
    maintenanceWeb.on("/maintenance", HTTP_GET, serveMaintenancePage);
    maintenanceWeb.on("/maintenance/api-url", HTTP_POST, handleMaintenanceApiUrl);
    routesRegistered = true;
  }
  if (WiFi.status() == WL_CONNECTED) {
    maintenanceWeb.begin();
    maintenanceWebActive = true;
    if (mdnsReady) MDNS.addService("http", "tcp", 80);
  }
  drawMaintenanceScreen();
}

static void exitMaintenanceMode() {
  if (!maintenanceMode) return;
  maintenanceWeb.stop();
  maintenanceWebActive = false;
  maintenanceMode = false; maintenanceEnteredDuringBoot = false;
  Serial.println("[MAINT] EXIT");
  wifiSetupHoldActive = false; wifiSetupHoldTriggered = false; wifiSetupHoldStartedAt = 0;
  redrawProductionUi();
}

static void serviceMaintenanceMode() {
  if (!maintenanceMode) return;
  if (mfmt::maintenanceTimedOut(lastMaintenanceActivityAt, millis())) {
    Serial.println("[MAINT] IDLE_TIMEOUT: tu thoat bao tri, ve san xuat.");
    exitMaintenanceMode();
    return;
  }
  if (WiFi.status() == WL_CONNECTED && !maintenanceWebActive) {
    maintenanceWeb.begin(); maintenanceWebActive = true;
    if (mdnsReady) MDNS.addService("http", "tcp", 80);
  } else if (WiFi.status() != WL_CONNECTED && maintenanceWebActive) {
    maintenanceWeb.stop(); maintenanceWebActive = false;
  }
  if (maintenanceWebActive) maintenanceWeb.handleClient();
  if (millis() - lastMaintenanceRefreshAt >= 1000) {
    lastMaintenanceRefreshAt = millis();
    const String ip = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : "CHƯA KẾT NỐI";
    if (ip != maintenanceLastIp) drawMaintenanceScreen();
  }
}

#if MESFLOW_UI_SCREENSHOT
static bool debugAccessAllowed() { return maintenanceMode || MESFLOW_UI_SCREENSHOT; }
static char debugScreenName[40] = "live";
static char debugStateName[32] = "";
static int debugGoodQty = 22;
static int debugDefectQty = 3;
static int debugRepairQty = 1;

static const char* const DEBUG_SCREENS[] = {
  "ready", "scan_employee", "employee_ok", "scan_operation", "operation_ok",
  "working", "input_good", "input_defect", "ask_rework", "input_rework",
  "confirm_qty", "finish_success", "error_state",
  "employee_short_name", "employee_long_name", "operation_short_name",
  "operation_long_name", "confirm_normal", "confirm_large_numbers",
  "repairable_zero", "repairable_nonzero", "error_short", "error_long",
  "offline", "offline_employee", "offline_operation", "offline_input_good",
  "offline_input_defect", "offline_repairable", "offline_confirm",
  "offline_saved", "storage_warning", "maintenance"
};

static void setDebugIdentity(bool longText) {
  safeCopy(rt.workerName, sizeof(rt.workerName), longText ? "NGUYEN HOANG MINH PHUONG" : "NGUYEN VAN AN");
  safeCopy(rt.workerCode, sizeof(rt.workerCode), "NV-QA-001");
  safeCopy(rt.operationName, sizeof(rt.operationName), longText
      ? "GIA CONG VA DAN KEO CHO THUNG CARTON THANH PHAM"
      : "DAN KEO CHO THUNG CARTON");
  safeCopy(rt.po, sizeof(rt.po), longText ? "MESFLOW-PO-260809-TEST-LONG-001" : "PO-260809-001");
  safeCopy(rt.part, sizeof(rt.part), "KHUNG MAY");
  rt.online = true;
}

static bool renderDebugScreen(const String& requested) {
  RuntimeData savedRt = rt;
  const int savedGood = demoGoodQty, savedDefect = demoDefectQty, savedRework = demoReworkQty;
  const bool longText = requested.indexOf("long") >= 0;
  setDebugIdentity(longText);
  demoGoodQty = requested == "confirm_large_numbers" ? 999999 : 22;
  demoDefectQty = requested == "confirm_large_numbers" ? 9999 : 3;
  demoReworkQty = requested == "repairable_zero" ? 0 : 1;
  debugGoodQty = demoGoodQty; debugDefectQty = demoDefectQty; debugRepairQty = demoReworkQty;

  const char* state = nullptr;
  if (requested == "ready" || requested == "scan_employee") { state = "READY"; drawReady(); }
  else if (requested == "employee_ok" || requested == "scan_operation" || requested == "employee_short_name" || requested == "employee_long_name") { state = "WORKER_OK"; drawWorker(); }
  else if (requested == "operation_ok" || requested == "operation_short_name" || requested == "operation_long_name") { state = "OPERATION_OK"; drawOperation(); }
  else if (requested == "working") { state = "START_SUCCESS"; drawStartSuccess(); }
  else if (requested == "input_good") { state = "INPUT_GOOD"; drawQtyInput("SẢN PHẨM ĐẠT", demoGoodQty); }
  else if (requested == "input_defect") { state = "INPUT_DEFECT"; drawQtyInput("SẢN PHẨM LỖI", demoDefectQty); }
  else if (requested == "ask_rework" || requested == "repairable_zero" || requested == "repairable_nonzero") { state = "ASK_REWORK"; drawAskRework(); }
  else if (requested == "input_rework") { state = "INPUT_REWORK"; drawQtyInput("LỖI SỬA ĐƯỢC", demoReworkQty); }
  else if (requested == "confirm_qty" || requested == "confirm_normal" || requested == "confirm_large_numbers") { state = "CONFIRM_QTY"; drawWorkerQtyConfirmation(); }
  else if (requested == "finish_success") { state = "FINISH_SUCCESS"; drawWorkerFinishSuccess(); }
  else if (requested == "offline") {
    state = "OFFLINE"; rt.online = false;
    drawLoading("MẤT KẾT NỐI", "ĐANG THỬ LẠI");
  }
  else if (requested == "offline_employee") {state="OFFLINE_WORKER";rt.online=false;drawWorker();}
  else if (requested == "offline_operation") {state="OFFLINE_OPERATION";rt.online=false;drawOperation();}
  else if (requested == "offline_input_good") {state="OFFLINE_INPUT_GOOD";rt.online=false;drawQtyInput("SẢN PHẨM ĐẠT",demoGoodQty);}
  else if (requested == "offline_input_defect") {state="OFFLINE_INPUT_DEFECT";rt.online=false;drawQtyInput("SẢN PHẨM LỖI",demoDefectQty);}
  else if (requested == "offline_repairable") {state="OFFLINE_REPAIRABLE";rt.online=false;drawQtyInput("LỖI SỬA ĐƯỢC",demoReworkQty);}
  else if (requested == "offline_confirm") {state="OFFLINE_CONFIRM";rt.online=false;drawWorkerQtyConfirmation();}
  else if (requested == "offline_saved") {state="OFFLINE_SAVED";rt.online=false;drawSimple("ĐÃ LƯU TẠM","SẼ TỰ ĐỘNG","ĐỒNG BỘ","",C_WARN);}
  else if (requested == "storage_warning") {state="STORAGE_WARNING";rt.online=false;drawSimple("BỘ NHỚ GẦN ĐẦY","BÁO QUẢN LÝ","KHÔNG TẮT MÁY","* QUAY LẠI",C_ERR);}
  else if (requested == "maintenance") { state = "MAINTENANCE";maintenancePendingOverride=17;drawMaintenanceScreen();maintenancePendingOverride=-1; }
  else if (requested == "error_state" || requested == "error_short" || requested == "error_long") {
    state = "ERROR_STATE";
    safeCopy(rt.lastError, sizeof(rt.lastError), requested == "error_long"
        ? "CHUA CO SAN PHAM DAU VAO CHO CONG DOAN NAY"
        : "CHUA CO SAN PHAM DAU VAO");
    drawError();
  }
  if (state) {
    safeCopy(debugScreenName, sizeof(debugScreenName), requested.c_str());
    safeCopy(debugStateName, sizeof(debugStateName), state);
  }
  rt = savedRt; demoGoodQty = savedGood; demoDefectQty = savedDefect; demoReworkQty = savedRework;
  return state != nullptr;
}

static void putLe16(uint8_t* out, uint16_t value) {
  out[0] = value & 0xFF; out[1] = value >> 8;
}

static void putLe32(uint8_t* out, uint32_t value) {
  out[0] = value & 0xFF; out[1] = (value >> 8) & 0xFF;
  out[2] = (value >> 16) & 0xFF; out[3] = value >> 24;
}

// Reads the actual ILI9341 display RAM (RAMRD 0x2E) and converts its 18-bit
// RGB response directly to one BGR888 BMP row. No full-screen framebuffer.
static void readLcdBmpRow(uint16_t y, uint8_t* bgr) {
#if defined(MESFLOW_PROFILE_JC4827_COMPILE_ONLY)
  (void)y; (void)bgr;
#else
  tft.setAddrWindow(0, y, SW, 1);
  tft.startWrite();
  tft.writeCommand(0x2E);
  (void)tft.spiRead();
  for (int16_t x = 0; x < SW; ++x) {
    const uint8_t r = tft.spiRead(), g = tft.spiRead(), b = tft.spiRead();
    bgr[x * 3] = b; bgr[x * 3 + 1] = g; bgr[x * 3 + 2] = r;
  }
  tft.endWrite();
#endif
}

static void readShadowBmpRow(uint16_t y, uint8_t* bgr) {
  const uint16_t* source = uiShadowFramebuffer + static_cast<size_t>(y) * SW;
  for (int16_t x = 0; x < SW; ++x) {
    const uint16_t c = source[x];
    bgr[x * 3] = static_cast<uint8_t>((c & 0x1F) * 255 / 31);
    bgr[x * 3 + 1] = static_cast<uint8_t>(((c >> 5) & 0x3F) * 255 / 63);
    bgr[x * 3 + 2] = static_cast<uint8_t>(((c >> 11) & 0x1F) * 255 / 31);
  }
}

static void handleDebugScreenshot() {
  if (!debugAccessAllowed()) { provisionWeb.send(403, "text/plain", "Forbidden"); return; }
#if defined(MESFLOW_PROFILE_JC4827_COMPILE_ONLY)
  provisionWeb.send(501, "text/plain", "LCD screenshot readback is unavailable in JC compile-only profile");
  return;
#else
  constexpr uint32_t rowBytes = SW * 3U;
  constexpr uint32_t imageBytes = rowBytes * SH;
  constexpr uint32_t fileBytes = 54U + imageBytes;
  uint8_t header[54] = {};
  header[0] = 'B'; header[1] = 'M'; putLe32(header + 2, fileBytes);
  putLe32(header + 10, 54); putLe32(header + 14, 40);
  putLe32(header + 18, SW); putLe32(header + 22, SH);
  putLe16(header + 26, 1); putLe16(header + 28, 24);
  putLe32(header + 34, imageBytes); putLe32(header + 38, 2835); putLe32(header + 42, 2835);
  provisionWeb.setContentLength(fileBytes);
  provisionWeb.send(200, "image/bmp", "");
  WiFiClient client = provisionWeb.client();
  client.write(header, sizeof(header));
  uint8_t row[rowBytes];
  if (!uiShadowFramebuffer) tft.setSPISpeed(6000000);
  for (int16_t y = SH - 1; y >= 0 && client.connected(); --y) {
    if (uiShadowFramebuffer) readShadowBmpRow(y, row); else readLcdBmpRow(y, row);
    client.write(row, sizeof(row));
    if ((y & 15) == 0) delay(0);
  }
  if (!uiShadowFramebuffer) tft.setSPISpeed(20000000);
#endif
}

static void handleDebugUiState() {
  if (!debugAccessAllowed()) { provisionWeb.send(403, "application/json", "{\"error\":\"forbidden\"}"); return; }
  DynamicJsonDocument doc(1024);
  doc["screen"] = debugScreenName;
  doc["state"] = debugStateName[0] ? debugStateName : stateName(uiState);
  doc["width"] = SW; doc["height"] = SH; doc["version"] = APP_VERSION; doc["online"] = rt.online;
  doc["employee"] = debugScreenName[0] && strcmp(debugScreenName, "live") != 0 ? "QA DEMO" : rt.workerName;
  doc["operation"] = debugScreenName[0] && strcmp(debugScreenName, "live") != 0 ? "QA UI CAPTURE" : rt.operationName;
  doc["good_qty"] = debugGoodQty; doc["defect_qty"] = debugDefectQty;
  doc["repair_qty"] = debugRepairQty; doc["scrap_qty"] = max(debugDefectQty - debugRepairQty, 0);
  String body; serializeJson(doc, body); provisionWeb.send(200, "application/json", body);
}

static void handleDebugScreens() {
  if (!debugAccessAllowed()) { provisionWeb.send(403, "application/json", "{\"error\":\"forbidden\"}"); return; }
  DynamicJsonDocument doc(2048); JsonArray screens = doc.to<JsonArray>();
  for (const char* screen : DEBUG_SCREENS) screens.add(screen);
  String body; serializeJson(doc, body); provisionWeb.send(200, "application/json", body);
}

static void handleDebugShowScreen() {
  if (!debugAccessAllowed()) { provisionWeb.send(403, "application/json", "{\"error\":\"forbidden\"}"); return; }
  if (!provisionWeb.hasArg("screen")) { provisionWeb.send(400, "application/json", "{\"ok\":false,\"error\":\"screen required\"}"); return; }
  const String requested = provisionWeb.arg("screen");
  if (!renderDebugScreen(requested)) { provisionWeb.send(404, "application/json", "{\"ok\":false,\"error\":\"unknown screen\"}"); return; }
  provisionWeb.send(200, "application/json", String("{\"ok\":true,\"screen\":\"") + requested + "\"}");
}
#endif

void drawReturnCountdown(uint32_t holdMs) {
  uint32_t elapsed = millis() - stateEnteredAt;
  if (elapsed > holdMs) elapsed = holdMs;
  uint32_t remainMs = holdMs - elapsed;

  // Chỉ hiển thị thanh tiến trình, không thêm chữ nhỏ gây rối.
  const int16_t barX = 24;
  const int16_t barY = 270;
  const int16_t barW = SW - 48;
  const int16_t barH = 8;
  tft.fillRect(barX - 1, barY - 1, barW + 2, barH + 2, C_PANEL);
  tft.drawRect(barX, barY, barW, barH, C_MUTED);
  int16_t fillW = static_cast<int16_t>((uint64_t)(barW - 2) * remainMs / holdMs);
  if (fillW > 0) tft.fillRect(barX + 1, barY + 1, fillW, barH - 2, C_OK);
}

void beginSessionTrace() {
  uint32_t r = esp_random() & 0xFFFF;
  time_t now = time(nullptr);
  uint32_t stamp = now >= MIN_VALID_EPOCH ? static_cast<uint32_t>(now) : millis() / 1000UL;
  snprintf(sessionTraceId, sizeof(sessionTraceId), "%s-%lu-%04lX",
           DEVICE_ID, static_cast<unsigned long>(stamp), static_cast<unsigned long>(r));
}

void endSessionTrace() {
  sessionTraceId[0] = '\0';
}

bool reserveClientEventIdBlock() {
  constexpr uint32_t BLOCK_SIZE = 16;
  uint32_t limit=0;
  if (!DEVICE_UUID[0] || !mfoj::nextTelemetryCounterLimit(clientEventCounter,BLOCK_SIZE,limit)) return false;
  if(!prefs.begin("mesflow", false))return false;
  const size_t written = prefs.putULong("evt_counter", limit);
  prefs.end();
  if (written != sizeof(limit)) return false;
  clientEventCounterLimit = limit;
  return true;
}

bool nextClientEventId(char* out, size_t outSize) {
  if (!clientEventIdsReady || !out || !outSize) return false;
  if (clientEventCounter >= clientEventCounterLimit && !reserveClientEventIdBlock()) {
    clientEventIdsReady = false;
    return false;
  }
  ++clientEventCounter;
  return mfoj::formatTelemetryId(DEVICE_UUID, clientEventCounter, out, outSize);
}

bool postActionPayload(const String& payload, int* responseStatus = nullptr) {
  if (responseStatus) *responseStatus = 0;
  if (!rt.bound || WiFi.status() != WL_CONNECTED) return false;
  MesHttpSession net;
  char url[320];
  snprintf(url, sizeof(url), "%s/api/kiosk/events", SERVER_BASE);
  if (!net.begin(url, 1200, 2500, 3, true, false, NetworkRequestKind::TELEMETRY)) return false;
  HTTPClient& http = net.http();
  addJsonHeaders(http);
  addAuthHeaders(http);
  const uint32_t httpStartedAt = beginHttpPhase(NetworkRequestKind::TELEMETRY);
  int status = http.POST(payload);
  finishHttpPhase(httpStartedAt, NetworkRequestKind::TELEMETRY);
  net.end();
  if (responseStatus) *responseStatus = status;
  // Deliberately do not call setError(): telemetry must never change kiosk UI.
  return status >= 200 && status < 300;
}

uint16_t actionQueueCount() {
  if (!LittleFS.exists(ACTION_QUEUE_PATH)) return 0;
  File f = LittleFS.open(ACTION_QUEUE_PATH, "r");
  if (!f) return 0;
  uint16_t count = 0;
  while (f.available()) { String line = f.readStringUntil('\n'); if (line.length()) ++count; }
  f.close();
  return count;
}
void setActionQueueDiagnostic(mfqueue::Failure failure, mfqueue::File file,
                              mfqueue::FileIssue issue = mfqueue::FileIssue::NONE,
                              uint32_t recordIndex = 0, size_t fileSize = 0,
                              size_t expectedBytes = 0, size_t writtenBytes = 0) {
  if (actionQueueDiagnostic.failure != mfqueue::Failure::NONE) return;
  actionQueueDiagnostic.failure = failure;
  actionQueueDiagnostic.file = file;
  actionQueueDiagnostic.fileIssue = issue;
  actionQueueDiagnostic.recordIndex = recordIndex;
  actionQueueDiagnostic.fileSize = static_cast<uint32_t>(min<size_t>(fileSize, UINT32_MAX));
  actionQueueDiagnostic.expectedBytes = static_cast<uint32_t>(min<size_t>(expectedBytes, UINT32_MAX));
  actionQueueDiagnostic.writtenBytes = static_cast<uint32_t>(min<size_t>(writtenBytes, UINT32_MAX));
  Serial.printf("[TELEMETRY] storage fault reason=%s file=%s issue=%s record=%lu size=%lu expected=%lu written=%lu\n",
                mfqueue::failureName(actionQueueDiagnostic.failure), mfqueue::fileName(file),
                mfqueue::fileIssueName(actionQueueDiagnostic.fileIssue),
                static_cast<unsigned long>(actionQueueDiagnostic.recordIndex),
                static_cast<unsigned long>(actionQueueDiagnostic.fileSize),
                static_cast<unsigned long>(actionQueueDiagnostic.expectedBytes),
                static_cast<unsigned long>(actionQueueDiagnostic.writtenBytes));
}

bool validateActionQueueFile(const char* path, mfqueue::FileIssue* issueOut = nullptr,
                             uint32_t* recordOut = nullptr, size_t* sizeOut = nullptr) {
  mfqueue::FileIssue issue = mfqueue::FileIssue::NONE;
  uint32_t failedRecord = 0;
  size_t observedSize = 0;
  if (!LittleFS.exists(path)) {
    issue = mfqueue::FileIssue::MISSING;
  } else {
    File f = LittleFS.open(path, "r");
    if (!f) {
      issue = mfqueue::FileIssue::OPEN_FAILED;
    } else {
      const size_t expectedSize = f.size();
      observedSize = expectedSize;
      uint32_t recordIndex = 0;
      while (f.available()) {
        String line = f.readStringUntil('\n');
        if (!line.length()) continue;
        ++recordIndex;
        if (line.length() > 2048U) {
          issue = mfqueue::FileIssue::RECORD_TOO_LARGE;
          failedRecord = recordIndex;
          break;
        }
        DynamicJsonDocument doc(2048);
        const DeserializationError parse = deserializeJson(doc, line);
        if (parse) {
          issue = parse == DeserializationError::NoMemory
              ? mfqueue::FileIssue::JSON_NO_MEMORY : mfqueue::FileIssue::JSON_INVALID;
          failedRecord = recordIndex;
          break;
        }
        if (!doc.is<JsonObject>()) {
          issue = mfqueue::FileIssue::NON_OBJECT;
          failedRecord = recordIndex;
          break;
        }
      }
      if (issue == mfqueue::FileIssue::NONE && f.position() < expectedSize) {
        issue = mfqueue::FileIssue::READ_FAILED;
        failedRecord = recordIndex + 1;
      }
      f.close();
    }
  }
  if (issueOut) *issueOut = issue;
  if (recordOut) *recordOut = failedRecord;
  if (sizeOut) *sizeOut = observedSize;
  return issue == mfqueue::FileIssue::NONE;
}

bool recoverActionQueueFiles(){
  actionQueueDiagnostic = mfqueue::Diagnostic{};
  if(LittleFS.exists(ACTION_QUEUE_PATH)){
    mfqueue::FileIssue primaryIssue = mfqueue::FileIssue::NONE;
    uint32_t primaryRecord = 0; size_t primarySize = 0;
    if(!validateActionQueueFile(ACTION_QUEUE_PATH, &primaryIssue, &primaryRecord, &primarySize)){
      const bool backupExists = LittleFS.exists(ACTION_QUEUE_BAK_PATH);
      mfqueue::FileIssue backupIssue = mfqueue::FileIssue::NONE;
      uint32_t backupRecord = 0; size_t backupSize = 0;
      if(backupExists) validateActionQueueFile(ACTION_QUEUE_BAK_PATH,
                                               &backupIssue, &backupRecord, &backupSize);
      const mfqueue::Failure blocked = mfqueue::failureForBlockedPrimaryRecovery(
          backupExists, backupIssue, LittleFS.exists(ACTION_QUEUE_BAD_PATH));
      if(blocked != mfqueue::Failure::NONE){
        const bool backupBlocked = blocked == mfqueue::Failure::BACKUP_INVALID;
        const bool preserveBlocked = blocked == mfqueue::Failure::BAD_PRESERVE_ALREADY_EXISTS;
        setActionQueueDiagnostic(blocked,
                                 backupBlocked ? mfqueue::File::BACKUP :
                                   (preserveBlocked ? mfqueue::File::PRESERVED : mfqueue::File::PRIMARY),
                                 backupBlocked ? backupIssue : (preserveBlocked ? mfqueue::FileIssue::NONE : primaryIssue),
                                 backupBlocked ? backupRecord : (preserveBlocked ? 0 : primaryRecord),
                                 backupBlocked ? backupSize : (preserveBlocked ? 0 : primarySize));
        actionQueueHealthy=false;return false;
      }
      if(!LittleFS.rename(ACTION_QUEUE_PATH,ACTION_QUEUE_BAD_PATH)){
        setActionQueueDiagnostic(mfqueue::failureForPrimaryPreserve(false), mfqueue::File::PRIMARY,
                                 primaryIssue, primaryRecord, primarySize);
        actionQueueHealthy=false;return false;
      }
      if(!LittleFS.rename(ACTION_QUEUE_BAK_PATH,ACTION_QUEUE_PATH)){
        setActionQueueDiagnostic(mfqueue::failureForRestore(mfqueue::RecoveryStep::BACKUP_RESTORE,
                                     mfqueue::FileIssue::NONE, false), mfqueue::File::BACKUP,
                                 backupIssue, backupRecord, backupSize);
        actionQueueHealthy=false;return false;
      }
      if(LittleFS.exists(ACTION_QUEUE_TMP_PATH))LittleFS.remove(ACTION_QUEUE_TMP_PATH);
      Serial.println("[TELEMETRY] invalid queue preserved; restored verified backup");return true;
    }
    if(LittleFS.exists(ACTION_QUEUE_TMP_PATH))LittleFS.remove(ACTION_QUEUE_TMP_PATH);
    if(LittleFS.exists(ACTION_QUEUE_BAK_PATH))LittleFS.remove(ACTION_QUEUE_BAK_PATH);
    return true;
  }
  if(LittleFS.exists(ACTION_QUEUE_BAK_PATH)){
    mfqueue::FileIssue backupIssue = mfqueue::FileIssue::NONE;
    uint32_t backupRecord = 0; size_t backupSize = 0;
    if(!validateActionQueueFile(ACTION_QUEUE_BAK_PATH, &backupIssue, &backupRecord, &backupSize)){
      setActionQueueDiagnostic(mfqueue::failureForRestore(mfqueue::RecoveryStep::BACKUP_RESTORE,
                                   backupIssue, false), mfqueue::File::BACKUP,
                               backupIssue, backupRecord, backupSize);
      actionQueueHealthy=false;return false;
    }
    if(!LittleFS.rename(ACTION_QUEUE_BAK_PATH,ACTION_QUEUE_PATH)){
      setActionQueueDiagnostic(mfqueue::failureForRestore(mfqueue::RecoveryStep::BACKUP_RESTORE,
                                   mfqueue::FileIssue::NONE, false), mfqueue::File::BACKUP,
                               backupIssue, backupRecord, backupSize);
      actionQueueHealthy=false;return false;
    }
    if(LittleFS.exists(ACTION_QUEUE_TMP_PATH))LittleFS.remove(ACTION_QUEUE_TMP_PATH);
    Serial.println("[TELEMETRY] interrupted replacement; restored verified backup");return true;
  }
  if(LittleFS.exists(ACTION_QUEUE_TMP_PATH)){
    mfqueue::FileIssue tempIssue = mfqueue::FileIssue::NONE;
    uint32_t tempRecord = 0; size_t tempSize = 0;
    if(!validateActionQueueFile(ACTION_QUEUE_TMP_PATH, &tempIssue, &tempRecord, &tempSize)){
      setActionQueueDiagnostic(mfqueue::failureForRestore(mfqueue::RecoveryStep::TEMP_RESTORE,
                                   tempIssue, false), mfqueue::File::TEMP,
                               tempIssue, tempRecord, tempSize);
      actionQueueHealthy=false;return false;
    }
    if(!LittleFS.rename(ACTION_QUEUE_TMP_PATH,ACTION_QUEUE_PATH)){
      setActionQueueDiagnostic(mfqueue::failureForRestore(mfqueue::RecoveryStep::TEMP_RESTORE,
                                   mfqueue::FileIssue::NONE, false), mfqueue::File::TEMP,
                               tempIssue, tempRecord, tempSize);
      actionQueueHealthy=false;return false;
    }
    Serial.println("[TELEMETRY] recovered verified complete temp queue");
  }
  return true;
}
size_t actionQueueBytes(){
  if(!LittleFS.exists(ACTION_QUEUE_PATH))return 0;
  File f=LittleFS.open(ACTION_QUEUE_PATH,"r");if(!f)return 0;
  const size_t size=f.size();f.close();return size;
}

// Remove one acknowledged/dropped telemetry line by verified temp + backup
// replacement. The durable offline business journal is a separate file.
bool rewriteActionQueueSkippingFirst(){
  File in=LittleFS.open(ACTION_QUEUE_PATH,"r");
  if(!in)return true;
  if(LittleFS.exists(ACTION_QUEUE_TMP_PATH))LittleFS.remove(ACTION_QUEUE_TMP_PATH);
  File out=LittleFS.open(ACTION_QUEUE_TMP_PATH,"w");if(!out){in.close();return false;}
  bool skipped=false;bool writeOk=true;
  while(in.available()){
    String line=in.readStringUntil('\n');if(!line.length())continue;
    if(!skipped){skipped=true;continue;}
    if(out.println(line)==0){writeOk=false;break;}
  }
  in.close();out.flush();out.close();
  if(!writeOk){LittleFS.remove(ACTION_QUEUE_TMP_PATH);return false;}
  File verify=LittleFS.open(ACTION_QUEUE_TMP_PATH,"r");if(!verify)return false;
  bool valid=true;while(verify.available()){String line=verify.readStringUntil('\n');if(!line.length())continue;DynamicJsonDocument doc(2048);if(deserializeJson(doc,line)){valid=false;break;}}
  verify.close();if(!valid)return false;
  if(LittleFS.exists(ACTION_QUEUE_BAK_PATH))LittleFS.remove(ACTION_QUEUE_BAK_PATH);
  if(!LittleFS.rename(ACTION_QUEUE_PATH,ACTION_QUEUE_BAK_PATH))return false;
  if(!LittleFS.rename(ACTION_QUEUE_TMP_PATH,ACTION_QUEUE_PATH)){
    LittleFS.rename(ACTION_QUEUE_BAK_PATH,ACTION_QUEUE_PATH);return false;
  }
  LittleFS.remove(ACTION_QUEUE_BAK_PATH);
  return true;
}

bool enqueueActionPayload(const String& payload) {
  if (!fsReady || !actionQueueHealthy || payload.length() > 2048 || payload.length()+1 > ACTION_QUEUE_MAX_BYTES) return false;
  if(!backgroundMemoryAllowed()){++actionQueueDropped;return false;}
  const size_t fsTotal=LittleFS.totalBytes(),fsUsed=LittleFS.usedBytes();
  const uint32_t pending=countPendingOfflineEvents();
  const uint32_t retained=countRetainedSessionTerminalRecords();
  const size_t reserve=mfoj::compactedJournalReserve(pending+retained+2U,sizeof(OfflineLogRecord),4096U);
  if(fsTotal&&!mfoj::canAppendRecordWithReserve(fsTotal,fsUsed,payload.length()+1,reserve)){
    ++actionQueueDropped;return false;
  }
  // Keep the newest ACTION_QUEUE_MAX telemetry records. The business journal
  // is separate and is never evicted by telemetry pressure.
  uint16_t count = actionQueueCount();
  size_t bytes = actionQueueBytes();
  while ((count >= ACTION_QUEUE_MAX || bytes + payload.length() + 1 > ACTION_QUEUE_MAX_BYTES) && count > 0) {
    if(!rewriteActionQueueSkippingFirst())return false;
    ++actionQueueDropped;count=actionQueueCount();bytes=actionQueueBytes();
  }
  if(count>=ACTION_QUEUE_MAX||bytes+payload.length()+1>ACTION_QUEUE_MAX_BYTES)return false;
  File f = LittleFS.open(ACTION_QUEUE_PATH, "a");
  if (!f) {
    setActionQueueDiagnostic(mfqueue::Failure::PRIMARY_OPEN_FAILED, mfqueue::File::PRIMARY,
                             mfqueue::FileIssue::OPEN_FAILED, 0,
                             LittleFS.exists(ACTION_QUEUE_PATH) ? actionQueueBytes() : 0);
    return false;
  }
  const size_t payloadWritten = f.print(payload);
  const size_t newlineWritten = payloadWritten == payload.length() ? f.write('\n') : 0;
  const size_t written = payloadWritten + newlineWritten;
  const size_t expected=payload.length()+1;
  const bool ok = mfqueue::actionAppendComplete(payload.length(), payloadWritten, newlineWritten);
  f.close();
  if(!ok){
    setActionQueueDiagnostic(mfqueue::Failure::APPEND_SHORT_WRITE, mfqueue::File::PRIMARY,
                             mfqueue::FileIssue::NONE, 0, actionQueueBytes(), expected, written);
    actionQueueHealthy=false;
    Serial.println("[TELEMETRY] partial queue append; preserved and writes paused");
  }
  return ok;
}

bool emitActionEvent(const char* eventType, const char* category,
                     const char* result, int httpStatus,
                     uint32_t durationMs, const char* message,
                     const char* errorCode, const char* inputType) {
  DynamicJsonDocument event(2048);
  char eventId[112]; if (!nextClientEventId(eventId, sizeof(eventId))) return false;
  event["client_event_id"] = eventId;
  event["session_trace_id"] = sessionTraceId;
  event["device_id"] = DEVICE_ID;
  event["device_name"] = DEVICE_NAME;
  event["station_code"] = STATION_CODE;
  event["firmware"] = APP_VERSION;
  event["event_type"] = eventType;
  event["event_category"] = category;
  event["ui_state"] = stateName(uiState);
  if (result && result[0]) event["event_result"] = result;
  if (httpStatus) event["http_status"] = httpStatus;
  if (durationMs) event["action_duration_ms"] = durationMs;
  if (message && message[0]) event["message"] = message;
  if (errorCode && errorCode[0]) event["error_code"] = errorCode;
  if (inputType && inputType[0]) event["input_type"] = inputType;
  event["worker_code"] = rt.hasWorker ? rt.workerCode : "";
  event["operation_code"] = rt.hasOperation ? (rt.operationCode[0] ? rt.operationCode : rt.operationQr) : "";
  event["operation_name"] = rt.hasOperation ? rt.operationName : "";
  event["po_code"] = rt.hasOperation ? rt.po : "";
  event["session_id"] = rt.activeSessionId;
  String payload; serializeJson(event, payload);
  // Telemetry is intentionally queue-only. Sending telemetry synchronously from
  // the scanner/quantity path created two or three back-to-back HTTP sockets
  // around FINISH. On some ESP32-S3 boards that caused a brief Wi-Fi state
  // transition, socket exhaustion, or a power-current spike that looked like a
  // Wi-Fi reconnect. Business API traffic always has priority.
  return enqueueActionPayload(payload);
}

void serviceActionEventQueue() {
  if (safeDegradedMode || !fsReady || !actionQueueHealthy || !rt.bound || WiFi.status() != WL_CONNECTED ||
      scannerFrameLength || ScannerSerial.available()>0 || (lastUserActionAt&&millis()-lastUserActionAt<1500UL)) return;
  if (hasPendingTransaction()) return;
  if (uiState == UiState::STARTING || uiState == UiState::FINISHING ||
      uiState == UiState::SYNC_PENDING || uiState == UiState::LOOKUP_WORKER ||
      uiState == UiState::LOOKUP_OPERATION) return;
  if (millis() - lastActionQueueRetryAt < ACTION_QUEUE_RETRY_MS) return;
  lastActionQueueRetryAt = millis();
  if (!LittleFS.exists(ACTION_QUEUE_PATH)) return;
  if(actionQueueNextRetryAt && static_cast<int32_t>(millis()-actionQueueNextRetryAt)<0)return;

  File in=LittleFS.open(ACTION_QUEUE_PATH,"r");if(!in)return;
  String line=in.readStringUntil('\n');in.close();if(!line.length())return;
  int status=0;
  const bool sent=postActionPayload(line,&status);
  if(sent){
    if(rewriteActionQueueSkippingFirst()){
      actionQueueFailures=0;actionQueueNextRetryAt=0;
    }
    return;
  }
  // A malformed telemetry event is isolated after a definitive client error;
  // auth, throttling and server/network failures retain the head for retry.
  if(status==400||status==422){
    if(rewriteActionQueueSkippingFirst())++actionQueueDropped;
    Serial.printf("[TELEMETRY] discarded non-retryable client event status=%d dropped=%lu\n",status,(unsigned long)actionQueueDropped);
    actionQueueFailures=0;actionQueueNextRetryAt=0;return;
  }
  if(actionQueueFailures<8)++actionQueueFailures;
  uint32_t backoff=ACTION_QUEUE_RETRY_MS;
  for(uint8_t i=1;i<actionQueueFailures&&backoff<300000;i++)backoff=min<uint32_t>(backoff*2,300000);
  const uint32_t jitter=esp_random()%(backoff/10+1);
  actionQueueNextRetryAt=millis()+backoff+jitter;
}

uint32_t maxStateDurationMs(UiState state) {
  switch (state) {
    case UiState::BOOT: return 30000;
    case UiState::WIFI: return 25000;
    case UiState::BINDING: return 12000;
    case UiState::LOOKUP_WORKER:
    case UiState::LOOKUP_OPERATION: return 10000;
    case UiState::OPERATION_OK: return 12000;
    case UiState::STARTING:
    case UiState::FINISHING: return 10000;
    case UiState::FINISH_RETRY: return QUANTITY_CONFIRM_IDLE_TIMEOUT_MS;
    case UiState::START_SUCCESS: return START_SUCCESS_HOLD_MS + 3000;
    case UiState::FINISH_SUCCESS: return FINISH_SUCCESS_HOLD_MS + 3000;
    case UiState::ERROR_STATE: return BUSINESS_ERROR_HOLD_MS + 4000;
    case UiState::SYNC_PENDING: return 20000;
    case UiState::OFFLINE: return 30000;
    // Cho nhap san luong khong duoc chiem kiosk vo han.
    // Timeout chi giai phong giao dien; session san xuat tren server van mo.
    case UiState::INPUT_GOOD:
    case UiState::ASK_REWORK:
    case UiState::INPUT_REWORK:
    case UiState::INPUT_DEFECT: return QUANTITY_INPUT_IDLE_TIMEOUT_MS;
    case UiState::CONFIRM_QTY: return QUANTITY_CONFIRM_IDLE_TIMEOUT_MS;
    // Cac man hinh cho quet/chay session co the cho vo han.
    case UiState::READY:
    case UiState::WORKER_OK:
    case UiState::ACTIVE_SESSION:
    case UiState::TOUCH_TEST:
    default: return 0;
  }
}

bool sendKioskEvent(const char* eventType, const char* severity, const char* message,
                    const char* recoveryAction, uint32_t stateAgeMs) {
  if (!rt.bound || WiFi.status() != WL_CONNECTED) return false;
  DynamicJsonDocument request(1792);
  request["device_id"] = DEVICE_ID;
  request["device_name"] = DEVICE_NAME;
  request["station_code"] = STATION_CODE;
  request["firmware"] = APP_VERSION;
  request["event_type"] = eventType;
  request["event_category"] = "SYSTEM";
  request["session_trace_id"] = sessionTraceId;
  char technicalEventId[112]; if (!nextClientEventId(technicalEventId, sizeof(technicalEventId))) return false;
  request["client_event_id"] = technicalEventId;
  request["severity"] = severity;
  request["message"] = message;
  request["ui_state"] = stateName(uiState);
  request["state_age_seconds"] = stateAgeMs / 1000UL;
  request["last_user_action_seconds"] = lastUserActionAt ? (millis() - lastUserActionAt) / 1000UL : 0;
  request["queue_size"] = countPendingOfflineEvents() + (hasPendingTransaction() ? 1 : 0);
  request["offline_queue_count"] = countPendingOfflineEvents();
  request["telemetry_queue_count"] = actionQueueCount();
  request["telemetry_dropped_count"] = actionQueueDropped;
  request["background_memory_deferred"] = backgroundMemoryGuard.deferred();
  request["low_memory_deferrals"] = lowMemoryDeferrals;
  request["pending_transaction"] = hasPendingTransaction();
  request["worker_code"] = rt.hasWorker ? rt.workerCode : "";
  request["operation_name"] = rt.hasOperation ? rt.operationName : "";
  request["po_code"] = rt.hasOperation ? rt.po : "";
  request["po_code"] = rt.hasOperation ? rt.po : "";
  request["http_status"] = rt.lastHttpStatus;
  request["last_error"] = rt.lastError;
  request["wifi_rssi"] = WiFi.RSSI();
  request["free_heap"] = ESP.getFreeHeap();
  request["recovery_action"] = recoveryAction;
  request["recovery_count"] = stateRecoveryCount;

  DynamicJsonDocument response(256);
  return httpPostJson("/api/kiosk/events", request, response, true, true);
}

void recoverUiFromStuck(const char* reason, bool userRequested) {
  const uint32_t age = millis() - stateEnteredAt;
  char stuckState[32];
  safeCopy(stuckState, sizeof(stuckState), stateName(uiState));
  ++stateRecoveryCount;
  lastRecoveryAt = millis();
  safeCopy(lastRecoveryReason, sizeof(lastRecoveryReason), reason);
  Serial.printf("[STATE WATCHDOG] state=%s age=%lu reason=%s pending=%s\n",
                stuckState, static_cast<unsigned long>(age), reason,
                hasPendingTransaction() ? "YES" : "NO");
  remoteLogf("STATE WATCHDOG state=%s age=%lu reason=%s", stuckState,
             static_cast<unsigned long>(age), reason);
  const bool quantityAbandoned =
      uiState == UiState::INPUT_GOOD || uiState == UiState::INPUT_REWORK || uiState == UiState::INPUT_DEFECT ||
      uiState == UiState::CONFIRM_QTY;
  const char* eventType = userRequested ? "USER_FORCED_EXIT"
                         : (quantityAbandoned ? "ABANDONED_QTY_ENTRY" : "STUCK_STATE");
  const char* severity = userRequested || quantityAbandoned ? "WARNING" : "CRITICAL";
  const char* eventMessage = quantityAbandoned ? "QUANTITY_ENTRY_TIMEOUT" : reason;
  const char* recoveryAction = quantityAbandoned
      ? "RELEASE_KIOSK_KEEP_SERVER_SESSION"
      : "RETURN_TO_SCAN_EMPLOYEE";
  sendKioskEvent(eventType, severity, eventMessage, recoveryAction, age);
  emitActionEvent(userRequested ? "USER_CANCELLED" : "STATE_TIMEOUT", "USER_ACTION",
                  "RECOVERED", rt.lastHttpStatus, age, eventMessage);

  // Never delete a durable START/FINISH transaction here. It will continue to
  // synchronize in the background. Only clear temporary screen selections.
  clearRuntimeSelection();
  returnToReadyAfterError = false;
  rt.lastHttpStatus = 0;
  rt.lastError[0] = '\0';
  // Return the operator to a usable screen even when a durable transaction is
  // still queued. maintainConnection() keeps retrying it in the background.
  setUi(UiState::READY);
  emitActionEvent("RETURN_TO_READY", "UI_STATE", "SUCCESS");
  endSessionTrace();
}

void serviceStateWatchdog() {
  if (millis() - lastStateWatchdogAt < STATE_WATCHDOG_CHECK_MS) return;
  lastStateWatchdogAt = millis();
  // Keypad/scanner tests are local and own the screen: never recover (and
  // never emit STUCK_STATE) underneath them, e.g. while OFFLINE.
  if (keypadTestActive || qrDiagScreen.active) return;
  const uint32_t limit = maxStateDurationMs(uiState);
  if (!limit) return;
  const uint32_t age = millis() - stateEnteredAt;
  if (age > limit) recoverUiFromStuck("UI_STATE_TIMEOUT", false);
}

void drawPendingSync() {
  const bool isFinish = pendingTx.type == static_cast<uint8_t>(PendingType::FINISH);
  const char* action = isFinish ? "KẾT THÚC" : "BẮT ĐẦU";
  const char* detail = WiFi.status() == WL_CONNECTED ? "ĐANG GỬI" : "CHỜ KẾT NỐI";
  drawSimple("ĐÃ LƯU TẠM", action, detail, "TỰ ĐỘNG THỬ LẠI", C_HEADER);
}

void drawError() {
  char shortError[42];
  safeCopy(shortError, sizeof(shortError), rt.lastError);
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_ERR);
  drawPageTitle("LỖI", C_ERR);
  drawCenteredTextFit(shortError, SCREEN_LEFT_MARGIN, 120, 216, 92, FONT_SECTION, FONT_SECTION - 1, 3, C_TEXT, true);
  // TEMP DIAGNOSTIC (2026-08-22): "MAT KET NOI MAY CHU" collapses many
  // different underlying failures (WiFi not associated, TCP connect refused,
  // DNS failure, read timeout...) into one friendly message, which made this
  // exact bug impossible to pin down remotely. Surface the raw code so the
  // next occurrence is diagnosable from a photo -- remove once root-caused.
  char diag[24];
  snprintf(diag, sizeof(diag), "code %d", rt.lastHttpStatus);
  printCentered(diag, SW / 2, 214, 1, C_MUTED, true);
  // TEMP DIAGNOSTIC (2026-08-22, round 2): code -44 alone doesn't say WHY the
  // OP-scan gate picked the offline-cache-only path instead of asking the
  // server. Capture the exact gate inputs atomically at the moment of the
  // error, since serverLinkState/offlineMode can change again before anyone
  // can check the Maintenance screen after the fact.
  char diag2[40];
  const char* lt = serverLinkState == ServerLinkState::WIFI_DOWN ? "WD" :
      serverLinkState == ServerLinkState::UNREACHABLE ? "UR" :
      serverLinkState == ServerLinkState::UNKNOWN ? "UK" : "AV";
  snprintf(diag2, sizeof(diag2), "om=%d link=%s wifi=%d", offlineMode ? 1 : 0, lt,
           static_cast<int>(WiFi.status()));
  printCentered(diag2, SW / 2, 230, 1, C_MUTED, true);
  // TEMP DIAGNOSTIC (2026-08-22, round 3): whichever setError() shows on
  // screen overwrites rt.lastHttpStatus, hiding the actual background
  // failure (heartbeat/sync POST) that degraded serverLinkState in the
  // first place. lastLinkFailureStatus/Source is a separate, dedicated
  // record of THAT failure, updated only inside recordServerResult().
  char diag3[40];
  snprintf(diag3, sizeof(diag3), "last-fail %s=%d", lastLinkFailureSource, lastLinkFailureStatus);
  printCentered(diag3, SW / 2, 246, 1, C_MUTED, true);
  // TEMP DIAGNOSTIC (2026-08-22, round 4): "GET=-2" means http.begin()
  // itself returned false. Per the ESP32 core's HTTPClient::begin(client,
  // url) source, that function does ONLY string parsing (checks for ':' and
  // a http/https protocol prefix) -- no DNS/socket I/O happens at that step.
  // It can only fail if the concatenated URL is malformed, which would mean
  // SERVER_BASE was empty/corrupt in RAM at that moment (NVS itself is
  // fine, confirmed separately), or heap pressure is corrupting the String
  // operations inside that call. Surface both directly instead of guessing.
  char diag4[40];
  snprintf(diag4, sizeof(diag4), "srv_len=%d heap=%u", static_cast<int>(strlen(SERVER_BASE)),
           static_cast<unsigned>(ESP.getFreeHeap()));
  printCentered(diag4, SW / 2, 258, 1, C_MUTED, true);
  drawFooter("* QUAY LẠI", "");
}

void setUi(UiState next) {
  const UiState previous = uiState;
  uiState = next;
  stateEnteredAt = millis();

  // Luong sau khi quet Operation duoc toi gian de tranh chop nhieu man hinh:
  // WORKER_OK -> OPERATION_OK (giu nguyen trong luc gui START) -> START_SUCCESS.
  // LOOKUP_OPERATION, STARTING va SYNC_PENDING cua giao dich START chi doi state,
  // khong ve lai toan man hinh, nen nguoi dung khong bi roi mat.
  bool redrawHeaderOnly = false;

  switch (next) {
    case UiState::BOOT: drawLoading("ĐANG KHỞI ĐỘNG", "VUI LÒNG CHỜ"); break;
    case UiState::WIFI: drawLoading("ĐANG KẾT NỐI", "VUI LÒNG CHỜ"); break;
    case UiState::BINDING: drawLoading("ĐANG LIÊN KẾT", "VỚI TRẠM LÀM VIỆC"); break;
    case UiState::READY: drawReady(); break;
    case UiState::LOOKUP_WORKER:
      // Giữ nguyên màn QUÉT THẺ trong lúc lookup; có kết quả thì chuyển thẳng sang nhân viên.
      // The footer shows at once that the badge was received (lookup ~2.5 s).
      redrawHeaderOnly = true;
      drawFooter("ĐANG KIỂM TRA THẺ...");
      break;
    case UiState::WORKER_OK: drawWorker(); break;

    case UiState::LOOKUP_OPERATION:
      // Giu man hinh nhan vien trong luc lookup Operation.
      redrawHeaderOnly = true;
      drawFooter("ĐANG KIỂM TRA MÃ...");
      break;

    case UiState::OPERATION_OK:
      // Day la man hinh duy nhat hien trong luc bat dau session.
      drawOperation();
      break;

    case UiState::STARTING:
      // Giu nguyen man hinh Operation, khong chen man "DANG GUI".
      redrawHeaderOnly = true;
      break;

    case UiState::START_SUCCESS: drawStartSuccess(); break;
    case UiState::INPUT_GOOD: drawQtyInput("SẢN PHẨM ĐẠT", demoGoodQty); break;
    case UiState::INPUT_DEFECT: drawQtyInput("SẢN PHẨM LỖI", demoDefectQty); break;
    case UiState::ASK_REWORK: drawAskRework(); break;
    case UiState::INPUT_REWORK: drawQtyInput("LỖI SỬA ĐƯỢC", demoReworkQty); break;
    case UiState::CONFIRM_QTY: drawWorkerQtyConfirmation(); break;
    case UiState::FINISHING:
      // Giữ nguyên màn xác nhận trong lúc gửi, không chèn màn hình trung gian.
      redrawHeaderOnly = true;
      break;
    case UiState::FINISH_RETRY: drawFinishRetry(); break;
    case UiState::FINISH_SUCCESS: drawWorkerFinishSuccess(); break;
    case UiState::ERROR_STATE: drawError(); break;
    case UiState::OFFLINE: drawLoading("MẤT KẾT NỐI", "ĐANG THỬ LẠI"); break;

    case UiState::SYNC_PENDING:
      if (pendingTx.type == static_cast<uint8_t>(PendingType::START) ||
          previous == UiState::STARTING ||
          previous == UiState::OPERATION_OK ||
          previous == UiState::LOOKUP_OPERATION) {
        // START đang chờ server: giữ màn hình Operation.
        redrawHeaderOnly = true;
      } else if (pendingTx.type == static_cast<uint8_t>(PendingType::FINISH) ||
                 previous == UiState::FINISHING ||
                 previous == UiState::CONFIRM_QTY) {
        // FINISH đang chờ server: giữ màn hình xác nhận, không hiện "đang gửi/đồng bộ".
        redrawHeaderOnly = true;
      } else {
        drawPendingSync();
      }
      break;

    case UiState::TOUCH_TEST: drawTouchTestScreen(); break;
    default: drawReady(); break;
  }

  if (next != UiState::TOUCH_TEST) {
    drawTopClock(true);
    serviceNetworkIndicator(true);
  }
  (void)redrawHeaderOnly;
}

// ============================================================
// HTTP
// ============================================================
static void logHttpEndpoint(const char* method, const char* path) {
  const char* query = path ? strchr(path, '?') : nullptr;
  const size_t visible = query ? static_cast<size_t>(query - path) : (path ? strlen(path) : 0);
  Serial.printf("[%s] endpoint=%.*s%s\n", method, static_cast<int>(visible), path ? path : "",
                query ? " query=[redacted]" : "");
}

static void noteScannerHttpRequest(const char* baseOverride) {
  if (scannerDispatchInProgress && !baseOverride && scannerHttpGeneration < UINT32_MAX)
    ++scannerHttpGeneration;
}

struct ScannerLookupTiming {
  bool active = false;
  uint32_t startedAt = 0;
  ~ScannerLookupTiming() {
    if (active && lastScan.count) lastScan.lookupMs = millis() - startedAt;
  }
};

const char* friendlyApiError(int status, const char* code, const char* message) {
  const char* c = code ? code : "";
  String detail = message ? String(message) : String();
  detail.toUpperCase();
  if (strcmp(c, "STATION_OCCUPIED") == 0) return "TRẠM ĐANG ĐƯỢC SỬ DỤNG";
  if (strcmp(c, "DEVICE_NOT_BOUND") == 0 || strcmp(c, "KIOSK_AUTH_REQUIRED") == 0 ||
      strcmp(c, "KIOSK_AUTH_INVALID") == 0) return "CẦN LIÊN KẾT LẠI THIẾT BỊ";
  if (strcmp(c, "ACTIVE_SESSION_CONFLICT") == 0) return "NHÂN VIÊN ĐANG CÓ VIỆC";
  if (strcmp(c, "PO_NOT_STARTED") == 0) return "LỆNH SẢN XUẤT CHƯA BẮT ĐẦU";
  if (strcmp(c, "INVALID_OPERATION") == 0) return "CÔNG ĐOẠN KHÔNG HỢP LỆ";
  if (strcmp(c, "FINISH_TOKEN_MISSING") == 0) return "CÔNG VIỆC ĐÃ KẾT THÚC";
  if (strcmp(c, "DATABASE_BUSY") == 0) return "MÁY CHỦ ĐANG BẬN";
  if (detail.indexOf("COMPLETED") >= 0 || detail.indexOf("HOAN THANH") >= 0) return "CÔNG ĐOẠN ĐÃ HOÀN THÀNH";
  if (detail.indexOf("CANCELLED") >= 0 || detail.indexOf("CANCELED") >= 0 || detail.indexOf("HUY") >= 0) return "CÔNG ĐOẠN ĐÃ HỦY";
  if (detail.indexOf("WIP") >= 0 || detail.indexOf("DAU VAO") >= 0 || detail.indexOf("INPUT") >= 0) return "CHƯA CÓ SẢN PHẨM ĐẦU VÀO";
  if (detail.indexOf("DEPEND") >= 0 || detail.indexOf("PREVIOUS") >= 0 || detail.indexOf("CONG DOAN TRUOC") >= 0) return "CÔNG ĐOẠN TRƯỚC CHƯA XONG";
  if (status == 409) return "CHƯA THỂ BẮT ĐẦU";
  if (status == 400) return "THÔNG TIN CHƯA HỢP LỆ";
  if (status == 401) return "CẦN LIÊN KẾT LẠI THIẾT BỊ";
  if (status == 404) return "KHÔNG TÌM THẤY THÔNG TIN";
  if (status == 503 || status >= 500) return "MÁY CHỦ ĐANG BẬN";
  return "CHƯA THỰC HIỆN ĐƯỢC";
}

const char* workerFriendlyError(int status, const char* technical) {
  String detail = technical ? String(technical) : String();
  detail.toUpperCase();
  if (detail.indexOf("COMPLETED") >= 0 || detail.indexOf("HOAN THANH") >= 0) return "CÔNG ĐOẠN ĐÃ HOÀN THÀNH";
  if (detail.indexOf("CANCELLED") >= 0 || detail.indexOf("CANCELED") >= 0 || detail.indexOf("HUY") >= 0) return "CÔNG ĐOẠN ĐÃ HỦY";
  if (detail.indexOf("WIP") >= 0 || detail.indexOf("DAU VAO") >= 0 || detail.indexOf("INPUT") >= 0) return "CHƯA CÓ SẢN PHẨM ĐẦU VÀO";
  // BUG (found 2026-08-22, round 2): status==0 AND every setError() code
  // <= -20 in this file are local/business sentinels, not network codes --
  // e.g. status==0 for "QUET THE TRUOC" (OP scanned before worker card),
  // -43/-44 "THE|MA CHUA CO CACHE" (offline cache miss), -41/-42/-45..-52
  // (journal/session/sync bookkeeping). Only -1/-2/-3/-10 (our own
  // transport sentinels) and raw HTTPClient error codes (-1..-11 per the
  // ESP32 core) are real transport failures; every local sentinel below
  // that range was being caught by the old "status < 0" check too, so an
  // offline-cache-miss on OP scan (-44) STILL showed "MAT KET NOI MAY CHU"
  // even after the status==0 fix. Narrow the transport-failure band to
  // (-19, 0) exclusive of 0.
  const bool realTransportFailure = status < 0 && status > -20;
  if (detail.indexOf("WIFI") >= 0 || detail.indexOf("CONNECTION") >= 0 || detail.indexOf("TIMEOUT") >= 0 || realTransportFailure) return "MẤT KẾT NỐI MÁY CHỦ";
  // Any other status<=0 (local validation, or a local/business sentinel
  // <= -20) is already a short, clear, operator-facing Vietnamese string --
  // show it as-is instead of falling through to the generic
  // "CHUA THUC HIEN DUOC".
  if (status <= 0) return technical;
  const bool finishing = pendingTx.type == static_cast<uint8_t>(PendingType::FINISH) ||
                         uiState == UiState::FINISHING || uiState == UiState::CONFIRM_QTY;
  if (finishing) {
    if (status == 400) return "KIỂM TRA LẠI SỐ LƯỢNG";
    if (status == 401 || status == 403) return "THIẾT BỊ CẦN LIÊN KẾT LẠI";
    if (status == 404) return "KHÔNG TÌM THẤY PHIÊN LÀM VIỆC";
    if (status == 409) return "PHIÊN ĐÃ THAY ĐỔI - THỬ LẠI";
    if (status >= 500) return "MÁY CHỦ ĐANG BẬN - THỬ LẠI";
  }
  if (status == 409) return "CHƯA THỂ BẮT ĐẦU";
  if (detail.indexOf("KHONG TIM THAY") >= 0 || detail.indexOf("KHÔNG TÌM THẤY") >= 0) return "KHÔNG TÌM THẤY THÔNG TIN";
  if (detail.indexOf("CHUA") >= 0 || detail.indexOf("CHƯA") >= 0 || detail.indexOf("CONG DOAN") >= 0 ||
      detail.indexOf("CÔNG ĐOẠN") >= 0 || detail.indexOf("MAY CHU") >= 0 || detail.indexOf("MÁY CHỦ") >= 0 ||
      detail.indexOf("NHAN VIEN") >= 0 || detail.indexOf("NHÂN VIÊN") >= 0) return technical;
  return status >= 500 ? "MÁY CHỦ ĐANG BẬN" : "CHƯA THỰC HIỆN ĐƯỢC";
}

void setError(int status, const char* message) {
  returnToReadyAfterError = false;
  rt.lastHttpStatus = status;
  const char* technical = message && message[0] ? message : "UNKNOWN ERROR";
  Serial.printf("[ERROR] HTTP %d: %s\n", status, technical);
  remoteLogf("ERROR HTTP %d: %s", status, technical);
  if (suppressNetworkUiErrors) {
    safeCopy(rt.lastError, sizeof(rt.lastError), technical);
    return;
  }
  safeCopy(rt.lastError, sizeof(rt.lastError), workerFriendlyError(status, technical));
  setUi(UiState::ERROR_STATE);
}

void setApiError(int status, JsonDocument& response) {
  const char* code = response["error"] | "";
  const char* message = response["message"] | "";
  Serial.printf("[API ERROR] HTTP %d code=%s message=%s\n", status, code, message);
  setError(status, friendlyApiError(status, code, message));
}

void addAuthHeaders(HTTPClient& http) {
  http.addHeader("X-Station-ID", STATION_CODE);
  http.addHeader("X-Device-ID", DEVICE_ID);
  if (DEVICE_UUID[0]) http.addHeader("X-Device-UUID", DEVICE_UUID);
  if (rt.kioskToken[0] && !serverSwitchFailClosed) http.addHeader("X-Kiosk-Token", rt.kioskToken);
}

bool decodeResponse(HTTPClient& http, int status, DynamicJsonDocument& response, JsonDocument* filter = nullptr) {
  DeserializationError err = filter
      ? deserializeJson(response, http.getStream(), DeserializationOption::Filter(*filter))
      : deserializeJson(response, http.getStream());
  if (err) {
    setError(status, err.c_str());
    return false;
  }
  return true;
}

// ROOT CAUSE (found 2026-08-22, round 4, confirmed via on-device diagnostics
// + reading the ESP32 core's HTTPClient::begin() source): this one function
// serves TWO unrelated channels -- the plain-HTTP core MES API (SERVER_BASE)
// used by every worker/OP scan, and the HTTPS OTA-agent check (OTA_AGENT_BASE,
// via baseOverride) used only by checkForOta(). Every call recorded its
// result into the SAME shared serverLinkState/rt.online used to gate the
// scan online-vs-offline-cache decision. This device was never flashed with
// an OTA CA cert (MESFLOW_OTA_CA_FILE not set), so MesHttpSession::begin()
// correctly fails closed on every single OTA HTTPS attempt (by design --
// never falls back to setInsecure()) -- but that unrelated, expected-to-fail
// background check was dragging serverLinkState down to UNREACHABLE and
// forcing every OP/worker scan into offline-cache-only lookups (error -44),
// even though the real MES API was fast and healthy the whole time.
// trackLinkState=false lets a caller (checkForOta) opt this channel out of
// the shared connectivity signal entirely.
// BUG (field report 2026-09-09, "de lau quet ma lai la bi reset"): after the
// kiosk sits idle, the AP/router can age the association out. ESP-IDF's own
// auto-reconnect (WiFi.setAutoReconnect(true), set in connectWifi()) starts
// re-associating within a second or two, and maintainConnection() nudges it
// again on its own schedule -- but a scan landing inside that window used to
// fail INSTANTLY on this one status read ("WiFi chua ket noi") and the
// operator had to scan the card again, which is exactly what "bi reset"
// looks like from the floor even when the device never rebooted.
//
// Wait, briefly and boundedly, for the reconnect already in progress instead
// of giving up on the first read. Deliberately does NOT call WiFi.begin() or
// WiFi.reconnect() here: maintainConnection() owns reconnect policy (its own
// comment explains why calling disconnect/reconnect from inside a request
// path turns a transient status into a real outage). This only observes.
//
// 3s is the budget: well under setup()'s 40s task-watchdog, and the watchdog
// is fed while waiting so a slow reconnect can never turn this into a reboot.
static bool waitForWifiBriefly(uint32_t maxWaitMs = 3000) {
  if (WiFi.status() == WL_CONNECTED) return true;
  const uint32_t started = millis();
  while (millis() - started < maxWaitMs) {
    delay(100);
    esp_task_wdt_reset();
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[NETWORK] WiFi tro lai sau %lu ms cho -- khong bat nguoi dung quet lai.\n",
                    static_cast<unsigned long>(millis() - started));
      return true;
    }
  }
  return false;
}

bool httpGetJson(const char* path, DynamicJsonDocument& response, bool auth = true, JsonDocument* filter = nullptr, const char* baseOverride = nullptr, bool trackLinkState = true) {
  noteScannerHttpRequest(baseOverride);
  ScannerLookupTiming lookupTiming{scannerDispatchInProgress && !baseOverride, millis()};
  // Only the operator-facing MES channel waits. trackLinkState=false is, by
  // construction, the background OTA-agent channel (the only caller passing
  // it) -- it already fails closed by design on this fleet and must not stall
  // the main loop for 3s on a WiFi blip nobody is waiting on.
  if (!(trackLinkState ? waitForWifiBriefly() : (WiFi.status() == WL_CONNECTED))) {
    if (trackLinkState) recordServerResult(false,true,-1,"GET-wifi");
    setError(-1, "WiFi chua ket noi");
    return false;
  }

  char url[384];
  snprintf(url, sizeof(url), "%s%s", (baseOverride && baseOverride[0]) ? baseOverride : SERVER_BASE, path);
  logHttpEndpoint("GET", path);

  int lastStatus = 0;
  String lastMessage = "Ket noi API that bai";

  // ESP32 doi luc tra HTTP 0 ngay sau mot request truoc do (vi du: quet OP
  // ngay sau khi tra cuu nhan vien, hoac quet the nhan vien tiep theo ngay
  // sau khi FINISH vua ghi/flash xong). Thu lai mot lan bang WiFiClient/
  // HTTPClient moi, khong lam mat worker dang duoc chon.
  // BUG CU: vong lap dung o "attempt <= 1" nen chi chay dung 1 lan --
  // retry duoi day (if (attempt < 2) delay(300)) khong bao gio co co hoi
  // chay lan thu 2, nen 1 lan HTTP 0 thoang qua la lap tuc bao "MAT KET
  // NOI MAY CHU" va bat nguoi dung phai quet lai ma.
  for (int attempt = 1; attempt <= 2; ++attempt) {
    MesHttpSession net;

    // Do lac lo: measured server TTFB alone is ~0.6-0.9s on a good link; the
    // old 1200ms connect / 2200ms request budget leaves almost no margin for
    // real WiFi/DNS/TCP latency on the device, so scans were timing out for
    // real (not just the transient "HTTP 0" case above) even on strong WiFi.
    // Match httpPostJson()'s non-quick budget -- this GET gates the live
    // scan UX just as much as those POSTs do.
    if (!net.begin(url, 4000, 6000, 15, true, false, NetworkRequestKind::JSON_GET)) {
      lastStatus = -2;
      lastMessage = "http.begin that bai";
    } else {
      HTTPClient& http = net.http();
      if (auth) addAuthHeaders(http);

      const uint32_t httpStartedAt = beginHttpPhase(NetworkRequestKind::JSON_GET);
      int status = http.GET();
      finishHttpPhase(httpStartedAt, NetworkRequestKind::JSON_GET);
      lastStatus = status;
      rt.lastHttpStatus = status;

      if (status > 0) {
        response.clear();
        bool decoded = decodeResponse(http, status, response, filter);
        net.end();

        if (!decoded){if (trackLinkState) recordServerResult(false,false,status,"GET-decode");return false;}
        if (trackLinkState) recordServerResult(status < 500,false,status,"GET");
        Serial.printf("[GET OK] HTTP=%d json_used=%u heap=%u\n", status,
                      static_cast<unsigned>(response.memoryUsage()),
                      static_cast<unsigned>(ESP.getFreeHeap()));

        if (status < 200 || status >= 300) {
          setApiError(status, response);
          return false;
        }
        return true;
      }

      lastMessage = HTTPClient::errorToString(status);
      Serial.printf("[GET RETRY] lan %d HTTP %d: %s\n", attempt, status, lastMessage.c_str());
      net.end();
    }

    if (attempt < 2) {
      // Do not restart Wi-Fi from inside an HTTP transaction. The ESP32 Wi-Fi
      // status can briefly leave WL_CONNECTED while a socket is being closed.
      // maintainConnection() owns reconnect policy after a confirmed outage.
      delay(300);
    }
  }

  setError(lastStatus, lastMessage.c_str());
  if (trackLinkState) recordServerResult(false,false,lastStatus,"GET");
  return false;
}

bool httpPostJson(const char* path,
                  DynamicJsonDocument& request,
                  DynamicJsonDocument& response,
                  bool auth,
                  bool quick,
                  const char* baseOverride,
                  bool trackLinkState) {
  noteScannerHttpRequest(baseOverride);
  // Same reconnect-window fix as httpGetJson(), with one exception: `quick`
  // callers skip this explicit Wi-Fi wait and use shorter transport timeouts.
  // They still block the loop during DNS/TLS/response handling; those settings
  // are not a complete request deadline.
  // START/FINISH (quick=false) gets the wait. The independent OTA channel
  // never waits for MES reconnect or contributes MES link evidence.
  const bool wifiUp = (quick || !trackLinkState) ? (WiFi.status() == WL_CONNECTED) : waitForWifiBriefly();
  if (!wifiUp) {
    if (trackLinkState) recordServerResult(false,true,-1,"POST-wifi");
    setError(-1, "WiFi chua ket noi");
    return false;
  }

  mfhttp::InternalBuffer requestBuffer(mfhttp::kPostUrlCapacity + mfhttp::kPostBodyCapacity);
  if (!requestBuffer) {
    setError(-4, "Bo nho POST khong du");
    return false;
  }
  char* url = requestBuffer.data();
  char* body = url + mfhttp::kPostUrlCapacity;
  const int urlLength = snprintf(url, mfhttp::kPostUrlCapacity, "%s%s",
                                 (baseOverride && baseOverride[0]) ? baseOverride : SERVER_BASE, path);
  if (urlLength < 0 || static_cast<size_t>(urlLength) >= mfhttp::kPostUrlCapacity) {
    setError(-4, "URL POST qua lon");
    return false;
  }

  size_t bodyLen = serializeJson(request, body, mfhttp::kPostBodyCapacity);
  if (bodyLen == 0 || bodyLen >= mfhttp::kPostBodyCapacity) {
    setError(-3, "JSON request qua lon");
    return false;
  }

  logHttpEndpoint("POST", path);
  // Request bodies can contain device_secret, tokens, Wi-Fi and enrollment data.
  // Keep payloads out of serial/remote logs; status and response diagnostics
  // below are sufficient for transport troubleshooting.

  int lastStatus = 0;
  String lastMessage = "Ket noi API that bai";

  const int maxAttempts = quick ? 1 : 2;
  const uint16_t connectTimeoutMs = quick ? 500 : 4000;
  const uint16_t requestTimeoutMs = quick ? 1200 : 6000;

  for (int attempt = 1; attempt <= maxAttempts; ++attempt) {
    MesHttpSession net;

    if (!net.begin(url, connectTimeoutMs, requestTimeoutMs, quick ? 4 : 15,
                   true, false, NetworkRequestKind::JSON_POST)) {
      lastStatus = -2;
      lastMessage = "http.begin that bai";
    } else {
      HTTPClient& http = net.http();
      addJsonHeaders(http);
      if (auth) addAuthHeaders(http);

      const uint32_t httpStartedAt = beginHttpPhase(NetworkRequestKind::JSON_POST);
      int status = http.POST(reinterpret_cast<uint8_t*>(body), bodyLen);
      finishHttpPhase(httpStartedAt, NetworkRequestKind::JSON_POST);
      lastStatus = status;
      rt.lastHttpStatus = status;

      if (status > 0) {
        response.clear();
        bool decoded = decodeResponse(http, status, response);
        net.end();

        if (!decoded){if (trackLinkState) recordServerResult(false,false,status,"POST-decode");return false;}
        if (trackLinkState) recordServerResult(status < 500,false,status,"POST");
        Serial.printf("[GET OK] HTTP=%d json_used=%u heap=%u\n", status,
                      static_cast<unsigned>(response.memoryUsage()),
                      static_cast<unsigned>(ESP.getFreeHeap()));

        if (status < 200 || status >= 300) {
          setApiError(status, response);
          return false;
        }
        return true;
      }

      lastMessage = HTTPClient::errorToString(status);
      Serial.printf("[POST RETRY] lan %d HTTP %d: %s\n", attempt, status, lastMessage.c_str());
      net.end();
    }

    if (attempt < maxAttempts) {
      // Keep the network interface untouched between retries. A transient
      // WL_CONNECTED change after POST/HTTPClient::end() is not proof that the
      // access point was lost. The background connection manager will recover
      // only after the disconnect has persisted long enough.
      delay(quick ? 50 : 350);
    }
  }

  setError(lastStatus, lastMessage.c_str());
  if (trackLinkState) recordServerResult(false,false,lastStatus,"POST");
  return false;
}

void urlEncode(const char* input, char* output, size_t outputSize) {
  static const char hex[] = "0123456789ABCDEF";
  size_t w = 0;
  for (size_t i = 0; input && input[i]; ++i) {
    uint8_t c = static_cast<uint8_t>(input[i]);
    bool safe = isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~';
    if (safe) {
      if (w + 1 >= outputSize) break;
      output[w++] = static_cast<char>(c);
    } else {
      if (w + 3 >= outputSize) break;
      output[w++] = '%';
      output[w++] = hex[c >> 4];
      output[w++] = hex[c & 0x0F];
    }
  }
  output[w] = '\0';
}

// ============================================================
// API operations
// ============================================================
// Unusable slots (empty, or a factory label without a person-entered
// password) read as "" so every caller below skips them.
static const char* wifiSlotSsid(int8_t i) { return wifiSlotUsable(i) ? wifiSsidBuf(i) : ""; }
static const char* wifiSlotPass(int8_t i) { return wifiSlotUsable(i) ? wifiPassBuf(i) : ""; }
static void wifiUsableSlots(bool configured[mfwifi::SLOT_COUNT]) {
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) configured[k] = wifiSlotUsable(k);
}
static bool wifiExtraNetworks() {
  for (int8_t k = 1; k < mfwifi::SLOT_COUNT; ++k) if (wifiSlotUsable(k)) return true;
  return false;
}
static bool wifiAnyUsable() { return wifiSlotUsable(0) || wifiExtraNetworks(); }
static uint32_t wifiPreferredCheckAt = 0;

static bool wifiDriverSsidIs(const char* ssid) {
  wifi_config_t conf;
  return esp_wifi_get_config(WIFI_IF_STA, &conf) == ESP_OK &&
         !strncmp(reinterpret_cast<const char*>(conf.sta.ssid), ssid, 32);
}

static_assert(mfroam::AUTH_OPEN == WIFI_AUTH_OPEN && mfroam::AUTH_WPA2_PSK == WIFI_AUTH_WPA2_PSK &&
              mfroam::AUTH_WPA_WPA2_PSK == WIFI_AUTH_WPA_WPA2_PSK && mfroam::AUTH_WPA3_PSK == WIFI_AUTH_WPA3_PSK &&
              mfroam::AUTH_WPA2_WPA3_PSK == WIFI_AUTH_WPA2_WPA3_PSK && mfroam::AUTH_WPA3_EXT_PSK == WIFI_AUTH_WPA3_EXT_PSK &&
              mfroam::AUTH_WPA3_EXT_PSK_MIXED == WIFI_AUTH_WPA3_EXT_PSK_MIXED_MODE,
              "mesflow_wifi_roam_policy.h auth values must match the SDK");
// True while the driver config holds a one-attempt BSSID (DHCP-failure retry
// on another AP). RAM only; the next unpinned start clears it.
static bool wifiStationPinned = false;

// The ONLY way the firmware starts the station. Native same-SSID AP choice:
// all-channel scan sorted by RSSI (Arduino's default FAST_SCAN joins the first
// AP heard), failure_retry_cnt moves to the next AP of the SSID when auth or
// association fails. The driver keeps this config for its own auto-reconnect.
// Never persisted (WiFi.persistent(false)); a BSSID is set only when given.
static void wifiStartStation(const char* ssid, const char* pass, const uint8_t* bssid = nullptr) {
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  WiFi.begin(ssid, pass, 0, bssid, false);
  wifi_config_t conf;
  if (esp_wifi_get_config(WIFI_IF_STA, &conf) == ESP_OK) {
    conf.sta.failure_retry_cnt = bssid ? 0 : mfroam::AP_FAILURE_RETRY_CNT;
    esp_wifi_set_config(WIFI_IF_STA, &conf);
  }
  wifiStationPinned = bssid != nullptr;
  esp_wifi_connect();
}

static void wifiBeginSlot(int8_t slot, const uint8_t* bssid = nullptr) {
  if (slot < 0 || slot >= mfwifi::SLOT_COUNT || !wifiSlotSsid(slot)[0]) return;
  wifiSlot = slot;
  wifiPreferredCheckAt = millis();
  Serial.printf("[NETWORK] Connecting configured WiFi priority %d%s\n", slot + 1,
                bssid ? " (one attempt on another AP of the same SSID)" : "");
  // Stop a pending reconnect before applying another STA config. Verify the
  // driver accepted it; otherwise do not assume the bookkeeping changed.
  for (uint8_t attempt = 0; attempt < 3; ++attempt) {
    WiFi.disconnect(false, false);
    delay(150);
    wifiStartStation(wifiSlotSsid(slot), wifiSlotPass(slot), bssid);
    if (wifiDriverSsidIs(wifiSlotSsid(slot))) return;
    delay(500);
  }
  Serial.printf("[NETWORK] Driver rejected configured WiFi priority %d\n", slot + 1);
}

// One async scan at a time, owned by the code that started it.
enum class WifiScanOwner : uint8_t { NONE, PREFERRED, NO_IP };
static WifiScanOwner wifiScanOwner = WifiScanOwner::NONE;
static uint32_t wifiScanStartedAt = 0;
static bool wifiScanStart(WifiScanOwner owner) {
  if (wifiScanOwner != WifiScanOwner::NONE) return false;
  if (WiFi.scanNetworks(true) == WIFI_SCAN_FAILED) return false;
  wifiScanOwner = owner;
  wifiScanStartedAt = millis();
  return true;
}
// >= 0: `owner`'s scan finished with n results (caller reads, then scanDelete).
// WIFI_SCAN_RUNNING: still running or not `owner`'s. WIFI_SCAN_FAILED: failed
// or abandoned after SCAN_TIMEOUT_MS (results already freed).
static int16_t wifiScanPoll(WifiScanOwner owner) {
  if (wifiScanOwner != owner) return WIFI_SCAN_RUNNING;
  const int16_t n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) {
    if (!mfroam::elapsed(millis(), wifiScanStartedAt, mfroam::SCAN_TIMEOUT_MS)) return WIFI_SCAN_RUNNING;
    WiFi.scanDelete();
    wifiScanOwner = WifiScanOwner::NONE;
    return WIFI_SCAN_FAILED;
  }
  wifiScanOwner = WifiScanOwner::NONE;
  if (n < 0) { WiFi.scanDelete(); return WIFI_SCAN_FAILED; }
  return n;
}

// Strongest compatible AP of `slot`'s SSID in a finished scan, other than
// `exclude`. Unknown SSIDs are never returned. No heap/stack arrays.
static bool wifiScanBestSameSsid(int16_t n, int8_t slot, const uint8_t* exclude, uint8_t outBssid[6], int32_t& outRssi) {
  const char* ssid = wifiSlotSsid(slot);
  const bool hasPassword = wifiSlotPass(slot)[0] != '\0';
  bool have = false;
  for (int16_t i = 0; i < n; ++i) {
    String apSsid; uint8_t auth = 0; int32_t rssi = -127, channel = 0; uint8_t* bssid = nullptr;
    if (!WiFi.getNetworkInfo(i, apSsid, auth, rssi, bssid, channel)) continue;
    const mfroam::ScanAp ap{apSsid.c_str(), bssid, rssi, auth};
    if (!mfroam::candidateEligible(ap, ssid, hasPassword, exclude)) continue;
    if (!have || rssi > outRssi) { have = true; outRssi = rssi; memcpy(outBssid, bssid, 6); }
  }
  return have;
}

static void wifiSyncSlotFromDriver() {
  const String now = WiFi.SSID();
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) {
    if (wifiSlotSsid(k)[0] && now == wifiSlotSsid(k)) { wifiSlot = k; return; }
  }
}

static int8_t pickKnownNetwork(int16_t n) {
  int32_t best[mfwifi::SLOT_COUNT];
  bool configured[mfwifi::SLOT_COUNT];
  wifiUsableSlots(configured);
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) best[k] = -127;
  for (int16_t i = 0; i < n; ++i) {
    for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) {
      if (configured[k] && WiFi.SSID(i) == wifiSlotSsid(k) && WiFi.RSSI(i) > best[k])
        best[k] = WiFi.RSSI(i);
    }
  }
  return mfwifi::chooseKnownNetwork(configured, best);
}

bool connectWifi() {
  setUi(UiState::WIFI);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.persistent(false);
  int8_t first = 0;
  if (wifiExtraNetworks()) {
    const int16_t n = WiFi.scanNetworks(false, true);
    esp_task_wdt_reset();
    const int8_t pick = n > 0 ? pickKnownNetwork(n) : -1;
    WiFi.scanDelete();
    if (pick >= 0) first = pick;
  }
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT && WiFi.status() != WL_CONNECTED; ++k) {
    const int8_t slot = k == 0 ? first : (k <= first ? k - 1 : k);
    if (!wifiSlotSsid(slot)[0]) continue;
    wifiBeginSlot(slot);
    const uint32_t started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < (k == 0 ? 20000UL : 15000UL)) {
      delay(250);
      esp_task_wdt_reset();
    }
  }

  if (WiFi.status() != WL_CONNECTED) {
    rt.online = false;
    setError(-10, "Khong ket noi duoc WiFi");
    return false;
  }

  rt.online = true;
  wifiSyncSlotFromDriver();
  Serial.printf("WiFi OK. IP=%s RSSI=%d dBm\n",
                WiFi.localIP().toString().c_str(), WiFi.RSSI());
  return true;
}

bool bindKiosk() {
  // An unfinished switch or an unacceptable (public http://) server: the
  // device secret is never posted (#63 review blocker 1).
  if (serverSwitchFailClosed || !hasServerConfig()) return false;
  // Bind is a background network operation. Never leave the kiosk stuck on
  // the temporary BINDING screen after success or failure.
  const UiState previousUi = uiState;
  const bool showBindingScreen =
      previousUi == UiState::BOOT || previousUi == UiState::WIFI ||
      previousUi == UiState::BINDING;
  if (showBindingScreen) setUi(UiState::BINDING);

  DynamicJsonDocument request(768);
  DynamicJsonDocument response(1536);

  if (!DEVICE_UUID[0] || !DEVICE_SECRET[0]) {
    setError(-20, "DEVICE_IDENTITY_MISSING");
    if (showBindingScreen) setUi(UiState::READY);
    return false;
  }

  request["device_uuid"] = DEVICE_UUID;
  request["device_secret"] = DEVICE_SECRET;
  request["device_id"] = DEVICE_ID;       // metadata/legacy display only
  request["device_name"] = DEVICE_NAME;
  request["station_code"] = STATION_CODE; // server is authoritative
  request["force"] = false;
  request["hostname"] = DEVICE_ID;
  request["os"] = "ESP32-S3";
  request["firmware_version"] = FW_VERSION;
  request["firmware_build"] = FW_BUILD_ID;
  request["hardware_model"] = HW_MODEL;
  request["hardware_profile"] = HW_PROFILE;
  request["firmware_artifact_id"] = otaRunningArtifact;
  request["ota_capable"] = inactiveOtaPartition() != nullptr;
  request["boot_id"] = String(bootId, HEX);
  request["boot_reason"] = String((int)esp_reset_reason());
  request["browser"] = "MESFlow Embedded Kiosk";

  // Suppress the UI side effect of httpPostJson()'s own setError(): when bind
  // is retried mid-flow (rt.bound went false while the kiosk was already on
  // READY/scanning, not on the boot BINDING screen), an unsuppressed failure
  // here would flip straight to ERROR_STATE ("MAT KET NOI MAY CHU") and never
  // get reverted, since the "if (showBindingScreen) setUi(READY)" below only
  // fires for the boot-time case. Bind failures are background/retryable and
  // must never hijack whatever screen the operator is currently looking at.
  const bool previousSuppress = suppressNetworkUiErrors;
  suppressNetworkUiErrors = true;
  const bool bindPosted = httpPostJson("/api/kiosk/connect", request, response, false);
  suppressNetworkUiErrors = previousSuppress;
  if (!bindPosted) {
    const char* errCode = response["error"] | "";
    if (rt.lastHttpStatus == 403 && strcmp(errCode, "KIOSK_ENROLLMENT_PENDING") == 0) {
      char local[7]; computeEnrollmentCode(local);
      const char* serverCode = response["enrollment_code"] | "";
      const bool changed = !enrollmentPending || strcmp(enrollmentCode, local) != 0;
      enrollmentPending = true; safeCopy(enrollmentCode, sizeof(enrollmentCode), local);
      bindBlock = mfbind::Block::NONE;
      Serial.printf("[BIND] ENROLLMENT_PENDING code=%s server_code=%s%s\n", local, serverCode,
                    strcmp(local, serverCode) == 0 ? "" : " (KHAC MA: khong duyet!)");
      if (changed && (uiState == UiState::READY || uiState == UiState::OFFLINE)) redrawProductionUi();
    }
    // Show refusals that need an admin instead of failing silently. A
    // transport failure (no HTTP answer) keeps the previous classification.
    if (rt.lastHttpStatus == 401 || rt.lastHttpStatus == 403) {
      const mfbind::Block block = enrollmentPending ? mfbind::Block::NONE
          : mfbind::classify(rt.lastHttpStatus, errCode, response["message"] | "");
      if (block != bindBlock) {
        bindBlock = block;
        Serial.printf("[BIND] BLOCKED reason=%s (admin action needed; no auto-retry change)\n", mfbind::name(block));
        if (uiState == UiState::READY || uiState == UiState::OFFLINE) redrawProductionUi();
      }
    }
    Serial.println("[BIND] That bai; kiosk van vao READY va se thu lai nen.");
    remoteLogf("BIND failed HTTP=%d error=%s", rt.lastHttpStatus, rt.lastError);
    if (showBindingScreen) setUi(UiState::READY);
    return false;
  }

  const char* token = response["kiosk_token"] | "";
  if (!token[0]) {
    setError(200, "Server khong tra kiosk_token");
    Serial.println("[BIND] Khong co kiosk_token; quay ve READY.");
    setUi(UiState::READY);
    return false;
  }

  const bool wasEnrollmentPending = enrollmentPending;
  char previousToken[sizeof(rt.kioskToken)], previousStation[sizeof(STATION_CODE)];
  safeCopy(previousToken, sizeof(previousToken), rt.kioskToken);
  safeCopy(previousStation, sizeof(previousStation), STATION_CODE);
  safeCopy(rt.kioskToken, sizeof(rt.kioskToken), token);
  const char* assignedStation = response["station_code"] | "";
  if (assignedStation[0]) safeCopy(STATION_CODE, sizeof(STATION_CODE), assignedStation);
  // A successful HTTP response is insufficient: keep pending/retryable until
  // the token, issuing server and station have been written and read back.
  if (!saveCurrentCredential()) {
    safeCopy(rt.kioskToken, sizeof(rt.kioskToken), previousToken);
    safeCopy(STATION_CODE, sizeof(STATION_CODE), previousStation);
    Serial.println("[BIND] Credential save failed; approval remains retryable.");
    remoteLogf("BIND credential persistence failed");
    if (showBindingScreen) setUi(UiState::READY);
    return false;
  }
  rt.bound = true;
  enrollmentPending = false; enrollmentCode[0] = '\0';
  bindBlock = mfbind::Block::NONE;
  if (wasEnrollmentPending) identityDisplayChanges.approved();
  // Keep the server-approved station consistent across both existing NVS namespaces.
  // This is a persistence fix only; Multi-OP and scanner logic are unchanged.
  if (!saveDeviceConfig()) {
    Serial.println("[BIND] Warning: station config save failed");
  }

  adoptServerDeviceName(response["device_name"]);
  adoptServerDisplayNumber(response["display_number"]);
  Serial.println("Kiosk bind OK; token da luu NVS.");
  remoteLogf("BIND OK station=%s", STATION_CODE);
  if (showBindingScreen || uiState == UiState::BINDING) {
    setUi(UiState::READY);
    Serial.println("[READY] Bind thanh cong; san sang quet the.");
  }
  refreshDeviceIdentityDisplay();
  return true;
}

bool lookupQr(const char* qr, bool expectingWorker) {
  const uint32_t actionStartedAt = millis();
  setUi(expectingWorker ? UiState::LOOKUP_WORKER : UiState::LOOKUP_OPERATION);

  char encoded[256];
  char path[320];
  urlEncode(qr, encoded, sizeof(encoded));
  snprintf(path, sizeof(path), "/api/lookup?qr=%s", encoded);

  // Parse only fields used by the kiosk. The server lookup response can contain
  // a large active_session object and an entire active_sessions array. Filtering
  // while streaming avoids retaining unused JSON and greatly reduces heap/stack
  // pressure, especially when PSRAM is not detected.
  DynamicJsonDocument filter(1024);
  filter["type"] = true;
  filter["message"] = true;
  filter["error"] = true;
  filter["worker"]["id"] = true;
  filter["worker"]["code"] = true;
  filter["worker"]["employee_code"] = true;
  filter["worker"]["name"] = true;
  filter["operation"]["id"] = true;
  filter["operation"]["code"] = true;
  filter["operation"]["name"] = true;
  filter["operation"]["qr"] = true;
  filter["operation"]["operation_code"] = true;
  filter["operation"]["operation_name"] = true;
  filter["operation"]["operation_qr"] = true;
  // Server-owned cache policy for an online-learned row (newer servers).
  filter["operation"]["status"] = true;
  filter["operation"]["po_status"] = true;
  filter["operation"]["alias_flags"] = true;
  filter["operation"]["cacheable"] = true;
  const char* sessionFields[] = {
      "id", "session_group_id", "start_time", "operation_id",
      "operation_code", "operation_name", "operation_qr", "po", "part"};
  for (const char* key : sessionFields) {
    filter["active_session"][key] = true;
    filter["active_sessions"][0][key] = true;
  }

  DynamicJsonDocument response(6144);   // up to MAX_OPEN_OPS sessions
  if (!httpGetJson(path, response, true, &filter)) {
    emitActionEvent(expectingWorker ? "EMPLOYEE_REJECTED" : "OPERATION_REJECTED",
                    "API_RESULT", "FAILED", rt.lastHttpStatus,
                    millis() - actionStartedAt, rt.lastError);
    return false;
  }

  const char* type = response["type"] | "";

  if (expectingWorker) {
    if (strcmp(type, "worker") != 0) {
      setError(200, "QR khong phai nhan vien");
      emitActionEvent("EMPLOYEE_REJECTED", "API_RESULT", "REJECTED", 200, millis() - actionStartedAt, rt.lastError);
      return false;
    }

    JsonObject worker = response["worker"];
    rt.workerId = worker["id"] | 0;
    rt.hasWorker = true;
    safeCopy(rt.workerQr, sizeof(rt.workerQr), qr);
    safeCopy(rt.workerCode, sizeof(rt.workerCode), worker["code"] | worker["employee_code"] | "");
    safeCopy(rt.workerName, sizeof(rt.workerName), worker["name"] | "Khong ro ten");
    cacheWorkerNow(qr, rt.workerCode, rt.workerName);

    JsonArray active = response["active_sessions"].as<JsonArray>();
    JsonObject activeSingle = response["active_session"].as<JsonObject>();
    clearOpenOps();
    auto addServerSession = [](JsonObject s) {
      OpenOp o;
      o.sessionId = s["id"] | 0;
      if (o.sessionId <= 0) return;
      o.operationId = s["operation_id"] | 0;
      safeCopy(o.opQr, sizeof(o.opQr), s["operation_qr"] | "");
      if (finishPendingFor(rt.workerQr, o.opQr, o.operationId)) {
        Serial.printf("[MULTI-OP] session %d da ket thuc tren may, cho dong bo -> an\n", o.sessionId);
        return;
      }
      safeCopy(o.opName, sizeof(o.opName), s["operation_name"] | "Cong doan dang mo");
      safeCopy(o.po, sizeof(o.po), s["po"] | "");
      safeCopy(o.part, sizeof(o.part), s["part"] | "");
      if (!addOpenOp(o)) Serial.printf("[MULTI-OP] bo qua session %d (trung hoac qua %u)\n", o.sessionId, MAX_OPEN_OPS);
    };
    if (!active.isNull()) for (JsonObject s : active) addServerSession(s);
    if (openOpCount == 0 && !activeSingle.isNull()) addServerSession(activeSingle);
    // START is local-first: a session started a moment ago may not be on the
    // server yet. Add those, and drop local records the server already closed.
    mergeLocalOpenOps(rt.workerQr, true);
    Serial.printf("[MULTI-OP] %s co %u viec dang mo\n", rt.workerCode, openOpCount);
    enterAfterWorkerScan();

    emitActionEvent("EMPLOYEE_ACCEPTED", "API_RESULT", "SUCCESS", 200, millis() - actionStartedAt);
    return true;
  }

  if (strcmp(type, "operation") != 0) {
    setError(200, "QR khong phai operation");
    emitActionEvent("OPERATION_REJECTED", "API_RESULT", "REJECTED", 200, millis() - actionStartedAt, rt.lastError);
    return false;
  }

  JsonObject operation = response["operation"];
  // Never learn (or keep) a terminal operation, nor one whose PO is not
  // running: offline START must not resurrect it. Older servers omit status.
  // Absent (older server) => -1 fallback; present but not a boolean => malformed => do not learn.
  const int cacheable = operation["cacheable"].isNull() ? -1
                      : operation["cacheable"].is<bool>() ? (operation["cacheable"].as<bool>() ? 1 : 0) : 0;
  if (!mfws::learnable(operation["status"] | static_cast<const char*>(nullptr),
                       operation["po_status"] | static_cast<const char*>(nullptr), cacheable)) {
    forgetCachedOperation(operation["id"] | 0);
    setError(409, "CONG DOAN DA DONG");
    emitActionEvent("OPERATION_REJECTED", "API_RESULT", "REJECTED", 409, millis() - actionStartedAt, rt.lastError);
    return false;
  }
  rt.operationId = operation["id"] | 0;
  rt.hasOperation = true;
  safeCopy(rt.operationQr, sizeof(rt.operationQr), qr);
  safeCopy(rt.operationCode, sizeof(rt.operationCode), operation["code"] | operation["operation_code"] | "");
  safeCopy(rt.operationName, sizeof(rt.operationName), operation["name"] | "Khong ro operation");
  safeCopy(rt.po, sizeof(rt.po), operation["po"] | "");
  safeCopy(rt.part, sizeof(rt.part), operation["part"] | "");
  cacheOperationNow(operation["qr"] | qr, rt.operationId,
                    operation["code"] | operation["operation_code"] | "",
                    rt.operationName, rt.po, rt.part,
                    static_cast<uint32_t>(operation["alias_flags"] | 0));
  setUi(UiState::OPERATION_OK);
  emitActionEvent("OPERATION_ACCEPTED", "API_RESULT", "SUCCESS", 200, millis() - actionStartedAt);
  return true;
}

void resetForNextWorker();

void releaseKioskAfterStart();
void resetForNextWorker();

bool syncPendingTransaction(bool foreground) {
  if (!hasPendingTransaction()) return true;
  if (dataOriginQuarantined) return false;  // it belongs to another server: never sent here

  if (WiFi.status() != WL_CONNECTED || !rt.bound) {
    if(!convertPendingTransactionToOfflineQueue()) setUi(static_cast<PendingType>(pendingTx.type) == PendingType::FINISH
            ? UiState::FINISH_RETRY : UiState::SYNC_PENDING);
    return false;
  }

  DynamicJsonDocument request(1792);
  DynamicJsonDocument response(2304);
  const PendingType type = static_cast<PendingType>(pendingTx.type);
  const char* path = nullptr;

  if (type == PendingType::START) {
    path = "/api/session/group/start";
    request["worker_qr"] = pendingTx.workerQr;
    JsonArray ops = request.createNestedArray("operation_qrs");
    ops.add(pendingTx.operationQr);
    request["batch_token"] = pendingTx.token;
    request["started_by"] = "ESP32_KIOSK";
    request["source"] = "ESP32_KIOSK";
    request["station_id"] = STATION_CODE;
    request["device_id"] = DEVICE_ID;
  } else if (type == PendingType::FINISH) {
    path = "/api/session/group/finish";
    request["worker_qr"] = pendingTx.workerQr;
    request["session_group_id"] = pendingTx.groupId;
    request["finish_token"] = pendingTx.token;
    request["source"] = "ESP32_KIOSK";
    request["station_id"] = STATION_CODE;
    request["device_id"] = DEVICE_ID;
    JsonArray results = request.createNestedArray("results");
    JsonObject item = results.createNestedObject();
    item["session_id"] = pendingTx.sessionId;
    item["good_qty"] = pendingTx.goodQty;
    item["defect_qty"] = pendingTx.defectQty;
    // Version-1 journal compatibility: reserved marks the new three-bucket
    // schema and createdUptime carries repairable quantity for FINISH only.
    item["rework_qty"] = pendingTx.reserved == 1 ? pendingTx.createdUptime : 0;
    item["note"] = "ESP32 durable journal";
  } else {
    setError(-31, "JOURNAL KHONG HOP LE");
    return false;
  }

  if (!httpPostJson(path, request, response, true, true)) {
    // Transport failures are uncertain: the server may have committed but the
    // ACK was lost. Keep the exact token/payload and retry idempotently.
    const int status = rt.lastHttpStatus;
    const bool transportOrRetryable = status <= 0 || status == 408 || status == 429 || status >= 500;
    if (transportOrRetryable) {
      if(!convertPendingTransactionToOfflineQueue()) setUi(type == PendingType::FINISH ? UiState::FINISH_RETRY : UiState::SYNC_PENDING);
      emitActionEvent("SYNC_FAILED", "API_RESULT", "RETRY_PENDING", status, 0, rt.lastError);
      return false;
    }

    // A normal 4xx response is a definitive business rejection. Examples:
    // PO_NOT_STARTED, INVALID_OPERATION, ACTIVE_SESSION_CONFLICT. Retrying the
    // same durable START forever would leave the kiosk stuck on DANG DONG BO.
    // Delete only this rejected intent, retain the friendly API error on screen,
    // then return to READY after a short readable delay.
    Serial.printf("[PENDING] Server tu choi nghiep vu HTTP %d - huy journal dang cho.\n", status);
    clearPendingTransaction();
    rt.batchToken[0] = '\0';
    rt.finishToken[0] = '\0';
    clearRuntimeSelection();
    emitActionEvent(type == PendingType::START ? "SESSION_START_FAILED" : "SYNC_FAILED",
                    "API_RESULT", "REJECTED", status, 0, rt.lastError);
    returnToReadyAfterError = true;
    // httpPostJson()/setApiError() already selected ERROR_STATE and populated
    // rt.lastError, so do not overwrite it with SYNC_PENDING here.
    return false;
  }

  if (type == PendingType::START) {
    safeCopy(rt.activeGroupId, sizeof(rt.activeGroupId), response["group_id"] | pendingTx.token);
    JsonArray ids = response["session_ids"].as<JsonArray>();
    rt.activeSessionId = (!ids.isNull() && ids.size()) ? (ids[0] | 0) : 0;
    safeCopy(rt.workerName, sizeof(rt.workerName), pendingTx.workerName);
    safeCopy(rt.operationName, sizeof(rt.operationName), pendingTx.operationName);
    clearPendingTransaction();
    rt.batchToken[0] = '\0';
    setUi(UiState::START_SUCCESS);
    emitActionEvent("SESSION_STARTED", "API_RESULT", "SUCCESS", 200);
    emitActionEvent("SYNC_SUCCESS", "API_RESULT", "SUCCESS", 200);
    return true;
  }

  // FINISH confirmed by server. Only now may the durable journal be deleted.
  clearPendingTransaction();
  rt.finishToken[0] = '\0';
  rt.activeSessionId = 0;
  rt.activeGroupId[0] = '\0';
  emitActionEvent("SYNC_SUCCESS", "API_RESULT", "SUCCESS", 200);
  // Do not draw from inside syncPendingTransaction(): the HTTP/TLS stack is
  // still in use. After it unwinds, show FINISH_SUCCESS for a readable
  // confirmation period, then reset the local selection in loop().
  deferredFinishReset = true;
  Serial.printf("[FINISH] ACK OK; defer UI reset. heap=%u min_heap=%u stack_free_words=%u\n",
                static_cast<unsigned>(ESP.getFreeHeap()),
                static_cast<unsigned>(ESP.getMinFreeHeap()),
                static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
  return true;
}

bool startSession() {
  if (!rt.hasWorker || !rt.hasOperation || !rt.workerQr[0] || !rt.operationQr[0]) {
    setError(0, "CAN QUET THE VA MA");
    return false;
  }
  // LOCAL-FIRST invariant: the START exists in the append-only LittleFS
  // journal before the worker sees success. Network only decides sync now/later.
  return offlineLookupOperationAndStart(rt.operationQr);
}

bool finishSession() {
  if (!rt.workerQr[0] || !rt.activeSessionId) {
    setError(0, "CHUA CO SESSION");
    return false;
  }
  emitActionEvent("QUANTITY_CONFIRMED", "USER_ACTION", "SUCCESS");
  const uint32_t seq=nextDeviceSequence(),epoch=currentEpoch();
  char eventId[64],localId[56];makeToken("FINISH",eventId,sizeof(eventId));
  snprintf(localId,sizeof(localId),"SERVER:%ld",(long)rt.activeSessionId);
  if(!appendOfflineEventWithIdentity(OfflineEventType::FINISH,eventId,seq,localId,
      rt.workerQr,rt.workerName,rt.operationQr,rt.operationName,demoGoodQty,
      demoDefectQty,epoch,demoReworkQty)){
    setError(-30,"KHÔNG LƯU ĐƯỢC - BÁO QUẢN LÝ");return false;
  }
  {
    int si=findOfflineSessionForOp(rt.workerQr,rt.operationQr,rt.operationId);
    if(si>=0&&!offlineSessions[si].finishPending){removeOfflineSessionAt(si);saveOfflineSessions();}
  }
  Serial.printf("[OFFLINE] local-first FINISH event=%s pending=%u\n",eventId,countPendingOfflineEvents());
  drawSimple("ĐÃ GHI NHẬN",countPendingOfflineEvents()>0?"CHỜ ĐỒNG BỘ":"","","",C_OK);
  delay(900);resetForNextWorker();return true;
}

bool canSendHeartbeat() {
  // Avoid only the exact moments where a business HTTP request is active.
  // Other screens still report state age so the backend can detect a stuck UI.
  return uiState != UiState::STARTING && uiState != UiState::FINISHING &&
         uiState != UiState::BINDING && uiState != UiState::WIFI;
}

// Kiosk-management device details, contract v1 (mesflow_device_details.h).
// Local driver reads only (no network call, no scan); sent solely inside the
// authenticated heartbeat to SERVER_BASE. Never the Wi-Fi password or token.
static void addHeartbeatDeviceDetails(JsonDocument& request) {
  request["device_details_version"] = mfdetails::kVersion;
  if (WiFi.status() == WL_CONNECTED) {
    const String ssid = WiFi.SSID();
    char clean[mfdetails::kSsidCap];
    if (mfdetails::sanitizeSsid(ssid.c_str(), ssid.length(), clean, sizeof(clean)) > 0) request["wifi_ssid"] = clean;
  }
  char mac[18];
  const String rawMac = WiFi.macAddress();
  if (mfusb::canonicalMac(rawMac.c_str(), mac)) request["mac_address"] = mac;
  if (DEVICE_UUID[0]) request["device_uuid"] = DEVICE_UUID;
  char origin[mfdetails::kOriginCap];
  if (mfdetails::serverOrigin(SERVER_BASE, origin, sizeof(origin))) request["server_origin"] = origin;
  request["boot_count"] = kioskBootCount;
  request["reset_reason"] = resetReasonName(bootResetReason);
  request["abnormal_boot_streak"] = abnormalBootStreak;
}

static void removeHeartbeatDeviceDetails(JsonDocument& request) {
  for (size_t i = 0; i < mfdetails::kAddedKeyCount; ++i) request.remove(mfdetails::kAddedKeys[i]);
}

bool sendHeartbeat() {
  if (!rt.bound || WiFi.status() != WL_CONNECTED) return false;
  if (!canSendHeartbeat()) return false;
  lastHeartbeatAt = millis();
  lastHeartbeatTransportOk = false;

  // ArduinoJson 7 (locked 7.4.3): the capacity argument is ignored (elastic
  // heap); request.overflowed() means an allocation failed.
  DynamicJsonDocument request(3072);
  DynamicJsonDocument response(1024);

  request["station_code"] = STATION_CODE;
  request["device_id"] = DEVICE_ID;
  request["device_name"] = DEVICE_NAME;
  request["hostname"] = DEVICE_ID;
  request["os"] = "ESP32-S3";
  request["browser"] = "Embedded";
  request["app_version"] = APP_VERSION;
  request["firmware_version"] = FW_VERSION;
  request["firmware_build"] = FW_BUILD_ID;
  request["hardware_model"] = HW_MODEL;
  request["hardware_profile"] = HW_PROFILE;
  request["firmware_artifact_id"] = otaRunningArtifact;
  request["ota_capable"] = inactiveOtaPartition() != nullptr;
  request["boot_id"] = String(bootId, HEX);
  request["boot_reason"] = String((int)esp_reset_reason());

  // Day la trang thai cua kiosk dung chung, khong phai trang thai session tren server.
  // Chi gui context khi co du lieu. Mot so backend cu khong xu ly tot chuoi rong
  // cho cac cot/field tuy chon, dan den HTTP 500.
  if (sessionTraceId[0]) request["session_trace_id"] = sessionTraceId;
  if (rt.hasWorker) {
    if (rt.workerCode[0]) request["worker_code"] = rt.workerCode;
    if (rt.workerId > 0) request["worker_id"] = rt.workerId;
    if (rt.workerName[0]) request["worker_name"] = rt.workerName;
  }
  if (rt.hasOperation) {
    const char* opCode = rt.operationCode[0] ? rt.operationCode : rt.operationQr;
    if (opCode[0]) request["operation_code"] = opCode;
    if (rt.operationId > 0) request["operation_id"] = rt.operationId;
    if (rt.operationName[0]) request["operation_name"] = rt.operationName;
    if (rt.po[0]) request["po_code"] = rt.po;
  }
  request["ui_state"] = stateName(uiState);
  if (rt.hasWorker) request["open_operations"] = openOpCount;
  request["session_elapsed_seconds"] = 0;

  // Thong tin chan doan thiet bi.
  request["uptime_seconds"] = millis() / 1000UL;
  request["wifi_rssi"] = WiFi.RSSI();
  request["free_heap"] = ESP.getFreeHeap();
  request["min_free_heap"] = ESP.getMinFreeHeap();
  request["ip"] = WiFi.localIP().toString();
  request["heartbeat_fail_count"] = heartbeatFailCount;
  request["state_age_seconds"] = (millis() - stateEnteredAt) / 1000UL;
  request["last_user_action_seconds"] = lastUserActionAt ? (millis() - lastUserActionAt) / 1000UL : 0;
  request["loop_alive_age_ms"] = millis() - lastLoopAliveAt;
  request["queue_size"] = countPendingOfflineEvents() + (hasPendingTransaction() ? 1 : 0);
  request["offline_queue_count"] = countPendingOfflineEvents();
  request["telemetry_queue_count"] = actionQueueCount();
  request["telemetry_dropped_count"] = actionQueueDropped;
  request["background_memory_deferred"] = backgroundMemoryGuard.deferred();
  request["low_memory_deferrals"] = lowMemoryDeferrals;
  request["largest_free_block"] = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  request["free_psram"] = ESP.getFreePsram();
  request["littlefs_used_bytes"] = fsReady ? LittleFS.usedBytes() : 0;
  request["littlefs_free_bytes"] = fsReady && LittleFS.totalBytes() >= LittleFS.usedBytes() ? LittleFS.totalBytes()-LittleFS.usedBytes() : 0;
  request["pending_transaction"] = hasPendingTransaction();
  request["recovery_count"] = stateRecoveryCount;
  request["last_recovery_seconds"] = lastRecoveryAt ? (millis() - lastRecoveryAt) / 1000UL : 0;
  request["last_recovery_reason"] = lastRecoveryReason;
  addHeartbeatDeviceDetails(request);
  // Optional fields must never cost the base heartbeat (allocation failed).
  if (request.overflowed()) removeHeartbeatDeviceDetails(request);

  mfhttp::InternalBuffer requestBuffer(mfhttp::kHeartbeatUrlCapacity + mfhttp::kHeartbeatBodyCapacity);
  if (!requestBuffer) {
    lastHeartbeatHttpStatus = -4;
    if (heartbeatFailCount < 255) heartbeatFailCount++;
    recordServerResult(false, false, -4, "HB-buffer");
    Serial.println("[heartbeat] internal request buffer unavailable; no request sent");
    return false;
  }
  char* url = requestBuffer.data();
  char* body = url + mfhttp::kHeartbeatUrlCapacity;
  const int urlLength = snprintf(url, mfhttp::kHeartbeatUrlCapacity,
                                 "%s/api/station/heartbeat", SERVER_BASE);
  if (urlLength < 0 || static_cast<size_t>(urlLength) >= mfhttp::kHeartbeatUrlCapacity) {
    lastHeartbeatHttpStatus = -4;
    if (heartbeatFailCount < 255) heartbeatFailCount++;
    recordServerResult(false, false, -4, "HB-URL");
    Serial.println("[heartbeat] URL exceeds bounded request buffer; no request sent");
    return false;
  }

  MesHttpSession net;
  if (!net.begin(url, 1500, 2500, 3, true, false, NetworkRequestKind::HEARTBEAT)) {
    lastHeartbeatHttpStatus = -2;
    heartbeatFailCount++;
    // BUG (found 2026-08-22): heartbeat used to write rt.online directly with
    // its own private threshold (HEARTBEAT_FAILS_TO_OFFLINE=3), completely
    // independent of recordServerResult()'s serverLinkState (2-in-a-row)
    // that every other API call drives and that the OP/worker-scan online-
    // vs-offline-cache gate reads. The two trackers fought each other -- one
    // could mark the link back up while the other still held it down (or vice
    // versa) -- so the READY screen's title ("MAT KET NOI" is rt.online==
    // false) and the scan gate could disagree with reality even with an
    // empty sync queue and a perfectly good connection. Route heartbeat
    // through the same single source of truth as every other call.
    recordServerResult(false, WiFi.status() != WL_CONNECTED, -2, "HB-begin");
    Serial.println("[heartbeat] http.begin that bai");
    return false;
  }

  // Heartbeat khong phai nghiep vu quan trong: fail thi bo qua, khong chan kiosk lau.
  HTTPClient& http = net.http();
  addJsonHeaders(http);
  addAuthHeaders(http);

  size_t len = serializeJson(request, body, mfhttp::kHeartbeatBodyCapacity);
  if (len == 0 || len >= mfhttp::kHeartbeatBodyCapacity) {
    // Optional device details never cost a heartbeat: retry without them.
    removeHeartbeatDeviceDetails(request);
    len = serializeJson(request, body, mfhttp::kHeartbeatBodyCapacity);
  }
  if (len == 0 || len >= mfhttp::kHeartbeatBodyCapacity) {
    net.end();
    Serial.println("[heartbeat] JSON qua lon");
    return false;
  }

  const uint32_t httpStartedAt = beginHttpPhase(NetworkRequestKind::HEARTBEAT);
  int status = http.POST(reinterpret_cast<uint8_t*>(body), len);
  finishHttpPhase(httpStartedAt, NetworkRequestKind::HEARTBEAT);
  lastHeartbeatHttpStatus = status;
  lastHeartbeatTransportOk = status >= 200 && status < 300;
  String responseBody;
  bool responseJsonValid = false;
  if (status > 0) {
    responseBody = http.getString();
    if (responseBody.length()) {
      DeserializationError err = deserializeJson(response, responseBody);
      responseJsonValid = !err;
      if (err && status >= 200 && status < 300) {
        Serial.printf("[heartbeat] JSON loi: %s\n", err.c_str());
      }
    }
  }

  // HTTP 500 phai in body de tim dung traceback/message tu backend.
  if (status < 200 || status >= 300) {
    String preview = responseBody;
    if (preview.length() > 600) preview = preview.substring(0, 600);
    preview.replace("\r", " ");
    preview.replace("\n", " ");
    Serial.printf("[heartbeat] response: %s\n", preview.length() ? preview.c_str() : "<empty>");
  }

  net.end();

  if (status >= 200 && status < 300) {
    heartbeatFailCount = 0;
    lastHeartbeatSuccessAt = millis();
    const bool businessSyncPending = hasPendingTransaction() || countPendingOfflineEvents() > 0;
    if (mflink::mayPromoteOperationalLink(true, businessSyncPending, safeDegradedMode))
      recordServerResult(true);

    // Clock only from a verified-TLS heartbeat (#59 h); LAN http servers rely on NTP.
    if (strncmp(SERVER_BASE, "https://", 8) == 0 && response["server_epoch"].is<uint32_t>()) {
      syncClockFromServer(response["server_epoch"].as<uint32_t>());
      drawTopClock(true);
    }

    // Server co the tra ve config nhe trong heartbeat; field khong co thi bo qua.
    if (response["enabled"].is<bool>() && response["enabled"] == false) {
      Serial.println("[heartbeat] Server bao kiosk disabled");
    }
    if (response["config_version"].is<int>()) {
      Serial.printf("[heartbeat] config_version=%d\n", response["config_version"].as<int>());
    }
    if (responseJsonValid) {
      adoptServerDeviceName(response["device_name"]);
      adoptServerDisplayNumber(response["display_number"]);
    }
    refreshDeviceIdentityDisplay();
    adoptAdvertisedOtaAgent(response["ota_agent_url"] | "");

    Serial.printf("[heartbeat] OK RSSI=%d heap=%u\n",
                  WiFi.RSSI(), static_cast<unsigned>(ESP.getFreeHeap()));
    remoteLogf("HEARTBEAT OK RSSI=%d heap=%u", WiFi.RSSI(), static_cast<unsigned>(ESP.getFreeHeap()));
    return true;
  }

  if (heartbeatFailCount < 255) heartbeatFailCount++;
  lastHeartbeatTransportOk = false;
  recordServerResult(false, false, status, "HB");

  remoteLogf("HEARTBEAT FAIL HTTP=%d count=%u", status, static_cast<unsigned>(heartbeatFailCount));

  Serial.printf("[heartbeat] HTTP %d, fail %u/%u\n",
                status,
                static_cast<unsigned>(heartbeatFailCount),
                static_cast<unsigned>(HEARTBEAT_FAILS_TO_OFFLINE));

  if (status == 401 || status == 409) {
    rt.bound = false;
  }
  // Production answers a PENDING/DISABLED identity with 403: without this the
  // kiosk kept "Bound YES" forever and never showed the enrollment code.
  if (rt.bound && responseJsonValid &&
      mfbind::heartbeatRevokesBinding(status, mfbind::classify(status, response["error"] | "", response["message"] | ""))) {
    rt.bound = false;  // RAM only: token/NVS untouched; background bind re-enrolls
    Serial.println("[heartbeat] identity not ACTIVE on server; re-bind to show approval state");
  }
  return false;
}

static bool otaEvent(const char* status, const char* errorCode = "", const char* message = "") {
  const char* base = otaAgentBase();
  if (!base[0] || !rt.bound || WiFi.status() != WL_CONNECTED) return false;
  DynamicJsonDocument req(1536), resp(512);
  req["kiosk_id"] = DEVICE_UUID[0] ? DEVICE_UUID : DEVICE_ID;
  req["from_version"] = FW_VERSION; req["to_version"] = otaTargetVersion;
  if (otaFirmwareId[0]) { req["firmware_id"] = otaFirmwareId; req["artifact_id"] = otaFirmwareId; }
  if (otaTargetId > 0) req["target_id"] = otaTargetId;
  if (otaClaimId[0]) req["claim_id"] = otaClaimId;
  // Identity of the RUNNING image: the Agent accepts a boot ACK only when it
  // matches the pinned artifact's build/profile.
  req["build_id"] = FW_BUILD_ID;
  req["hardware_profile"] = HW_PROFILE[0] ? HW_PROFILE : otaTargetProfile;
  char cid[65];
  if (otaBootReportPending) {
    // Stable across retries/reboots: a lost response must not discard the
    // server's applied decision. Do not include credentials in the key.
    const String key = String(otaTargetId) + ":" + otaFirmwareId + ":" + otaClaimId + ":" + status;
    uint8_t digest[32];
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha); mbedtls_sha256_starts(&sha, 0);
    mbedtls_sha256_update(&sha, reinterpret_cast<const unsigned char*>(key.c_str()), key.length());
    mbedtls_sha256_finish(&sha, digest); mbedtls_sha256_free(&sha);
    for (uint8_t i = 0; i < 32; ++i) snprintf(cid + i * 2, sizeof(cid) - i * 2, "%02x", digest[i]);
    cid[64] = '\0';
    memset(digest, 0, sizeof(digest));
  } else {
    snprintf(cid, sizeof(cid), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
  }
  req["client_event_id"] = cid;
  req["status"] = status; req["error_code"] = errorCode; req["message"] = message;
  req["timestamp"] = currentEpoch();
  const bool previousSuppress = suppressNetworkUiErrors;
  suppressNetworkUiErrors = true;  // background OTA never hijacks the LCD (no ERROR_STATE)
  const bool ok = httpPostJson("/api/esp-ota/event", req, resp, true, false, base, false);
  suppressNetworkUiErrors = previousSuppress;
  return mfota::eventAcknowledged(ok, resp.containsKey("ok"), resp["ok"] | false,
                                  resp.containsKey("applied"), resp["applied"] | false);
}

static mfota::SafePoint otaSafePoint() {
  mfota::SafePointInputs in{};
  in.linkReady = WiFi.status() == WL_CONNECTED && rt.bound && rt.online;
  in.uiReady = uiState == UiState::READY;
  in.pendingTransaction = hasPendingTransaction();
  in.offlineEvents = countPendingOfflineEvents();
  in.actionQueue = actionQueueCount();
  in.maintenanceOrCalibration = maintenanceMode || keypadCalibrationRequested || keypadCalibrationInProgress;
  in.offlineMode = offlineMode;
  in.longTermSession = rt.hasWorker || rt.hasOperation || rt.activeSessionId > 0;
  in.force = otaForce;
  in.waitingMs = otaAvailableSince ? millis() - otaAvailableSince : 0;
  in.catalogRefreshBusy = catalogJobBusy();
  return mfota::evaluateSafePoint(in);
}

static void otaReportWait(mfota::SafePoint sp) {
  if (otaLastWaitEventAt && millis() - otaLastWaitEventAt < 60000UL) return;
  otaLastWaitEventAt = millis();
  Serial.printf("[OTA] WAITING_SAFE_POINT reason=%s\n", mfota::safePointReason(sp));
  otaEvent(sp == mfota::SafePoint::BLOCKED_TRANSACTION ? "OTA_BLOCKED_TRANSACTION" : "OTA_WAITING_IDLE",
           mfota::safePointReason(sp), "OTA_AVAILABLE_WAITING_SAFE_POINT");
}

static void rememberOtaBoot(const esp_partition_t* target) {
  Preferences ota; ota.begin("mf_ota", false);
  ota.putString("from", FW_VERSION); ota.putString("to", otaTargetVersion);
  ota.putString("firmware", otaFirmwareId); ota.putString("build", otaTargetBuild);
  ota.putString("profile", otaTargetProfile); ota.putString("claim", otaClaimId);
  ota.putLong("target", otaTargetId); ota.putUInt("part", target ? target->address : 0);
  ota.putBool("pending", true); ota.end();
}

static bool otaFailNow(const char* status, const char* code, const char* message) {
  otaInstallInProgress = false;
  Serial.printf("[OTA] %s %s %s\n", status, code, message ? message : "");
  otaEvent(status, code, message);
  return false;
}

static bool performOtaUpdate() {
  mfota::SafePoint sp = otaSafePoint();
  if (sp != mfota::SafePoint::SAFE) { otaReportWait(sp); return false; }
  otaInstallInProgress = true;   // from here new scans are refused (nothing recorded)
  delay(400);                    // a scan already being dispatched finishes first
  sp = otaSafePoint();
  if (sp != mfota::SafePoint::SAFE) { otaInstallInProgress = false; otaReportWait(sp); return false; }
  if (!mfota::sameHttpsOrigin(otaAgentBase(), otaDownloadUrl))
    return otaFailNow("OTA_FAILED", "OTA_ORIGIN_MISMATCH", "Download URL is not on the Agent origin");
  if (mfota::compareVersions(otaTargetVersion, FW_VERSION) < 0 && !otaAllowDowngrade)
    return otaFailNow("OTA_FAILED", "OTA_DOWNGRADE_REFUSED", otaTargetVersion);
  const esp_partition_t* next = inactiveOtaPartition();
  if (!next || otaExpectedSize == 0 || otaExpectedSize > next->size)
    return otaFailNow("OTA_FAILED", "OTA_NO_SPACE", "Firmware exceeds inactive OTA partition");
  otaEvent("OTA_DOWNLOAD_START");
  MesHttpSession net;
  if (!net.begin(String(otaDownloadUrl), 8000, 30000, 35, false, false, NetworkRequestKind::OTA_DOWNLOAD))
    return otaFailNow("OTA_FAILED", "OTA_NETWORK_ERROR", "http.begin failed");
  HTTPClient& http = net.http(); addAuthHeaders(http);
  const uint32_t httpStartedAt = beginHttpPhase(NetworkRequestKind::OTA_DOWNLOAD);
  int code = http.GET();
  finishHttpPhase(httpStartedAt, NetworkRequestKind::OTA_DOWNLOAD);
  if (code != HTTP_CODE_OK) { net.end(); return otaFailNow("OTA_FAILED", "OTA_HTTP_ERROR", String(code).c_str()); }
  int declared = http.getSize();
  if (declared <= 0 || static_cast<size_t>(declared) != otaExpectedSize) { net.end(); return otaFailNow("OTA_FAILED", "OTA_SIZE_MISMATCH", "Content-Length mismatch"); }
  if (!Update.begin(otaExpectedSize, U_FLASH)) { net.end(); return otaFailNow("OTA_FAILED", "OTA_FLASH_ERROR", Update.errorString()); }
  mbedtls_sha256_context sha; mbedtls_sha256_init(&sha); mbedtls_sha256_starts(&sha, 0);
  WiFiClient* stream = http.getStreamPtr(); uint8_t buffer[4096]; size_t written = 0;
  uint32_t lastData = millis(); bool streamFailed = false; const char* headError = nullptr;
  while (written < otaExpectedSize) {
    size_t available = stream->available();
    if (available) {
      size_t want = min(available, min(sizeof(buffer), otaExpectedSize - written));
      int got = stream->readBytes(buffer, want);
      if (got <= 0) { streamFailed = true; break; }
      size_t have = static_cast<size_t>(got);
      if (written == 0) {
        // Validate the image header + app descriptor BEFORE the first byte is
        // written: a bootloader/merged/foreign-chip image never reaches flash.
        while (have < 36 && have < otaExpectedSize && millis() - lastData < 30000) {
          size_t more = stream->available();
          if (more) { int g = stream->readBytes(buffer + have, min(more, sizeof(buffer) - have)); if (g > 0) { have += g; lastData = millis(); } }
          else if (!http.connected()) break;
          delay(1);
        }
        headError = mfota::validateAppImageHead(buffer, have, OTA_EXPECTED_CHIP_ID);
        if (headError) break;
      }
      if (Update.write(buffer, have) != have) { streamFailed = true; break; }
      mbedtls_sha256_update(&sha, buffer, have); written += have; lastData = millis();
    } else if (!http.connected() || millis() - lastData > 30000) { streamFailed = true; break; }
    delay(1);
  }
  uint8_t digest[32]; mbedtls_sha256_finish(&sha, digest); mbedtls_sha256_free(&sha); net.end();
  if (headError) { Update.abort(); return otaFailNow("OTA_FAILED", headError, "image header rejected"); }
  if (streamFailed || written != otaExpectedSize) { Update.abort(); return otaFailNow("OTA_FAILED", "OTA_SIZE_MISMATCH", "Truncated stream"); }
  char actual[65]; for (uint8_t i=0;i<32;i++) sprintf(actual+i*2, "%02x", digest[i]); actual[64]='\0';
  if (strcasecmp(actual, otaExpectedSha256) != 0) { Update.abort(); return otaFailNow("OTA_VERIFY_FAILED", "OTA_HASH_MISMATCH", actual); }
  otaEvent("OTA_DOWNLOAD_COMPLETE"); otaEvent("OTA_VERIFY_OK");
  // Only now (size + SHA256 verified) does the inactive slot become the boot target.
  if (!Update.end(true) || !Update.isFinished()) return otaFailNow("OTA_FAILED", "OTA_FLASH_ERROR", Update.errorString());
  rememberOtaBoot(next); otaEvent("OTA_REBOOTING"); delay(300); ESP.restart(); return true;
}

static uint32_t otaPendingVerifyPrintedAt = 0;
static bool otaImagePendingVerify = false;
static uint32_t otaWifiSeenAt = 0;

static void otaBootPrepare() {
  Preferences ota; ota.begin("mf_ota", true);
  otaBootReportPending = ota.getBool("pending", false);
  ota.end();
  esp_ota_img_states_t st; const esp_partition_t* running = esp_ota_get_running_partition();
  otaImagePendingVerify = running && esp_ota_get_state_partition(running, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

// Local, network-independent self-check for a freshly OTA'd image. A server
// or Agent outage never causes a rollback (no boot loop); only an image that
// cannot keep running 60 s with storage + Wi-Fi association is rolled back.
static void otaLocalSelfCheck() {
  if (!otaImagePendingVerify) return;
  if (WiFi.status() == WL_CONNECTED && !otaWifiSeenAt) otaWifiSeenAt = millis();
  const uint32_t up = millis() - bootAtMs;
  if (!otaPendingVerifyPrintedAt || millis() - otaPendingVerifyPrintedAt > 15000UL) {
    otaPendingVerifyPrintedAt = millis();
    Serial.printf("[OTA] PENDING_VERIFY %s up=%lus fs=%d wifi=%d\n", MESFLOW_FW_IDENTITY, (unsigned long)(up / 1000UL), fsReady, otaWifiSeenAt != 0);
  }
  if (fsReady && otaWifiSeenAt && up >= 60000UL) {
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
      otaImagePendingVerify = false;
      Serial.println("[OTA] SELF_CHECK_OK image marked valid (rollback cancelled)");
    }
    return;
  }
  if (up >= 15UL * 60UL * 1000UL && uiState == UiState::READY && !hasPendingTransaction()) {
    Serial.println("[OTA] SELF_CHECK_FAILED: rollback to previous image");
    esp_ota_mark_app_invalid_rollback_and_reboot();
  }
}

static void confirmPendingOtaBoot() {
  static uint32_t lastAttempt = 0;
  if (!otaBootReportPending || otaImagePendingVerify) return;  // not before the image is marked valid
  if (lastAttempt && millis() - lastAttempt < 30000UL) return;
  lastAttempt = millis();
  Preferences ota; ota.begin("mf_ota", true);
  String target = ota.getString("to", ""), firmware = ota.getString("firmware", ""), build = ota.getString("build", "");
  String profile = ota.getString("profile", ""), claim = ota.getString("claim", "");
  long tid = ota.getLong("target", 0); uint32_t part = ota.getUInt("part", 0);
  ota.end();
  safeCopy(otaTargetVersion, sizeof(otaTargetVersion), target.c_str()); safeCopy(otaFirmwareId, sizeof(otaFirmwareId), firmware.c_str());
  safeCopy(otaTargetBuild, sizeof(otaTargetBuild), build.c_str()); safeCopy(otaTargetProfile, sizeof(otaTargetProfile), profile.c_str());
  safeCopy(otaClaimId, sizeof(otaClaimId), claim.c_str()); otaTargetId = tid;
  const esp_partition_t* running = esp_ota_get_running_partition();
  // Partition address, not version text: a same-version forced reinstall and
  // a rollback carry the same FW_VERSION.
  const bool bootedTarget = part ? (running && running->address == part) : (target == FW_VERSION);
  bool sent;
  if (!bootedTarget) {
    sent = otaEvent("OTA_ROLLBACK", "OTA_BOOT_FAILED", "Bootloader returned to previous image");
  } else {
    otaEvent("OTA_BOOT_NEW_VERSION", "", MESFLOW_FW_IDENTITY);
    sent = otaEvent("OTA_HEALTHCHECK_OK", "", MESFLOW_FW_IDENTITY);
  }
  if (!sent) return;  // keep pending; retried on the next OTA cycle
  Preferences w; w.begin("mf_ota", false);
  if (bootedTarget) { w.putString("run_art", firmware); safeCopy(otaRunningArtifact, sizeof(otaRunningArtifact), firmware.c_str()); }
  w.putBool("pending", false); w.end();
  otaBootReportPending = false;
  otaTargetId = 0; otaClaimId[0] = otaFirmwareId[0] = otaTargetVersion[0] = otaTargetBuild[0] = otaTargetProfile[0] = '\0';
  Serial.printf("[OTA] BOOT_REPORTED %s\n", bootedTarget ? "TARGET" : "ROLLBACK");
}

static void checkForOta() {
  const char* base = otaAgentBase();
  if (!base[0] || !rt.bound || WiFi.status() != WL_CONNECTED || !rt.online) return;
  // HTTPS certificate validation needs a valid clock. Do not consume the
  // long polling interval while NTP is still bootstrapping.
  if (currentEpoch() < MIN_VALID_EPOCH) {
    Serial.println("[OTA] WAITING_TIME_SYNC");
    return;
  }
  const uint32_t interval = otaAvailableWaitingIdle || !otaCheckSucceeded ? otaRetryIntervalMs() : OTA_CHECK_INTERVAL_MS;
  if (lastOtaCheckAt && millis() - lastOtaCheckAt < interval) return;
  lastOtaCheckAt = millis();
  if (otaBootReportPending) confirmPendingOtaBoot();
  Serial.printf("[OTA] CHECK agent=%s version=%s profile=%s\n", base, FW_VERSION, HW_PROFILE[0] ? HW_PROFILE : "<none>");
  char path[512]; snprintf(path, sizeof(path),
    "/api/esp-ota/check?kiosk_id=%s&current_version=%s&hardware_model=%s&hardware_profile=%s&artifact_id=%s&build_id=%s&api=2",
    DEVICE_UUID[0] ? DEVICE_UUID : DEVICE_ID, FW_VERSION, HW_MODEL, HW_PROFILE, otaRunningArtifact, FW_BUILD_ID);
  DynamicJsonDocument response(2048);
  const bool previousSuppress = suppressNetworkUiErrors;
  suppressNetworkUiErrors = true;
  // trackLinkState=false: the OTA agent is a separate service from the core
  // MES API and must never affect serverLinkState/rt.online.
  const bool checked = httpGetJson(path, response, true, nullptr, base, false);
  suppressNetworkUiErrors = previousSuppress;
  if (!checked) {
    otaCheckSucceeded = false;
    if (otaCheckFailures < 16) otaCheckFailures++;
    lastOtaCheckAt = millis();
    Serial.printf("[OTA] CHECK_FAILED status=%d; retry in %lus\n", rt.lastHttpStatus,
                  static_cast<unsigned long>(otaRetryIntervalMs() / 1000UL));
    return;
  }
  otaCheckFailures = 0;
  if (!(response["update_available"] | false)) {
    otaAvailableWaitingIdle = false; otaCheckSucceeded = true; otaAvailableSince = 0;
    if (!otaBootReportPending) { otaClaimId[0] = '\0'; otaTargetId = 0; }
    Serial.printf("[OTA] NO_UPDATE %s\n", (const char*)(response["reason"] | ""));
    return;
  }
  otaCheckSucceeded = true;
  const char* model = response["hardware_model"] | "";
  if (strcmp(model, HW_MODEL) != 0) { otaEvent("OTA_FAILED", "OTA_WRONG_HARDWARE", model); return; }
  const char* type = response["artifact_type"] | "app";
  if (strcmp(type, "app") != 0) { otaEvent("OTA_FAILED", "OTA_ARTIFACT_TYPE_INVALID", type); return; }
  const char* profile = response["hardware_profile"] | "";
  if (HW_PROFILE[0] && profile[0] && strcmp(profile, HW_PROFILE) != 0) { otaEvent("OTA_FAILED", "OTA_PROFILE_MISMATCH", profile); return; }
  const long targetId = response["target_id"] | 0L;
  if (targetId != otaTargetId || !otaAvailableSince) otaAvailableSince = millis();
  otaTargetId = targetId;
  safeCopy(otaClaimId, sizeof(otaClaimId), response["claim_id"] | "");
  safeCopy(otaTargetProfile, sizeof(otaTargetProfile), profile);
  safeCopy(otaFirmwareId,sizeof(otaFirmwareId),response["firmware_id"] | "");
  safeCopy(otaTargetVersion,sizeof(otaTargetVersion),response["version"] | "");
  safeCopy(otaTargetBuild,sizeof(otaTargetBuild),response["build"] | "");
  safeCopy(otaDownloadUrl,sizeof(otaDownloadUrl),response["url"] | "");
  safeCopy(otaExpectedSha256,sizeof(otaExpectedSha256),response["sha256"] | "");
  otaExpectedSize = response["size"] | 0;
  otaForce = response["force"] | false;
  otaAllowDowngrade = response["allow_downgrade"] | false;
  otaAvailableWaitingIdle = true;
  Serial.printf("[OTA] AVAILABLE target=%ld version=%s force=%d\n", otaTargetId, otaTargetVersion, otaForce);
  performOtaUpdate();
}

// The poll owns its timestamps/result while the OTA reservation is held.
// Reconnect may consume the link-ready edge, but must not erase that result
// or queue a second immediate poll after the owner publishes completion.
static void noteOtaLinkReady() {
  bool reset = false;
  portENTER_CRITICAL(&otaSleepMux);
  if (rt.bound && rt.online && !otaLinkReady) {
    otaLinkReady = true;
    if (!otaSleepGate.ota) {
      lastOtaCheckAt = 0;
      otaCheckSucceeded = false;
      otaAvailableWaitingIdle = false;
      reset = true;
    }
  }
  portEXIT_CRITICAL(&otaSleepMux);
  if (reset) Serial.println("[OTA] LINK_READY immediate check scheduled");
}

static bool reserveOtaCheck() {
  bool reserved = false;
  portENTER_CRITICAL(&otaSleepMux);
  // Do not even read the owner's mutable poll state until it releases the gate.
  if (!otaSleepGate.ota) {
    const uint32_t interval = otaAvailableWaitingIdle || !otaCheckSucceeded ? otaRetryIntervalMs() : OTA_CHECK_INTERVAL_MS;
    if (!lastOtaCheckAt || millis() - lastOtaCheckAt >= interval) {
      reserved = otaSleepGate.beginOta();
      if (reserved) otaCheckTaskRunning = true;
    }
  }
  portEXIT_CRITICAL(&otaSleepMux);
  return reserved;
}

static void releaseOtaCheck() {
  portENTER_CRITICAL(&otaSleepMux);
  otaCheckTaskRunning = false;
  otaSleepGate.endOta();
  portEXIT_CRITICAL(&otaSleepMux);
}

static void otaCheckTask(void*) {
  checkForOta();
  releaseOtaCheck();
  vTaskDelete(nullptr);
}

static void scheduleOtaCheck() {
  if(safeDegradedMode)return;
  if(uiState!=UiState::READY||scannerFrameLength||ScannerSerial.available()>0||
     (lastUserActionAt&&millis()-lastUserActionAt<3000UL))return;
  // An HTTPS agent without a CA in the build can only fail (fail-closed).
  static bool otaDisabledLogged = false, otaUnconfiguredLogged = false;
  const char* base = otaAgentBase();
  if (!base[0]) {
    if (!otaUnconfiguredLogged) { Serial.println("[OTA] Chua co Deploy Agent URL cua instance -> cho MESFlow cau hinh."); otaUnconfiguredLogged = true; }
    return;
  }
  if (strlen(MESFLOW_ROOT_CA_PEM) == 0) {
    if (!otaDisabledLogged) { Serial.println("[OTA] TAT: ban build khong co CA -> khong kiem tra OTA."); otaDisabledLogged = true; }
    return;
  }
  if (otaCheckTaskRunning || !rt.bound || WiFi.status() != WL_CONNECTED || !rt.online) return;
  // Operator is in the recovery/maintenance menu (or holding *): a check would
  // hold the OTA reservation and make "Cài đặt Wi-Fi" wait.
  if (!mfsetup::otaCheckMayStart(setupPortalActive || setupEntryDeferred.active,
                                 recoveryMenuActive || recoveryInfoActive || maintenanceMode ||
                                     wifiSetupHoldActive || qrDiagScreen.active,
                                 lastUserActionAt ? millis() - lastUserActionAt : UINT32_MAX)) return;
  // One background TLS client at a time: never overlap the catalog task.
  if (catalogJobBusy()) return;
  if(!backgroundMemoryAllowed())return;
  if (!reserveOtaCheck()) return;
  // HTTPS + ArduinoJson parsing uses more stack than the normal UI task.
  if (xTaskCreatePinnedToCore(otaCheckTask, "mesflow-ota-check", 24576, nullptr, 1, nullptr, 0) != pdPASS) {
    releaseOtaCheck();
    Serial.println("[OTA] Cannot allocate OTA check task");
  }
}

// Main-task UI notice while installing (the OTA task never draws: SPI is
// owned by the UI loop).
static void otaUiTick() {
  static bool shown = false; static uint32_t lastDraw = 0;
  if (otaInstallInProgress && uiState == UiState::READY) {
    if (!shown || millis() - lastDraw > 5000UL) { drawFooter("ĐANG CẬP NHẬT PHẦN MỀM", ""); shown = true; lastDraw = millis(); }
  } else if (shown) {
    shown = false;
    if (uiState == UiState::READY) drawReady(0);
  }
}

// ============================================================
// Demo flow and Serial controls
// ============================================================
void printConfig() {
  Serial.println("\n---------------- DEMO CONFIG ----------------");
  Serial.printf("worker = %s\n", demoWorkerQr[0] ? demoWorkerQr : "<CHUA CAU HINH>");
  Serial.printf("op     = %s\n", demoOperationQr[0] ? demoOperationQr : "<CHUA CAU HINH>");
  Serial.printf("good   = %d\n", demoGoodQty);
  Serial.printf("defect = %d\n", demoDefectQty);
  Serial.println("---------------------------------------------\n");
}

void saveDemoConfig() {
  prefs.begin("mesflow", false);
  prefs.putString("workerQr", demoWorkerQr);
  prefs.putString("opQr", demoOperationQr);
  prefs.putInt("goodQty", demoGoodQty);
  prefs.putInt("defectQty", demoDefectQty);
  prefs.end();
  Serial.println("[CONFIG] Da luu vao NVS.");
}

void printHelp() {
  Serial.println("\n================ MESFLOW DEMO v0.7 =================");
  Serial.println("Dan QR that truc tiep vao Serial Monitor (Newline):");
  Serial.println("  WF|EMP|...       -> lookup worker va cap nhat man hinh ngay");
  Serial.println("  WF|OP|...        -> lookup operation va start session ngay");
  Serial.println("Hoac dung lenh:");
  Serial.println("  worker=<QR that>");
  Serial.println("  op=<QR that>");
  Serial.println("  opid=<operation id>   (tu tao WF|OP|<id>)");
  Serial.println("  good=12");
  Serial.println("  defect=1");
  Serial.println("  ok / finish      -> xac nhan ket thuc session");
  Serial.println("  show              xem cau hinh");
  Serial.println("  testw             test lookup worker");
  Serial.println("  testo             test lookup operation");
  Serial.println("  auto              chay day du cac man hinh + API that");
  Serial.println("  bind / heartbeat / reset / setup / help");
  Serial.println("=====================================================\n");
}

bool validateDemoConfig() {
  if (!demoWorkerQr[0]) {
    setError(0, "CHUA NHAP QR NHAN VIEN");
    Serial.println("Nhap: worker=WF|EMP|...");
    return false;
  }
  if (!demoOperationQr[0]) {
    setError(0, "CHUA NHAP QR OPERATION");
    Serial.println("Nhap: op=WF|OP|...  hoac opid=<operation id>");
    return false;
  }
  if (strncmp(demoWorkerQr, "WF|EMP|", 7) != 0) {
    setError(0, "QR WORKER SAI DINH DANG");
    return false;
  }
  if (strncmp(demoOperationQr, "WF|OP|", 6) != 0) {
    setError(0, "QR OP SAI DINH DANG");
    return false;
  }
  return true;
}

void autoFlow() {
  Serial.println("[AUTO] BAT DAU CHU KY DEMO DAY DU");
  if (!validateDemoConfig()) return;

  if (WiFi.status() != WL_CONNECTED && !connectWifi()) return;
  if (!rt.bound && !bindKiosk()) return;

  setUi(UiState::SIM_SCAN_WORKER);
  delay(AUTO_STEP_DELAY_MS);
  if (!lookupQr(demoWorkerQr, true)) return;
  delay(AUTO_STEP_DELAY_MS);

  if (rt.activeSessionId) {
    Serial.println("[AUTO] PHAT HIEN SESSION CU - DANG KET THUC");
    if (!finishSession()) return;
    delay(AUTO_STEP_DELAY_MS);
    clearRuntimeSelection();
    if (!lookupQr(demoWorkerQr, true)) return;
    if (rt.activeSessionId) {
      setError(409, "SESSION CU CHUA DONG");
      return;
    }
    delay(AUTO_STEP_DELAY_MS);
  }

  setUi(UiState::SIM_SCAN_OPERATION);
  delay(AUTO_STEP_DELAY_MS);
  if (!lookupQr(demoOperationQr, false)) return;
  delay(AUTO_STEP_DELAY_MS);

  if (!startSession()) {
    if (rt.lastHttpStatus == 409) {
      Serial.println("[AUTO] START BI 409 - LOOKUP WORKER DE KIEM TRA SESSION");
      delay(AUTO_STEP_DELAY_MS);
      if (lookupQr(demoWorkerQr, true) && rt.activeSessionId) {
        delay(AUTO_STEP_DELAY_MS);
        finishSession();
      }
    }
    return;
  }

  Serial.printf("[AUTO] DANG LAM %lu ms\n", (unsigned long)AUTO_WORK_TIME_MS);
  delay(AUTO_WORK_TIME_MS);

  setUi(UiState::SIM_SCAN_WORKER);
  delay(AUTO_STEP_DELAY_MS);
  if (!lookupQr(demoWorkerQr, true)) return;
  if (!rt.activeSessionId) {
    setError(404, "KHONG THAY SESSION MO");
    return;
  }
  delay(AUTO_STEP_DELAY_MS);

  setUi(UiState::INPUT_GOOD);
  delay(SIM_KEY_DELAY_MS * 2);
  setUi(UiState::INPUT_DEFECT);
  delay(SIM_KEY_DELAY_MS * 2);
  setUi(UiState::ASK_REWORK);
  delay(SIM_KEY_DELAY_MS * 2);
  setUi(UiState::INPUT_REWORK);
  delay(SIM_KEY_DELAY_MS * 2);
  setUi(UiState::CONFIRM_QTY);
  delay(AUTO_STEP_DELAY_MS);
  if (!finishSession()) return;
  Serial.println("[AUTO] CHU KY DEMO HOAN TAT");
  // Khong reset ngay tai day de nguoi dung con thay man hinh thanh cong.
  // loop() se tu dong dua kiosk ve man hinh quet the sau FINISH_SUCCESS_HOLD_MS.
}


void releaseKioskAfterStart() {
  emitActionEvent("RETURN_TO_READY", "UI_STATE", "SUCCESS");
  endSessionTrace();
  // Session remains open on the MESFlow server. This shared kiosk only
  // releases its local worker/operation selection so another worker can scan.
  clearRuntimeSelection();
  rt.lastHttpStatus = 0;
  rt.lastError[0] = '\0';
  Serial.println("[KIOSK] Session da bat dau - tra kiosk ve man hinh quet the.");
  setUi(UiState::READY);
}

void resetForNextWorker() {
  emitActionEvent("RETURN_TO_READY", "UI_STATE", "SUCCESS");
  endSessionTrace();
  // Chi xoa du lieu cua chu ky vua ket thuc.
  // Giu WiFi, kiosk token, station binding va cau hinh demo.
  clearRuntimeSelection();
  rt.lastHttpStatus = 0;
  rt.lastError[0] = '\0';
  Serial.println("[KIOSK] Session da ket thuc - san sang cho nhan vien tiep theo.");
  setUi(UiState::READY);
}


// ============================================================
// Console command framework v3.2.0
// Administrative commands are handled before QR/session blocking so that
// recovery commands remain available even while a transaction is pending.
// ============================================================
// Disabled until an operator has verified timer wake and the USB recovery path.
struct KioskSleepRecord { uint32_t magic; uint16_t start; uint16_t end; uint8_t enabled; uint8_t reserved[3]; };
static KioskSleepRecord kioskSleep{0x4b535031, 22*60, 6*60, 0, {0,0,0}};
static uint32_t kioskTimerWakes = 0;
static void recordTimerWake() {
  Preferences p; if (!p.begin("kiosk_sleep", false)) return;
  kioskTimerWakes=p.getUInt("timer_wakes",0);
  if (esp_sleep_get_wakeup_cause()==ESP_SLEEP_WAKEUP_TIMER) { ++kioskTimerWakes; p.putUInt("timer_wakes",kioskTimerWakes); }
  p.end();
}
static void loadKioskSleep() {
  Preferences p; KioskSleepRecord saved{};
  if (!p.begin("kiosk_sleep", true)) return;
  const bool ok = p.getBytesLength("config") == sizeof(saved) && p.getBytes("config", &saved, sizeof(saved)) == sizeof(saved); p.end();
  if (ok && saved.magic==0x4b535031 && saved.start<1440 && saved.end<1440 && saved.start!=saved.end && saved.enabled<=1) kioskSleep=saved;
}
static bool saveKioskSleep(const KioskSleepRecord& r) {
  Preferences p; if (!p.begin("kiosk_sleep", false)) return false;
  const bool ok = p.putBytes("config", &r, sizeof(r))==sizeof(r); p.end();
  if (ok) kioskSleep=r; return ok;
}
static bool kioskSleepBusy(bool allowQueuedTelemetry = false) {
  return uiState!=UiState::READY || hasPendingTransaction() || countPendingOfflineEvents()>0 || (!allowQueuedTelemetry && actionQueueCount()>0) ||
         rt.hasWorker || rt.hasOperation || rt.activeSessionId != 0 || openOpCount > 0 || scannerFrameLength > 0 ||
         otaInstallInProgress || otaCheckTaskRunning || otaAvailableSince || maintenanceMode || setupPortalActive ||
         keypadTestActive || keypadCalibrationRequested || keypadCalibrationInProgress || recoveryMenuActive || enrollmentPending ||
         catalogJobBusy();
}
static bool startKioskSleep(uint32_t seconds, bool allowQueuedTelemetry = false) {
#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  (void)seconds; (void)allowQueuedTelemetry;
  Serial.println("[KIOSK SLEEP] DISABLED: no verified JC backlight/sleep policy in compile-only profile.");
  return false;
#else
  if (!seconds || kioskSleepBusy(allowQueuedTelemetry)) {
    Serial.printf("[KIOSK SLEEP] REFUSED ui=%s pending=%d offline=%u action=%u worker=%d op=%d session=%d open=%u frame=%u ota=%d checking=%d available=%d maint=%d setup=%d diag=%d calibration=%d recovery=%d enroll=%d\n", stateName(uiState), int(hasPendingTransaction()), unsigned(countPendingOfflineEvents()), unsigned(actionQueueCount()), int(rt.hasWorker), int(rt.hasOperation), rt.activeSessionId, unsigned(openOpCount), unsigned(scannerFrameLength), int(otaInstallInProgress), int(otaCheckTaskRunning), int(otaAvailableSince!=0), int(maintenanceMode), int(setupPortalActive), int(keypadTestActive), int(keypadCalibrationRequested||keypadCalibrationInProgress), int(recoveryMenuActive), int(enrollmentPending));
    return false;
  }
  portENTER_CRITICAL(&otaSleepMux);
  const bool sleepReserved = otaSleepGate.beginSleep();
  portEXIT_CRITICAL(&otaSleepMux);
  if (!sleepReserved) { Serial.println("[KIOSK SLEEP] REFUSED OTA gate"); return false; }
  const esp_err_t e=esp_sleep_enable_timer_wakeup(uint64_t(seconds)*1000000ULL);
  if (e!=ESP_OK) { portENTER_CRITICAL(&otaSleepMux); otaSleepGate.endSleep(); portEXIT_CRITICAL(&otaSleepMux); Serial.printf("[KIOSK SLEEP] TIMER ERROR %d\n",int(e)); return false; }
  Serial.printf("[KIOSK SLEEP] START seconds=%lu scanner_power=UNCHANGED\n",(unsigned long)seconds);
  consoleFlushForHandoff(); digitalWrite(TFT_BL, LOW); delay(100); esp_deep_sleep_start();
  digitalWrite(TFT_BL, HIGH); portENTER_CRITICAL(&otaSleepMux); otaSleepGate.endSleep(); portEXIT_CRITICAL(&otaSleepMux); Serial.println("[KIOSK SLEEP] ERROR RETURNED"); return false;
#endif
}
static void serviceKioskSleep() {
  if (!kioskSleep.enabled || millis()<120000UL || kioskSleepBusy() ||
      (lastUserActionAt && millis()-lastUserActionAt<120000UL) ||
      (lastInputAtMs && millis()-lastInputAtMs<120000UL)) return;
  const time_t now=time(nullptr); struct tm local={};
  const bool valid=now>=1704067200 && localtime_r(&now,&local)!=nullptr;
  const uint32_t day=valid ? uint32_t(local.tm_hour)*3600+local.tm_min*60+local.tm_sec : 0;
  const uint32_t seconds=mfks::waitSeconds({true,kioskSleep.start,kioskSleep.end},valid,day);
  if (mfks::maySleep(true,valid,false,false) && seconds) startKioskSleep(seconds);
}

static void consolePrintStatus() {
  Serial.println("\n================ MESFLOW STATUS ================");
  Serial.printf("Firmware : %s\n", APP_VERSION);
  Serial.printf("Device   : %s (%s)\n", DEVICE_ID, DEVICE_NAME);
  Serial.printf("Station  : %s\n", STATION_CODE);
  Serial.printf("Server   : %s\n", SERVER_BASE);
  Serial.printf("WiFi     : %s\n", WiFi.status() == WL_CONNECTED ? "CONNECTED" : "DISCONNECTED");
  // SSID names only; a label without a person-entered password shows [NO PASS].
  Serial.printf("WiFi slots (active priority %d, schema %u):\n", wifiSlot + 1, mfwifi::SLOT_SCHEMA_VERSION);
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k)
    Serial.printf("  %d: %s%s\n", k + 1, wifiSsidBuf(k)[0] ? wifiSsidBuf(k) : (k ? "-" : "<NOT SET>"),
                  wifiSsidBuf(k)[0] && !wifiSlotUsable(k) ? " [NO PASS]" : "");
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("IP       : %s\n", WiFi.localIP().toString().c_str());
    Serial.printf("RSSI     : %d dBm\n", WiFi.RSSI());
  }
  Serial.printf("Bound    : %s\n", rt.bound ? "YES" : "NO");
  if (enrollmentPending) Serial.printf("Enroll   : PENDING code=%s\n", enrollmentCode);
  if (bindBlock != mfbind::Block::NONE) Serial.printf("BindBlock: %s\n", mfbind::name(bindBlock));
  Serial.printf("Token    : %s\n", rt.kioskToken[0] ? "STORED" : "EMPTY");
  Serial.printf("Pending  : %s\n", hasPendingTransaction() ? "YES" : "NO");
  Serial.printf("OfflineQ : %u\n", countPendingOfflineEvents());
  Serial.printf("Cache    : workers=%u operations=%u sessions=%u\n",
                workerCacheCount, operationCacheCount, offlineSessionCount);
  Serial.printf("LittleFS : %s\n", fsReady ? "READY" : "NOT READY");
  Serial.printf("Telemetry: count=%u state=%s reason=%s file=%s issue=%s record=%lu size=%lu expected=%lu written=%lu\n",
                actionQueueCount(), actionQueueHealthy ? "READY" : "PRESERVED",
                mfqueue::failureName(actionQueueDiagnostic.failure), mfqueue::fileName(actionQueueDiagnostic.file),
                mfqueue::fileIssueName(actionQueueDiagnostic.fileIssue),
                static_cast<unsigned long>(actionQueueDiagnostic.recordIndex),
                static_cast<unsigned long>(actionQueueDiagnostic.fileSize),
                static_cast<unsigned long>(actionQueueDiagnostic.expectedBytes),
                static_cast<unsigned long>(actionQueueDiagnostic.writtenBytes));
  Serial.printf("Scanner  : UART1 GPIO44 baud=%lu bytes=%lu\n", (unsigned long)scannerBaud, (unsigned long)scannerByteCount);
  Serial.printf("ScanWindow: %s %02u:%02u-%02u:%02u input=%s clock=%s power=UNCHANGED\n", scannerRest.enabled ? "ON" : "OFF", scannerRest.start / 60, scannerRest.start % 60, scannerRest.end / 60, scannerRest.end % 60, scannerSuppressed ? "SUPPRESSED" : "ACTIVE", scannerRestClockValid ? "VALID" : "UNAVAILABLE");
  Serial.printf("Keypad   : %s", !keypadAvailable ? "NOT FOUND" :
                (keypadMappingReady ? "READY" : "NEEDS CALIBRATION"));
  if (keypadAvailable) Serial.printf(" @ 0x%02X", keypadAddress);
  Serial.println();
  Serial.printf("Heap     : %u bytes free; largest=%u\n",
                static_cast<unsigned>(ESP.getFreeHeap()),
                static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
  Serial.printf("PSRAM    : %s total=%u free=%u buffers=%s\n",
                psramFound() ? "YES" : "NO",
                static_cast<unsigned>(ESP.getPsramSize()),
                static_cast<unsigned>(ESP.getFreePsram()),
                offlineBuffersReady ? "READY" : "DISABLED");
  Serial.printf("KioskTimerWakes: %lu\n",(unsigned long)kioskTimerWakes);
  Serial.printf("KioskSleep: %s %02u:%02u-%02u:%02u (GM65 power unchanged)\n",kioskSleep.enabled ? "ON" : "OFF",kioskSleep.start/60,kioskSleep.start%60,kioskSleep.end/60,kioskSleep.end%60);
  Serial.println("=================================================\n");
}

static void consolePrintHelp() {
  Serial.println("\n================ CONSOLE COMMANDS ================");
  Serial.println("help | ?                 : danh sach lenh");
  Serial.println("status                    : trang thai day du");
  Serial.println("config                    : xem cau hinh (khong hien password/token)");
  Serial.println("wifi-scan                 : quet cac WiFi 2.4 GHz quanh kiosk");
  Serial.println("wifi-set {json}           : luu primary va toi da hai fallback (USB)");
  Serial.println("wifi-set {\"slot\":N,...}  : nhap mat khau cho slot N=1..8 (giu SSID neu bo trong; open:true = mang mo)");
  Serial.println("wifi-kimex-set {json}     : 1 mat khau cho 4 WiFi Kimex (USB; dung tools/usb_wifi_group_install.py)");
  Serial.println("clear-token               : xoa kiosk token, giu WiFi/server");
  Serial.println("clear-config              : xoa WiFi/server/device/token, giu du lieu offline");
  Serial.println("clear-cache               : xoa worker/operation cache, giu queue/session");
  Serial.println("clear-offline             : xoa queue + offline sessions (CAN THAN)");
  Serial.println("factory-reset             : xoa config/runtime + LittleFS; GIU identity");
  Serial.println("keypad-calibrate          : hieu chinh lai keypad ngay, khong reboot");
  Serial.println("maintenance confirm       : vao bao tri (chi USB; READY, khong giao dich cho)");
  Serial.println("maintenance exit          : thoat bao tri (tu thoat sau 10 phut khong thao tac)");
  Serial.println("scanner-baud <baud>|auto  : saved fixed manual baud, or error-gated auto mode");
  Serial.println("scanner-probe             : do edge GPIO44 10 giay (USB maintenance/profile da xac minh)");
  Serial.println("restart | reboot          : khoi dong lai ESP32");
  Serial.println("bind                      : bind kiosk lai");
  Serial.println("heartbeat                 : gui heartbeat ngay");
  Serial.println("retry | dongbo            : thu dong bo pending transaction");
  Serial.println("reset | r                 : ve man hinh READY, khong xoa setting");
  Serial.println("==================================================\n");
}

static void clearNamespace(const char* name) {
  Preferences temp;
  temp.begin(name, false);
  temp.clear();
  temp.end();
}


// Clears every stored Wi-Fi password: primary empty (setup portal on boot),
// factory labels back in slots 3+ unprovisioned. Only Wi-Fi keys are written.
// Returns false if any NVS write failed: callers must not claim "cleared".
static bool resetWifiSlotsToFactoryLabels() {
  char ss[mfwifi::SLOT_COUNT][mfwifi::SSID_CAP] = {};
  char pp[mfwifi::SLOT_COUNT][mfwifi::PASS_CAP] = {};
  uint8_t provisioned = 0;
  mfwifi::freshDefaults(ss, pp, provisioned);
  // RAM snapshot: on any NVS failure the running kiosk keeps its old Wi-Fi
  // (round 9) instead of factory labels it never persisted.
  char oldSs[mfwifi::SLOT_COUNT][mfwifi::SSID_CAP], oldPp[mfwifi::SLOT_COUNT][mfwifi::PASS_CAP];
  const uint8_t oldMask = wifiProvisioned;
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) {
    strlcpy(oldSs[k], wifiSsidBuf(k), mfwifi::SSID_CAP);
    strlcpy(oldPp[k], wifiPassBuf(k), mfwifi::PASS_CAP);
  }
  auto restoreRam = [&]() {
    for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) {
      strlcpy(wifiSsidBuf(k), oldSs[k], mfwifi::SSID_CAP);
      strlcpy(wifiPassBuf(k), oldPp[k], mfwifi::PASS_CAP);
    }
    wifiProvisioned = oldMask;
  };
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) {
    strlcpy(wifiSsidBuf(k), ss[k], mfwifi::SSID_CAP);
    strlcpy(wifiPassBuf(k), pp[k], mfwifi::PASS_CAP);
  }
  wifiProvisioned = provisioned;
  Preferences temp;
  if (!temp.begin("mesflow_cfg", false)) { restoreRam(); return false; }
  // Bits being cleared go FIRST (then the erased credentials): a power loss
  // can never leave a provisioned bit over an erased password.
  bool ok = persistWifiMeta(temp);
  for (int8_t k = 0; ok && k < mfwifi::SLOT_COUNT; ++k) ok = persistWifiSlot(temp, k);
  temp.end();
  if (!ok) {
    restoreRam();  // RAM = previous config; NVS may be partly reset (mask cleared first, so never an open join)
    Serial.println("[WIFI] RESET FAILED: NVS write error; stored Wi-Fi may be partly reset, re-run");
  }
  return ok;
}

static void forceSetupOnNextBoot() {
  // An empty key must be stored. Merely removing it would make loadDeviceConfig()
  // fall back to the firmware's development SSID.
  resetWifiSlotsToFactoryLabels();
}

static void consoleClearWifi() {
  Serial.println("[CONSOLE] Dang xoa WiFi...");
  if (!resetWifiSlotsToFactoryLabels()) {
    Serial.println("[CONSOLE] XOA WIFI THAT BAI (NVS). Khong reboot; thu lai.");
    return;
  }
  Serial.println("[CONSOLE] Da xoa WiFi. Reboot vao Setup Portal.");
  delay(700);
  ESP.restart();
}

static void consoleClearToken() {
  Preferences temp;
  temp.begin("mesflow", false);
  temp.remove("token");
  temp.remove("token_srv");
  temp.end();
  rt.kioskToken[0] = '\0';
  rt.bound = false;
  Serial.println("[CONSOLE] Da xoa kiosk token. Dung 'bind' hoac reboot de bind lai.");
}

static void consoleClearConfig() {
  Serial.println("[CONSOLE] Dang xoa device config va token; giu LittleFS/offline queue...");
  clearNamespace("mesflow_cfg");
  clearNamespace("mesflow");
  forceSetupOnNextBoot();
  Serial.println("[CONSOLE] Hoan tat. Reboot vao Setup Portal.");
  delay(700);
  ESP.restart();
}

static void consoleClearCache() {
  if (!fsReady) {
    Serial.println("[CONSOLE] LittleFS chua san sang.");
    return;
  }
  bool a = LittleFS.remove(WORKER_CACHE_FILE);
  bool b = LittleFS.remove(OP_CACHE_FILE);
  workerCacheCount = 0;
  operationCacheCount = 0;
  Serial.printf("[CONSOLE] Cache da xoa (workers=%s, operations=%s).\n",
                a ? "OK" : "EMPTY", b ? "OK" : "EMPTY");
}

static void consoleClearOffline() {
  if (!fsReady) {
    Serial.println("[CONSOLE] LittleFS chua san sang.");
    return;
  }
  LittleFS.remove(SESSION_FILE);
  LittleFS.remove(EVENT_LOG_FILE);
  pendingOfflineCountCache=0;pendingOfflineCountCacheValid=true;offlineJournalHealthy=true;
  offlineSessionCount = 0;
  clearPendingTransaction();
  Serial.println("[CONSOLE] DA XOA queue va offline sessions. Du lieu chua sync khong the phuc hoi.");
}

static void consoleFactoryReset() {
  Serial.println("[CONSOLE] FACTORY RESET: xoa config/runtime/LittleFS; GIU mf_identity...");
  clearNamespace("mesflow_cfg");
  clearNamespace("mesflow");
  if (!LittleFS.begin(true)) {
    Serial.println("[CONSOLE] Khong mount duoc LittleFS de format.");
  } else if (!LittleFS.format()) {
    Serial.println("[CONSOLE] LittleFS format FAIL.");
  } else {
    Serial.println("[CONSOLE] LittleFS format OK.");
  }
  forceSetupOnNextBoot();
  Serial.println("[CONSOLE] Factory reset OK. Reboot vao Setup Portal...");
  consoleFlushForHandoff();
  delay(1000);
  ESP.restart();
}

// USB CDC serial only (see mesflow_maintenance_policy.h). Does not change any
// config, token, Wi-Fi, OTA state or the pending journal; it only opens the
// existing maintenance screen/page, which keeps all its own validation.
static void consoleEnterMaintenance() {
  const bool idle = uiState == UiState::READY || uiState == UiState::OFFLINE;
  const mfmt::EntryDecision d = mfmt::serialEntryDecision(
      maintenanceMode, idle && !recoveryMenuActive, hasPendingTransaction(), otaInstallInProgress,
      keypadCalibrationRequested || keypadCalibrationInProgress);
  if (d != mfmt::EntryDecision::ALLOW) {
    Serial.printf("[MAINT] Tu choi: %s (state=%s).\n", mfmt::entryDecisionName(d), stateName(uiState));
    return;
  }
  Serial.println("[MAINT] USB maintenance confirm: vao bao tri. Thoat: 'maintenance exit' hoac tu dong sau 10 phut.");
  enterMaintenanceMode(false);
}

static bool scannerProbeProfileSupported() {
  return strcmp(HW_PROFILE, "es3c28p-n16r8-m910-gm65uart1") == 0 ||
         strcmp(HW_PROFILE, "es3c28p-n16r8-m910-hugeapp-serial") == 0;
}

static inline bool scannerAbTelemetryIdle() {
  // Metadata only: no payload/line reads, queue rewrites or unbounded counting.
  if (!fsReady || !actionQueueHealthy || LittleFS.exists(ACTION_QUEUE_BAK_PATH) ||
      LittleFS.exists(ACTION_QUEUE_TMP_PATH)) return false;
  if (!LittleFS.exists(ACTION_QUEUE_PATH)) return true;
  File f=LittleFS.open(ACTION_QUEUE_PATH,"r");
  if (!f) return false;
  const bool empty=f.size()==0;
  f.close();
  return empty;
}

static bool scannerAbEligible(bool requireEmpty) {
#if MESFLOW_SCANNER_AB_DIAGNOSTIC && MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  const bool dev = strcmp(SERVER_BASE,"https://dev.mesflow.net")==0 ||
                   strcmp(SERVER_BASE,"https://dev.mesflow.net/")==0 ||
                   strcmp(SERVER_BASE,"http://dev.mesflow.net")==0 ||
                   strcmp(SERVER_BASE,"http://dev.mesflow.net/")==0;
  return dev && scannerProbeProfileSupported() && maintenanceMode &&
      uiState==UiState::READY && !enrollmentPending && !setupPortalActive &&
      !safeDegradedMode && !scannerSuppressed && !scannerRestBoundaryDiscarding &&
      !keypadTestActive && !keypadCalibrationRequested && !keypadCalibrationInProgress &&
      !recoveryMenuActive && !hasPendingTransaction() && !rt.hasWorker && !rt.hasOperation &&
      rt.activeSessionId==0 && openOpCount==0 && offlineJournalHealthy &&
      pendingOfflineCountCacheValid && pendingOfflineCountCache==0 &&
      !otaInstallInProgress && !otaCheckTaskRunning && !otaAvailableSince &&
      !pendingWebCommandReady && !deferredFinishReset && scannerAbTelemetryIdle() &&
      !scannerDispatchInProgress && !scannerAbDraining &&
      (!requireEmpty || (scannerFrameObservedBytes==0 && ScannerSerial.available()==0));
#else
  (void)requireEmpty;
  return false;
#endif
}

static void printScannerAbReport() {
  const auto& r=scannerAbCapture.report();
  Serial.printf("[SCANNER AB] reference=%s active=%u draining=%u status=%u bytes=%u high=%u bom=%u "
                "quiet_frames=%u quiet_prefix=%u quiet_kind=%u quiet_norm=%u quiet_overflow=%u "
                "current_frames=%u current_prefix=%u current_kind=%u current_norm=%u current_overflow=%u\n",
      mfscanab::REFERENCE,unsigned(scannerAbCapture.active()),unsigned(scannerAbDraining),unsigned(r.status),unsigned(r.bytes),
      unsigned(r.highBytes),unsigned(r.bom),unsigned(r.quiet.frames),unsigned(r.quiet.recognized),
      unsigned(r.quiet.kinds),unsigned(r.quiet.normalizedBytes),unsigned(r.quiet.overflows),
      unsigned(r.current.frames),unsigned(r.current.recognized),unsigned(r.current.kinds),
      unsigned(r.current.normalizedBytes),unsigned(r.current.overflows));
}

static void quarantineScannerAbTail() {
  clearScannerFrame();
  memset(scannerFrame,0,sizeof(scannerFrame));
  scannerAbDraining=true;
  scannerAbDrainAt=millis();
}

static bool serviceScannerAbCapture() {
  if (!scannerAbCapture.active()) scannerAbCapture.tick(millis(),false,true);
  if (scannerAbDraining) {
    // Scalar-only tail quarantine, also serviced inside maintenance. Never use
    // the normal rest buffer/Last Scan path, even after timeout or manual clear.
    for (unsigned i=0;i<128 && ScannerSerial.available()>0;++i) {
      if (ScannerSerial.read()>=0) scannerAbDrainAt=millis();
    }
    if (ScannerSerial.available()==0 && uint32_t(millis()-scannerAbDrainAt)>=50)
      scannerAbDraining=false;
    return true;
  }
  if (!scannerAbCapture.active()) return false;
  updateScannerRest();
  scannerAbCapture.tick(millis(),scannerAbEligible(false),ScannerSerial.available()==0);
  // One bounded foreground slice; no callbacks, network, NVS or business calls.
  for (unsigned i=0;i<128 && scannerAbCapture.active() && ScannerSerial.available()>0;++i) {
    const int raw=ScannerSerial.read();
    if (raw>=0) scannerAbCapture.byte(static_cast<uint8_t>(raw),millis());
  }
  scannerAbCapture.tick(millis(),scannerAbEligible(false),ScannerSerial.available()==0);
  if (!scannerAbCapture.active()) {
    quarantineScannerAbTail(); // expiry/abort cannot leak a queued suffix
    printScannerAbReport();
  }
  return true; // consumed this turn even when it completed/aborted
}

// Called ONLY by the physical USB CDC router, never remote/virtual scan input.
static void handleScannerAbCommand(const String& cmd) {
  if (cmd=="scanner-ab status") { printScannerAbReport(); return; }
  if (cmd=="scanner-ab clear") {
    if (scannerAbCapture.active()) quarantineScannerAbTail();
    scannerAbCapture.clear(); printScannerAbReport(); return;
  }
  if (cmd=="scanner-ab arm confirm") {
    updateScannerRest();
    const bool armed=scannerAbCapture.arm(millis(),scannerAbEligible(true));
    if (armed) memset(scannerFrame,0,sizeof(scannerFrame));
    Serial.printf("[SCANNER AB] armed=%u capture_only=1 timeout_ms=30000 reference=%s\n",
                  unsigned(armed),mfscanab::REFERENCE);
    return;
  }
  Serial.printf("[SCANNER AB] use arm confirm, status, or clear (USB DEV diagnostic only)\n");
}

static void runScannerProbe() {
#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  Serial.println("[SCANNER PROBE] DISABLED: compile-only profile has no verified scanner/UART pin map.");
  return;
#else
  const bool idle = uiState == UiState::READY || uiState == UiState::OFFLINE;
  const mfmt::ScannerProbeInputs in{
      maintenanceMode,
      idle,
      !rt.hasWorker && !rt.hasOperation && rt.activeSessionId == 0 && openOpCount == 0,
      !hasPendingTransaction() && countPendingOfflineEvents() == 0 && actionQueueCount() == 0,
      !otaInstallInProgress && !otaCheckTaskRunning && !otaAvailableSince,
      !setupPortalActive && !keypadTestActive && !keypadCalibrationRequested &&
          !keypadCalibrationInProgress && !recoveryMenuActive && !enrollmentPending &&
          !pendingWebCommandReady,
      scannerFrameLength == 0,
      scannerProbeProfileSupported(),
  };
  if (!mfmt::mayRunScannerProbe(in)) {
    Serial.println("[SCANNER PROBE] Tu choi: can USB maintenance, idle, queue trong va hardware profile da xac minh.");
    return;
  }

  // This diagnostic samples the already-configured RX pin only. It never
  // changes UART baud, NVS, Wi-Fi, identity, credentials, or scanner wiring.
  while (ScannerSerial.available() > 0) ScannerSerial.read();
  scannerFrameLength = 0;
  pinMode(SCANNER_RX_PIN, INPUT_PULLUP);
  int previous = digitalRead(SCANNER_RX_PIN);
  uint32_t previousEdgeUs = micros();
  uint32_t minimumPulseUs = UINT32_MAX;
  uint32_t edges = 0;
  uint32_t probeBytes = 0;
  uint32_t lastWatchdogMs = millis();
  const uint32_t startedMs = millis();
  Serial.println("[SCANNER PROBE] Quet ma trong 10 giay; chi ghi aggregate GPIO/UART.");
  while (static_cast<uint32_t>(millis() - startedMs) < 10000UL) {
    const int level = digitalRead(SCANNER_RX_PIN);
    if (level != previous) {
      const uint32_t nowUs = micros();
      const uint32_t interval = nowUs - previousEdgeUs;
      if (interval && interval < minimumPulseUs) minimumPulseUs = interval;
      previousEdgeUs = nowUs;
      previous = level;
      ++edges;
    }
    if (static_cast<uint32_t>(millis() - lastWatchdogMs) >= 100UL) {
      esp_task_wdt_reset();
      lastWatchdogMs = millis();
      delay(0);  // let Wi-Fi/IDF tasks run while the USB maintenance probe is active
    } else {
      delayMicroseconds(10);
    }
  }
  while (ScannerSerial.available() > 0) { ScannerSerial.read(); ++probeBytes; }
  scannerFrameLength = 0;
  const uint32_t estimatedBaud = minimumPulseUs != UINT32_MAX && minimumPulseUs
                                     ? 1000000UL / minimumPulseUs : 0;
  Serial.printf("[SCANNER PROBE] GPIO%u edges=%lu min_sample_us=%lu est_baud~%lu uart_baud=%lu bytes_uart=%lu\n",
                static_cast<unsigned>(SCANNER_RX_PIN), static_cast<unsigned long>(edges),
                static_cast<unsigned long>(minimumPulseUs == UINT32_MAX ? 0 : minimumPulseUs),
                static_cast<unsigned long>(estimatedBaud), static_cast<unsigned long>(scannerBaud),
                static_cast<unsigned long>(probeBytes));
#endif
}

static bool handleConsoleCommand(String line) {
  line.trim();
  String cmd = line;
  cmd.toLowerCase();
#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  if (cmd.startsWith("keypad") || cmd.startsWith("calibrate-keypad")) {
    Serial.println("[KEYPAD] DISABLED: JC peripheral wiring is unverified.");
    return true;
  }
  if (cmd == "touch-test" || cmd == "touch") {
    Serial.println("[TOUCH] DISABLED: JC peripheral wiring is unverified.");
    return true;
  }
#endif

  if (cmd == "help" || cmd == "?") { consolePrintHelp(); return true; }
  if (cmd == "status") { consolePrintStatus(); return true; }
  if (cmd == "config" || cmd == "show-config") {
    Serial.printf("[CONFIG] SSID=%s server=%s device=%s name=%s station=%s identity=%s token=%s\n",
                  WIFI_SSID[0] ? WIFI_SSID : "<NOT SET>", SERVER_BASE[0] ? SERVER_BASE : "<NOT SET>",
                  DEVICE_ID, DEVICE_NAME, STATION_CODE, DEVICE_UUID,
                  rt.kioskToken[0] ? "STORED" : "EMPTY");
    return true;
  }
  if (cmd == "wifi-scan") {
    const int16_t n = WiFi.scanNetworks(false, true);
    Serial.printf("[WIFI-SCAN] %d networks (2.4 GHz)\n", n);
    for (int16_t i = 0; i < n; ++i)
      Serial.printf("[WIFI-SCAN] %-32s RSSI %4ld ch %2ld%s\n", WiFi.SSID(i).c_str(),
                    static_cast<long>(WiFi.RSSI(i)), static_cast<long>(WiFi.channel(i)),
                    WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? " OPEN" : "");
    WiFi.scanDelete();
    return true;
  }
  // USB only (not in the LAN console). Input is logged as a byte count only.
  if (cmd.startsWith("wifi-kimex-set ")) {
    DynamicJsonDocument doc(256);
    if (deserializeJson(doc, line.substring(15))) { Serial.println("[WIFI-KIMEX] REFUSED: invalid JSON"); return true; }
    String pw = doc["password"] | "", error;
    const bool ok = setFactoryGroupPassword(pw, error);
    for (size_t i = 0; i < pw.length(); ++i) pw.setCharAt(i, '\0');
    if (ok) Serial.println("[WIFI-KIMEX] OK: 4 Kimex networks saved; reboot to apply.");
    else Serial.printf("[WIFI-KIMEX] REFUSED: %s\n", error.c_str());
    return true;
  }
  if (cmd.startsWith("wifi-set ")) {
    DynamicJsonDocument doc(512);
    if (deserializeJson(doc, line.substring(9))) { Serial.println("[WIFI-SET] Invalid JSON."); return true; }
    if (doc.containsKey("slot")) {
      String error;
      const int8_t k = wifiSlotIndexFromJson(doc["slot"].as<JsonVariantConst>());
      const bool ok = setWifiSlotFromRequest(k, doc.containsKey("ssid"), String(doc["ssid"] | ""),
                                             String(doc["password"] | ""), doc["open"] | false,
                                             doc["clear"] | false, error);
      if (ok) Serial.printf("[WIFI-SET] Saved slot %d=%s%s; reboot to apply.\n", k + 1,
                            wifiSsidBuf(k)[0] ? wifiSsidBuf(k) : "<empty>",
                            wifiSsidBuf(k)[0] && !wifiSlotUsable(k) ? " [NO PASS]" : "");
      else Serial.printf("[WIFI-SET] %s\n", error.c_str());
      return true;
    }
    String ssid = doc["ssid"] | "";
    String pass = doc["password"] | "";
    String ssid2 = doc.containsKey("fallback_ssid") ? String(doc["fallback_ssid"] | "") : String(wifiSsidBuf(1));
    String pass2 = doc.containsKey("fallback_ssid") ? String(doc["fallback_password"] | "") : String(wifiPassBuf(1));
    String ssid3 = doc.containsKey("fallback2_ssid") ? String(doc["fallback2_ssid"] | "") : String(wifiSsidBuf(2));
    String pass3 = doc.containsKey("fallback2_ssid") ? String(doc["fallback2_password"] | "") : String(wifiPassBuf(2));
    if (ssid.length() >= sizeof(WIFI_SSID) || pass.length() >= sizeof(WIFI_PASSWORD) ||
        ssid2.length() >= mfwifi::SSID_CAP || pass2.length() >= mfwifi::PASS_CAP ||
        ssid3.length() >= mfwifi::SSID_CAP || pass3.length() >= mfwifi::PASS_CAP) {
      Serial.println("[WIFI-SET] One or more network values are too long."); return true;
    }
    if (!SERVER_BASE[0]) { Serial.println("[WIFI-SET] Server URL is not configured; no values saved."); return true; }
    if (doc.containsKey("fallback_ssid")) {
      copyConfigValue(wifiSsidBuf(1), mfwifi::SSID_CAP, ssid2);
      copyConfigValue(wifiPassBuf(1), mfwifi::PASS_CAP, pass2);
    }
    if (doc.containsKey("fallback2_ssid")) {
      copyConfigValue(wifiSsidBuf(2), mfwifi::SSID_CAP, ssid3);
      copyConfigValue(wifiPassBuf(2), mfwifi::PASS_CAP, pass3);
    }
    copyConfigValue(WIFI_SSID, sizeof(WIFI_SSID), ssid);
    copyConfigValue(WIFI_PASSWORD, sizeof(WIFI_PASSWORD), pass);
    if (!saveDeviceConfig()) { Serial.println("[WIFI-SET] Config save failed."); return true; }
    Serial.printf("[WIFI-SET] Saved 1=%s 2=%s 3=%s; reboot to apply.\n", WIFI_SSID,
                  wifiSsidBuf(1)[0] ? wifiSsidBuf(1) : "<none>", wifiSsidBuf(2)[0] ? wifiSsidBuf(2) : "<none>");
    return true;
  }
  if (cmd == "restart" || cmd == "reboot") {
    Serial.println("[CONSOLE] Reboot..."); consoleFlushForHandoff(); delay(300); ESP.restart(); return true;
  }
  if (cmd == "clear-token" || cmd == "token-reset") { consoleClearToken(); return true; }
  if (cmd == "clear-config" || cmd == "reset-config") { consoleClearConfig(); return true; }
  if (cmd == "clear-cache") { consoleClearCache(); return true; }
  if (cmd == "clear-offline") { consoleClearOffline(); return true; }
  if (cmd == "factory-reset" || cmd == "factory-reset all") { consoleFactoryReset(); return true; }
  if (cmd == "keypad-calibrate" || cmd == "calibrate-keypad") {
    if (requestRuntimeKeypadCalibration("SERIAL")) {
      Serial.println("[KEYPAD] Da nhan lenh; bat dau hieu chinh ngay, khong reboot.");
    } else {
      Serial.println("[KEYPAD] Khong the hieu chinh luc nay. Dua kiosk ve READY va thu lai.");
    }
    return true;
  }
  if (cmd == "touch-test" || cmd == "touch") { setUi(UiState::TOUCH_TEST); Serial.println("Da mo test cam ung."); return true; }
  if (cmd == "recovery-menu") { openRecoveryMenu(); return true; }
  if (cmd == "scanner-probe") { runScannerProbe(); return true; }
  if (mfmt::isMaintenanceConfirm(cmd.c_str())) { consoleEnterMaintenance(); return true; }
  if (cmd == "maintenance") {
    Serial.println("[MAINT] Go chinh xac 'maintenance confirm' (chi qua USB) de vao bao tri.");
    return true;
  }
  if (cmd.startsWith("key ") && cmd.length() == 5) { handleKeypadKey(line.charAt(4)); return true; }
  if (cmd == "kiosk-sleep off") {
    KioskSleepRecord next=kioskSleep; next.enabled=0;
    Serial.println(saveKioskSleep(next) ? "[KIOSK SLEEP] DISABLED" : "[KIOSK SLEEP] NVS ERROR"); return true;
  }
  if (cmd.startsWith("kiosk-sleep on ")) {
    unsigned h1,m1,h2,m2; char extra;
    if (sscanf(cmd.c_str(),"kiosk-sleep on %u:%u %u:%u %c",&h1,&m1,&h2,&m2,&extra)!=4 || h1>23 || h2>23 || m1>59 || m2>59 || (h1==h2 && m1==m2)) { Serial.println("[KIOSK SLEEP] INVALID"); return true; }
    KioskSleepRecord next=kioskSleep; next.start=h1*60+m1; next.end=h2*60+m2; next.enabled=1;
    Serial.println(saveKioskSleep(next) ? "[KIOSK SLEEP] CONFIGURED" : "[KIOSK SLEEP] NVS ERROR"); return true;
  }
  if (cmd == "kiosk-sleep test 15") { startKioskSleep(15, true); return true; }
  if (cmd == "kiosk-sleep test 30") { startKioskSleep(30, true); return true; }
  if (cmd == "scanner-window off") {
    Preferences p; if (!p.begin("scanner_rest", false)) { Serial.println("[SCANNER WINDOW] NVS ERROR"); return true; }
    const bool ok = p.putBool("enabled", false) > 0; p.end();
    if (ok) { scannerRest.enabled = false; updateScannerRest(); }
    Serial.println(ok ? "[SCANNER WINDOW] DISABLED" : "[SCANNER WINDOW] NVS ERROR"); return true;
  }
  if (cmd.startsWith("scanner-window on ")) {
    unsigned h1,m1,h2,m2; char extra;
    if (sscanf(cmd.c_str(), "scanner-window on %u:%u %u:%u %c", &h1,&m1,&h2,&m2,&extra) != 4 || h1>23 || h2>23 || m1>59 || m2>59 || (h1==h2 && m1==m2)) { Serial.println("[SCANNER WINDOW] INVALID (use on HH:MM HH:MM)"); return true; }
    const unsigned start=h1*60+m1, end=h2*60+m2;
    Preferences p; if (!p.begin("scanner_rest", false)) { Serial.println("[SCANNER WINDOW] NVS ERROR"); return true; }
    const bool ok = p.putBool("enabled",false)>0 && p.putUInt("start",start)>0 && p.putUInt("end",end)>0 && p.putBool("enabled",true)>0; p.end();
    if (ok) { scannerRest = {true, static_cast<uint16_t>(start), static_cast<uint16_t>(end)}; updateScannerRest(); }
    else { scannerRest.enabled=false; updateScannerRest(); }
    Serial.println(ok ? "[SCANNER WINDOW] CONFIGURED" : "[SCANNER WINDOW] NVS ERROR: DISABLED"); return true;
  }
  if (cmd.startsWith("scanner-baud")) { Serial.print(cmd.length() > 13 ? applyScannerBaudCommand(cmd.substring(13)) : String("scanner-baud = ") + String(scannerBaud) + "\n"); return true; }
  if (cmd == "bind") { bindKiosk(); return true; }
  if (cmd == "heartbeat") { sendHeartbeat(); return true; }
  if (cmd == "retry" || cmd == "dongbo") {
    if (hasPendingTransaction()) syncPendingTransaction(true);
    else Serial.println("[CONSOLE] Khong co pending transaction.");
    return true;
  }
  if(cmd=="safe-mode status"){
    Serial.printf("[SAFE MODE] %s abnormal_streak=%u boot_count=%lu\n",safeDegradedMode?"ON":"OFF",(unsigned)abnormalBootStreak,(unsigned long)kioskBootCount);
    return true;
  }
  if(cmd=="safe-mode clear confirm"){
    if(!maintenanceMode){Serial.println("[SAFE MODE] REFUSED: USB maintenance required");return true;}
    Preferences p;if(!p.begin("mesflow",false)){Serial.println("[SAFE MODE] NVS unavailable; mode retained");return true;}
    const bool saved=p.putUChar("abn_boots",0)==sizeof(uint8_t);p.end();
    if(!saved){Serial.println("[SAFE MODE] cannot persist clear; mode retained");return true;}
    abnormalBootStreak=0;safeDegradedMode=false;safeModeReason[0]='\0';
    WiFi.mode(WIFI_STA);WiFi.setAutoReconnect(true);if(WIFI_SSID[0])wifiStartStation(WIFI_SSID,WIFI_PASSWORD);
    Serial.println("[SAFE MODE] cleared by maintenance; reconnect started; journal retained");
    return true;
  }
  if (cmd == "reset" || cmd == "r") {
    clearRuntimeSelection();
    demoGoodQty = 0;
    demoReworkQty = 0;
    demoDefectQty = 0;
    rt.lastError[0] = '\0';
    setUi(UiState::READY);
    return true;
  }
  return false;
}

static void recordLastScan(const uint8_t* bytes, size_t length, mfls::Source source,
                           mfls::Result result, size_t observedBytes = SIZE_MAX) {
  lastScan.summary = mfls::summarize(bytes, length, SCANNER_FRAME_MAX);
  lastScan.source = source;
  lastScan.result = result;
  lastScan.workflowOutcome.begin();
  lastScan.count++;
  lastScan.atMs = millis();
  lastScanPrivacyExpiredDisplayed = false;
  lastScan.lookupMs = 0;
  lastScan.elapsedMs = 0;
  lastScan.httpStatus = 0;
  const size_t shownBytes = observedBytes == SIZE_MAX ? length : observedBytes;
  lastScan.frameBytes = static_cast<uint16_t>(shownBytes > UINT16_MAX ? UINT16_MAX : shownBytes);
  inputEventCount++;
  refreshLastScanDisplay();
}

static mfls::Result classifyLastScanCompletion(int httpStatus, bool attempted,
                                                bool workflowAccepted) {
  if (safeDegradedMode) return mfls::Result::SAFE_MODE;
  return mfls::scanCompletionResult(httpStatus, attempted, workflowAccepted,
                                    uiState == UiState::ERROR_STATE);
}

struct LastScanCompletion {
  bool active = false;
  uint32_t startedAt = 0;
  uint32_t previousHttpGeneration = 0;
  bool ownsDispatchFlag = false;
  ~LastScanCompletion() {
    if (!active || !lastScan.count) return;
    const uint32_t now = millis();
    lastScan.elapsedMs = now - startedAt;
    const bool attempted = scannerHttpGeneration != previousHttpGeneration;
    lastScan.httpStatus = attempted ? rt.lastHttpStatus : 0;
    if (lastScan.result == mfls::Result::LOOKUP)
      lastScan.result = classifyLastScanCompletion(lastScan.httpStatus, attempted,
                                                   lastScan.workflowOutcome.accepted);
    refreshLastScanDisplay();
    if (ownsDispatchFlag) scannerDispatchInProgress = false;
  }
};

void handleSerialLine(String line) {
  // Snapshot the current caller before recording this scan changes Last Scan.
  const mfls::InputContext inputContext = mfls::captureInputContext(
      scannerDispatchInProgress, lastInputWasVirtual, lastInputWasKeypad,
      lastScan.source);
  line.trim();
  if (!line.length()) return;
  if (keypadTestActive) {
    Serial.println("[KEYPAD TEST] Bo qua scanner/scan gia lap trong che do test.");
    return;
  }
  if (line.startsWith("WF|EMP|") || isOperationQr(line.c_str())) {
    // Diagnostics are separate from accepted workflow input: unknown and
    // rest-window frames update Last Scan only, never the production idle timer.
    lastInputAtMs = millis();
  }
  LastScanCompletion completion;
  if (!scannerDispatchInProgress && inputContext.source != mfls::Source::KEYPAD) {
    scannerDispatchInProgress = true;
    completion.ownsDispatchFlag = true;
    recordLastScan(reinterpret_cast<const uint8_t*>(line.c_str()), line.length(), inputContext.source,
                   mfls::Result::LOOKUP);
    completion.active = true;
    completion.startedAt = lastScan.atMs;
    completion.previousHttpGeneration = scannerHttpGeneration;
  }
  if (line.startsWith("WF|EMP|") || isOperationQr(line.c_str())) {
    // recordLastScan above (or dispatchScannerFrame) has already summarized
    // this frame, so preview cannot inherit data from the previous scan.
    mfls::applyAcceptedInputMetadata(inputContext, lastScan.summary,
                                     lastInputWasVirtual, lastInputWasKeypad,
                                     lastInputPreview, sizeof(lastInputPreview));
  }

  // Console/admin commands are NOT handled here: this path also carries LAN
  // console `scan` payloads, GM65 frames and keypad digits. Only the USB CDC
  // reader (handleUsbConsoleLine) may run console commands.

  // Never trap the operator on an error page. Clear the transient error first;
  // an employee scan may immediately continue into the normal lookup flow.
  if (uiState == UiState::ERROR_STATE) {
    const bool employeeScan = line.startsWith("WF|EMP|");
    recoverUiFromStuck("INPUT_DISMISSED_ERROR", true);
    if (!employeeScan) return;
  }

  String pendingCmd = line;
  pendingCmd.toLowerCase();
  if (hasPendingTransaction()) {
    if (pendingCmd == "retry" || pendingCmd == "dongbo") {
      syncPendingTransaction(true);
    } else if (pendingCmd == "status") {
      Serial.printf("[JOURNAL] pending type=%u token=%s session=%ld DAT=%ld LOI=%ld\n",
                    pendingTx.type, pendingTx.token,
                    static_cast<long>(pendingTx.sessionId),
                    static_cast<long>(pendingTx.goodQty),
                    static_cast<long>(pendingTx.defectQty));
      setUi(UiState::SYNC_PENDING);
    } else {
      Serial.println("[KIOSK] Dang co giao dich chua dong bo; khong nhan thao tac moi.");
      emitActionEvent("INPUT_REJECTED", "USER_ERROR", "REJECTED", 0, 0,
                      "Dang co giao dich cho dong bo", "PENDING_TRANSACTION", "UNKNOWN");
      setUi(UiState::SYNC_PENDING);
    }
    return;
  }

  // A new employee QR may dismiss an acknowledged success screen early,
  // so the next worker does not have to wait for the full confirmation hold.
  // Release only local selection: durable START/FINISH events remain intact.
  if (line.startsWith("WF|EMP|")) {
    if (uiState == UiState::FINISH_SUCCESS) resetForNextWorker();
    else if (uiState == UiState::START_SUCCESS) releaseKioskAfterStart();
    beginSessionTrace();
    emitActionEvent("EMPLOYEE_SCANNED", "USER_ACTION", "RECEIVED");
    Serial.printf("[SCAN EMP] source=%s bytes=%u\n",
                  mfls::sourceName(lastScan.source), static_cast<unsigned>(line.length()));
    if (offlineMode || WiFi.status() != WL_CONNECTED || serverLinkState==ServerLinkState::UNREACHABLE || serverLinkState==ServerLinkState::WIFI_DOWN) {
      offlineMode = true;
      if (!mfls::recordWorkflowLookup(lastScan.workflowOutcome,
              [&]() { return offlineLookupWorker(line.c_str()); })) return;
    } else {
      if (!rt.bound && !bindKiosk()) {
        if (mfbind::scanAnsweredByBlockScreen(rt.bound, bindBlock)) {
          Serial.printf("[SCAN EMP] BLOCKED reason=%s; scan not processed\n", mfbind::name(bindBlock));
          setUi(UiState::READY);  // the READY screen now shows the block + admin instruction
        } else if (!enrollmentPending) {
          setError(rt.lastHttpStatus, "CHƯA KẾT NỐI ĐƯỢC MÁY CHỦ");
        } else {
          setUi(UiState::READY);  // enrollment code screen
        }
        return;
      }
      clearRuntimeSelection();
      // The lookup blocks loopTask (~2.5 s measured). Keys typed meanwhile are
      // captured by the keypad sampler and replayed only into this scan's
      // quantity screen (mesflow_lookup_key_buffer.h).
      const uint32_t keyGeneration = ++lookupKeyGeneration;
      const uint32_t lookupStartedAt = millis();
      const bool capturing = beginLookupKeyCapture(keyGeneration);
      const bool lookupOk = lookupQr(line.c_str(), true);   // fills openOps (server + unsynced local) and picks the screen
      endLookupKeyCapture(capturing);
      Serial.printf("[LOOKUP TIMING] employee lookup_ms=%lu ok=%d ui=%s\n",
                    static_cast<unsigned long>(millis() - lookupStartedAt), lookupOk ? 1 : 0,
                    stateName(uiState));
      applyLookupKeys(keyGeneration, lookupOk);
      if (!lookupOk) return;
      mfls::recordWorkflowOutcome(lastScan.workflowOutcome, true);
    }
    if (rt.activeSessionId != 0) {
      emitActionEvent("FINISH_REQUESTED", "USER_ACTION", "PENDING");
      Serial.println("[KIOSK] 1 viec dang mo -> nhap so dat.");
    } else {
      Serial.printf("[KIOSK] %u viec dang mo -> cho quet cong doan.\n", openOpCount);
    }
    return;
  }

  if (isOperationQr(line.c_str())) {
    emitActionEvent("OPERATION_SCANNED", "USER_ACTION", "RECEIVED");
    Serial.printf("[SCAN OP] source=%s bytes=%u\n",
                  mfls::sourceName(lastScan.source), static_cast<unsigned>(line.length()));
    if (!rt.hasWorker || !rt.workerQr[0]) {
      setError(0, "QUET THE TRUOC");
      emitActionEvent("OPERATION_REJECTED", "USER_ERROR", "REJECTED", 0, 0,
                      "Quet operation khi chua quet the nhan vien",
                      "WORKER_REQUIRED", "OPERATION_QR");
      return;
    }
    {
      const int open = findOpenOp(line.c_str());
      if (open >= 0) {   // an operation this employee already runs -> finish it
        selectOpenOp(open);
        mfls::recordWorkflowOutcome(lastScan.workflowOutcome, true);
        emitActionEvent("FINISH_REQUESTED", "USER_ACTION", "PENDING");
        Serial.printf("[MULTI-OP] chon viec dang mo: %s\n", rt.operationName);
        setUi(UiState::INPUT_GOOD);
        return;
      }
      if (openOpCount >= MAX_OPEN_OPS) {
        setError(0, "TOI DA 6 VIEC - CHOT BOT TRUOC");
        emitActionEvent("OPERATION_REJECTED", "USER_ERROR", "REJECTED", 0, 0,
                        "Qua so viec mo cung luc", "TOO_MANY_OPEN_OPS", "OPERATION_QR");
        return;
      }
      rt.activeSessionId = 0;   // starting ANOTHER operation; the open ones stay open
      rt.activeGroupId[0] = '\0';
    }

    const uint32_t now = millis();
    const bool recentAuthenticatedHeartbeat = lastHeartbeatTransportOk && lastHeartbeatSuccessAt &&
        now - lastHeartbeatSuccessAt <= 2UL * HEARTBEAT_MS;
    const bool businessSyncPending = hasPendingTransaction() || countPendingOfflineEvents() > 0;
    const mflink::OperationLookupInputs lookupInputs{
        WiFi.status() == WL_CONNECTED,
        rt.bound,
        safeDegradedMode,
        recentAuthenticatedHeartbeat,
        businessSyncPending,
        offlineMode,
        serverLinkState == ServerLinkState::UNREACHABLE,
        serverLinkState == ServerLinkState::WIFI_DOWN};
    if (mflink::shouldUseOfflineOperationLookup(lookupInputs)) {
      offlineMode = true;
      mfls::recordWorkflowLookup(lastScan.workflowOutcome,
              [&]() { return offlineLookupOperationAndStart(line.c_str()); });
      return;
    }

    const int selectedWorkerId = rt.workerId;
    char selectedWorkerQr[sizeof(rt.workerQr)];
    char selectedWorkerCode[sizeof(rt.workerCode)];
    char selectedWorkerName[sizeof(rt.workerName)];
    safeCopy(selectedWorkerQr, sizeof(selectedWorkerQr), rt.workerQr);
    safeCopy(selectedWorkerCode, sizeof(selectedWorkerCode), rt.workerCode);
    safeCopy(selectedWorkerName, sizeof(selectedWorkerName), rt.workerName);

    if (!lookupQr(line.c_str(), false)) {
      rt.workerId = selectedWorkerId;
      rt.hasWorker = true;
      safeCopy(rt.workerQr, sizeof(rt.workerQr), selectedWorkerQr);
      safeCopy(rt.workerCode, sizeof(rt.workerCode), selectedWorkerCode);
      safeCopy(rt.workerName, sizeof(rt.workerName), selectedWorkerName);
      return;
    }
    // Chi giu rat ngan de man hinh xac nhan ma, sau do START ngay.
    // Man hinh START_SUCCESS se giu tinh 10 giay roi tu ve QUET THE.
    delay(OP_REVIEW_HOLD_MS);
    if (!startSession()) {
      rt.workerId = selectedWorkerId;
      rt.hasWorker = true;
      safeCopy(rt.workerQr, sizeof(rt.workerQr), selectedWorkerQr);
      safeCopy(rt.workerCode, sizeof(rt.workerCode), selectedWorkerCode);
      safeCopy(rt.workerName, sizeof(rt.workerName), selectedWorkerName);
      return;
    }
    mfls::recordWorkflowOutcome(lastScan.workflowOutcome, true);
    return;
  }

  // Nhap so truc tiep, khong can good= / defect=.
  bool allDigits = true;
  for (size_t i = 0; i < line.length(); ++i) {
    if (!isDigit(line[i])) { allDigits = false; break; }
  }

  if (allDigits) {
    long number = line.toInt();
    if (number < 0) number = 0;
    if (number > 999999) {
      number = 999999;
      emitActionEvent("QUANTITY_ADJUSTED", "USER_ERROR", "CLAMPED", 0, 0,
                      "So luong vuot gioi han, da gioi han ve 999999",
                      "QUANTITY_TOO_LARGE", "NUMERIC_INPUT");
    }

    if (uiState == UiState::INPUT_GOOD) {
      demoGoodQty = static_cast<int>(number);
      Serial.printf("[QTY] Dat = %d\n", demoGoodQty);
      setUi(UiState::INPUT_DEFECT);
      return;
    }
    if (uiState == UiState::INPUT_DEFECT) {
      demoDefectQty = static_cast<int>(number);
      Serial.printf("[QTY] Tong loi = %d\n", demoDefectQty);
      if (demoDefectQty == 0) {
        demoReworkQty = 0;
        setUi(UiState::CONFIRM_QTY);
      } else {
        setUi(UiState::ASK_REWORK);
      }
      return;
    }
    if (uiState == UiState::ASK_REWORK) {
      if (line == "1") {                       // CO loi sua duoc -> nhap so
        demoReworkQty = 0;
        setUi(UiState::INPUT_REWORK);
      } else if (line == "2" || line == "0") { // KHONG (keypad: '#')
        demoReworkQty = 0;
        setUi(UiState::CONFIRM_QTY);
      } else {
        Serial.println("[QTY] ASK_REWORK: 1 = CO, 2 = KHONG (keypad: #).");
      }
      return;
    }
    if (uiState == UiState::INPUT_REWORK) {
      demoReworkQty = static_cast<int>(number);
      Serial.printf("[QTY] Loi sua duoc = %d\n", demoReworkQty);
      if (demoReworkQty <= 0 || demoReworkQty > demoDefectQty) {
        Serial.printf("[QTY] REJECT rework=%d defect=%d\n", demoReworkQty, demoDefectQty);
        drawSimple("SỐ LƯỢNG CHƯA ĐÚNG", "LỖI SỬA ĐƯỢC",
                   demoReworkQty <= 0 ? "NHẬP SỐ LỚN HƠN 0" : "KHÔNG LỚN HƠN LỖI TỔNG",
                   "THỬ LẠI", C_ERR);
        delay(1800);
        setUi(UiState::INPUT_REWORK);
        return;
      }
      setUi(UiState::CONFIRM_QTY);
      return;
    }
    if (uiState == UiState::CONFIRM_QTY) {
      if (line == "1") {
        if (rt.activeSessionId < 0) offlineFinishSession();
        else finishSession();
        return;
      }
      if (line == "2") {
        setUi(demoReworkQty > 0 ? UiState::INPUT_REWORK : UiState::INPUT_DEFECT);
        return;
      }
      setError(0, "CHON 1 HOAC 2");
      emitActionEvent("QUANTITY_CONFIRM_REJECTED", "USER_ERROR", "REJECTED", 0, 0,
                      "Lua chon xac nhan khong hop le",
                      "CONFIRM_OPTION_INVALID", "NUMERIC_INPUT");
      return;
    }

    if (uiState == UiState::FINISH_RETRY) {
      if (line == "1") syncPendingTransaction(true);
      else if (line == "2") setUi(UiState::CONFIRM_QTY);
      return;
    }

    emitActionEvent("INPUT_REJECTED", "USER_ERROR", "REJECTED", 0, 0,
                    "Nhap so khi kiosk khong o man hinh nhap so luong",
                    "QUANTITY_NOT_EXPECTED", "NUMERIC_INPUT");
    setError(0, "CHUA DEN BUOC NHAP SO");
    return;
  }

  String cmd = line;
  cmd.toLowerCase();
  const char* inputType = line.startsWith("WF|") ? "QR_UNKNOWN" : "UNKNOWN";
  emitActionEvent("INPUT_REJECTED", "USER_ERROR", "REJECTED", 0, 0,
                  "Du lieu quet/nhap khong dung dinh dang hoac khong dung buoc",
                  line.startsWith("WF|") ? "QR_FORMAT_UNSUPPORTED" : "INPUT_UNRECOGNIZED",
                  inputType);
  setError(0, line.startsWith("WF|") ? "QR KHONG HO TRO" : "DU LIEU KHONG HOP LE");
  Serial.printf("[BO QUA] source=%s bytes=%u\n",
                mfls::sourceName(lastScan.source), static_cast<unsigned>(line.length()));
}

// USB CDC serial line: console administration first, then normal input.
static void handleUsbConsoleLine(String line) {
  line.trim();
  if (!line.length()) return;
  String cmd = line;
  cmd.toLowerCase();
  if (cmd == "usb-provision-hello") { handleUsbProvisionHello(); return; }
  if (cmd == "scanner-ab" || cmd.startsWith("scanner-ab ")) {
    handleScannerAbCommand(cmd);
    return;
  }
  if (maintenanceMode) {
    if (!mfmt::allowedDuringMaintenance(cmd.c_str())) {
      Serial.println("[MAINT] USB command is not allowed in maintenance mode.");
      return;
    }
    if (cmd == "maintenance exit") { exitMaintenanceMode(); return; }
    if (cmd.startsWith("usb-provision-proof ")) {
      String challenge=cmd.substring(strlen("usb-provision-proof ")); challenge.trim();
      handleUsbProvisionProof(challenge); lastMaintenanceActivityAt=millis(); return;
    }
    if (cmd.startsWith("usb-provision-commit ")) {
      String requestedId=line.substring(strlen("usb-provision-commit ")); requestedId.trim();
      handleUsbProvisionCommit(requestedId); lastMaintenanceActivityAt=millis(); return;
    }
    if (cmd.startsWith("usb-provision-config ")) {
      String encoded=line.substring(strlen("usb-provision-config ")); encoded.trim();
      handleUsbProvisionConfig(encoded); lastMaintenanceActivityAt=millis(); return;
    }
    lastMaintenanceActivityAt = millis();
  }
  // Never let recognized keypad-test commands fall through into
  // handleSerialLine(), which is the production scanner/business input path.
  switch (mfusb::classifyKeypadCommand(cmd.c_str())) {
    case mfusb::KeypadCommand::TEST_CONFIRM:
#if MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
      Serial.println(startKeypadTestMode()
          ? "[KEYPAD TEST] Started; no MES transaction is generated."
          : "[KEYPAD TEST] Refused: require READY, keypad present and no pending transaction.");
#else
      Serial.println("[KEYPAD TEST] Disabled for this unverified product profile.");
#endif
      return;
    case mfusb::KeypadCommand::TEST_STOP:
#if MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
      stopKeypadTestMode();
      Serial.println("[KEYPAD TEST] Stopped; returned to READY.");
#else
      Serial.println("[KEYPAD TEST] Disabled for this unverified product profile.");
#endif
      return;
    case mfusb::KeypadCommand::TEST_NEXT:
#if MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
      if (keypadTestActive) {
        keypadTestPage = (keypadTestPage + 1) % 4;
        drawKeypadTestMode();
        Serial.println("[KEYPAD TEST] Page changed.");
      } else Serial.println("[KEYPAD TEST] Not active.");
#else
      Serial.println("[KEYPAD TEST] Disabled for this unverified product profile.");
#endif
      return;
    case mfusb::KeypadCommand::TEST_GRID:
#if MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
      if (!startKeypadGridTest("USB"))
        Serial.println("[KEYPAD GRID] Refused: require READY, calibrated keypad and no pending transaction.");
#else
      Serial.println("[KEYPAD TEST] Disabled for this unverified product profile.");
#endif
      return;
    case mfusb::KeypadCommand::REJECT_DIAGNOSTIC:
      Serial.println("[USB] Unsupported keypad diagnostic command; input was not sent to scanner/business handling.");
      return;
    case mfusb::KeypadCommand::NOT_KEYPAD_COMMAND:
      break;
  }
  if (handleConsoleCommand(line)) { lastInputAtMs = millis(); return; }
  handleSerialLine(line);
}

void readSerialCommands() {
  static String line;
  static uint32_t lastCharAt = 0;

  while (Serial.available() > 0) {
    char c = static_cast<char>(Serial.read());
    lastCharAt = millis();

    // Chap nhan ca New Line, Carriage Return va Both NL & CR.
    if (c == '\r' || c == '\n') {
      if (line.length() > 0) {
        String lowerLine=line; lowerLine.toLowerCase();
        if (lowerLine.startsWith("usb-provision-config ")) Serial.println("[SERIAL RX] usb-provision-config [redacted]");
        else if (lowerLine.startsWith("usb-provision-proof ")) Serial.println("[SERIAL RX] usb-provision-proof [redacted]");
        else if (lowerLine.startsWith("usb-provision-commit ")) Serial.println("[SERIAL RX] usb-provision-commit [redacted]");
    else Serial.printf("[SERIAL RX] input received; bytes=%u\n", static_cast<unsigned>(line.length()));
        lastInputWasVirtual = false;
        lastInputWasKeypad = false;
        handleUsbConsoleLine(line);
        line = "";
      }
      continue;
    }

    if (line.length() < 900) line += c;
  }

  // Ke ca Serial Monitor dang de "No line ending", van xu ly sau 350 ms.
  if (line.length() > 0 && millis() - lastCharAt >= 350) {
    String lowerLine=line; lowerLine.toLowerCase();
    if (lowerLine.startsWith("usb-provision-config ")) Serial.println("[SERIAL RX/TIMEOUT] usb-provision-config [redacted]");
    else if (lowerLine.startsWith("usb-provision-proof ")) Serial.println("[SERIAL RX/TIMEOUT] usb-provision-proof [redacted]");
    else if (lowerLine.startsWith("usb-provision-commit ")) Serial.println("[SERIAL RX/TIMEOUT] usb-provision-commit [redacted]");
    else Serial.printf("[SERIAL RX/TIMEOUT] input received; bytes=%u\n", static_cast<unsigned>(line.length()));
    lastInputWasVirtual = false;
    lastInputWasKeypad = false;
    handleUsbConsoleLine(line);
    line = "";
  }
}

static mfuart::Conditions scannerRecoveryConditions() {
  // Use cached business-queue state: never scan a journal in this bounded path.
  // Unknown/damaged queue state is not an idle recovery point.
  return {
      MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS && scannerProbeProfileSupported(),
      scannerSuppressed,
      maintenanceMode || setupPortalActive || keypadTestActive ||
          keypadCalibrationRequested || keypadCalibrationInProgress || recoveryMenuActive,
      safeDegradedMode,
      uiState != UiState::READY || hasPendingTransaction() || rt.hasWorker || rt.hasOperation ||
          rt.activeSessionId != 0 || openOpCount > 0 || !offlineJournalHealthy ||
          !pendingOfflineCountCacheValid || pendingOfflineCountCache > 0 ||
          otaInstallInProgress || otaCheckTaskRunning || scannerDispatchInProgress,
      scannerFrameObservedBytes > 0 || ScannerSerial.available() > 0,
  };
}

static bool scannerBaudChangeAllowed() {
  const mfuart::Conditions in = scannerRecoveryConditions();
  return in.permitted() && !in.inputBusy;
}

static void observeScannerUartErrors() {
  mfuart::ErrorBatch batch;
  portENTER_CRITICAL(&scannerUartMux);
  batch = scannerUartMailbox;
  scannerUartMailbox = {};
  portEXIT_CRITICAL(&scannerUartMux);
  const mfuart::Conditions in = scannerRecoveryConditions();
  scannerUartPolicy.observe(batch, in.inputBusy, in);
}

static void recoverScannerUartIfNeeded() {
  // Called only after the foreground reader has dispatched/discarded frames.
  observeScannerUartErrors();
  const mfuart::Action action = scannerUartPolicy.poll(millis(), scannerRecoveryConditions());
  if (action == mfuart::Action::NONE) return;
  const uint32_t previous = scannerBaud;
  const uint32_t next = action == mfuart::Action::NEXT_BAUD ? mfuart::nextBaud(previous) : previous;
  reattachScanner(next);
  Serial.printf("[SCANNER UART] recovery=%s baud=%lu->%lu evidence=REPEATED_ERRORS cause=UNPROVEN\n",
                action == mfuart::Action::NEXT_BAUD ? "AUTO_NEXT" : "RESTART_SAME",
                static_cast<unsigned long>(previous), static_cast<unsigned long>(next));
}

static void clearScannerFrame() {
  scannerFrameLength = 0;
  scannerFrameObservedBytes = 0;
  scannerFrameOverflow = false;
  scannerFrameGated = false;
}

static void finishSuppressedScannerFrame(const char* reason) {
  if (!scannerFrameObservedBytes) return;
  scannerFrameCount++;
  if (qrDiagScreen.active) {
    // Scanner test (recovery menu 8) is display-only, so the rest window does
    // not apply: record the masked diagnostic entry exactly like the active
    // path's DIAG_ONLY branch. No lookup, workflow or production call.
    const mfqrdiag::Entry diag = mfqrdiag::inspect(scannerFrame, scannerFrameLength, scannerFrameObservedBytes,
                                                   scannerFrameOverflow, reason, millis());
    const uint32_t seq = qrDiagRing.record(diag);
    Serial.printf("[QR DIAG] seq=%lu bytes=%u data=%u valid=%s qr=%s rest=1\n",
                  static_cast<unsigned long>(seq), static_cast<unsigned>(diag.bytes),
                  static_cast<unsigned>(diag.dataBytes), mfqrdiag::validityName(diag.validity), diag.masked);
    qrDiagRing.finish(seq, "DIAG_ONLY", 0, 0, true);
    qrDiagScreen.age = 0;
    qrDiagScreen.lastActivity = millis();
    drawQrDiagScreen();
    clearScannerFrame();
    return;
  }
  const mfls::Result result = scannerFrameOverflow ? mfls::Result::FRAME_ERROR : mfls::Result::REST;
  recordLastScan(scannerFrame, scannerFrameLength, mfls::Source::UART, result,
                 scannerFrameObservedBytes);
  const uint32_t room = UINT32_MAX - scannerSuppressedByteCount;
  scannerSuppressedByteCount += scannerFrameObservedBytes > room ? room : scannerFrameObservedBytes;
  Serial.printf("[SCANNER FRAME] source=UART result=%s bytes=%lu reason=%s rest=1\n",
                mfls::resultName(result), static_cast<unsigned long>(scannerFrameObservedBytes), reason);
  clearScannerFrame();
}

// Attaches the workflow outcome to the frame's diagnostic entry on every
// return path (runs after LastScanCompletion resolved result/HTTP).
struct QrDiagFinish {
  uint32_t seq;
  ~QrDiagFinish() {
    qrDiagRing.finish(seq, mfls::resultName(lastScan.result), lastScan.httpStatus, lastScan.lookupMs, false);
    if (qrDiagScreen.active) drawQrDiagScreen();
  }
};

// Single-flight scan admission (mesflow_scan_admission.h): one business
// transaction per accepted GM65 frame; everything seen while BUSY/cooling is
// dropped silently. Same thread as readScannerCommands() (loop task only).
static mfadmit::Gate scanAdmission;

// Discard the GM65 backlog that queued while loop() was blocked by the
// transaction, including any partial frame. Bounded like reattachScanner().
static void drainScannerBacklog() {
  uint32_t drained = 0;
  while (drained < mfadmit::DRAIN_MAX_BYTES && ScannerSerial.available() > 0) {
    if (ScannerSerial.read() < 0) break;
    ++drained;
  }
  if (drained)
    Serial.printf("[SCANNER FRAME] source=UART result=BUSY_DRAIN bytes=%lu\n",
                  static_cast<unsigned long>(drained));
}

// Releases the admission on every return path of the dispatch branch.
struct ScanAdmissionRelease {
  ~ScanAdmissionRelease() {
    drainScannerBacklog();
    scanAdmission.release(millis());
  }
};

void dispatchScannerFrame(const char* reason) {
  if (!scannerFrameObservedBytes) return;
  scannerFrameCount++;
  {
    const mfqrdiag::Entry diag = mfqrdiag::inspect(scannerFrame, scannerFrameLength, scannerFrameObservedBytes,
                                                   scannerFrameOverflow, reason, millis());
    const uint32_t seq = qrDiagRing.record(diag);
    Serial.printf("[QR DIAG] seq=%lu bytes=%u data=%u cr=%d lf=%d utf8=%u ctrl=%u trunc=%d valid=%s qr=%s\n",
                  static_cast<unsigned long>(seq), static_cast<unsigned>(diag.bytes),
                  static_cast<unsigned>(diag.dataBytes), diag.cr ? 1 : 0, diag.lf ? 1 : 0,
                  static_cast<unsigned>(diag.nonAscii), static_cast<unsigned>(diag.controls),
                  diag.truncated ? 1 : 0, mfqrdiag::validityName(diag.validity), diag.masked);
    if (qrDiagScreen.active) {
      // Diagnostic capture only: no lookup, no workflow, no production call.
      qrDiagRing.finish(seq, "DIAG_ONLY", 0, 0, true);
      qrDiagScreen.age = 0;
      qrDiagScreen.lastActivity = millis();
      drawQrDiagScreen();
      clearScannerFrame();
      return;
    }
    qrDiagFinishSeq = seq;
    if (scannerFrameGated || scanAdmission.blocked(millis())) {
      // BUSY/cooldown: drop silently. No Last Scan/LCD write, no queue, no
      // replay; a valid frame still proves the receiver baud.
      if (scanAdmission.dropped < UINT32_MAX) ++scanAdmission.dropped;
      if (diag.validity == mfqrdiag::Validity::OK) noteScannerFrameValid();
      qrDiagRing.finish(seq, "BUSY_DROP", 0, 0, false);
      Serial.printf("[SCANNER FRAME] source=UART result=BUSY_DROP bytes=%lu reason=%s\n",
                    static_cast<unsigned long>(scannerFrameObservedBytes), reason);
      clearScannerFrame();
      return;
    }
  }
  QrDiagFinish qrDiagFinish{qrDiagFinishSeq};
  if (scannerFrameOverflow) {
    recordLastScan(scannerFrame, scannerFrameLength, mfls::Source::UART,
                   mfls::Result::FRAME_ERROR, scannerFrameObservedBytes);
    Serial.printf("[SCANNER FRAME] source=UART result=FRAME_ERROR bytes=%lu reason=%s\n",
                  static_cast<unsigned long>(scannerFrameObservedBytes), reason);
    clearScannerFrame();
    return;  // never dispatch a truncated QR prefix
  }

  // Snapshot safe metadata before filtering NUL/control bytes, classifying QR,
  // checking the worker guard, or starting any network operation.
  recordLastScan(scannerFrame, scannerFrameLength, mfls::Source::UART,
                 safeDegradedMode ? mfls::Result::SAFE_MODE : mfls::Result::LOOKUP,
                 scannerFrameObservedBytes);
  if (safeDegradedMode) {
    drawSimple("SAFE MODE", "Kiem tra he thong", "Hang doi duoc giu", "USB maintenance de phuc hoi", C_WARN);
    clearScannerFrame();
    return;
  }

  char decoded[SCANNER_FRAME_MAX + 1] = {0};
  size_t decodedLength = 0;
  for (size_t i = 0; i < scannerFrameLength; ++i) {
    const uint8_t value = scannerFrame[i];
    if (mfqr::isDataByte(value) && decodedLength < SCANNER_FRAME_MAX)
      decoded[decodedLength++] = static_cast<char>(value);
  }
  decoded[decodedLength] = '\0';
  String scannerText(decoded);
  scannerText.trim();
  const uint32_t nowMs = millis();
  const bool mesflowQr = mfqr::isMesflowQr(scannerText.c_str());
  if (mesflowQr) noteScannerFrameValid();

  // Keep only a bounded fingerprint for duplicate suppression; never retain a
  // full worker/operation payload in a global String.
  uint64_t fingerprint = UINT64_C(14695981039346656037);
  for (size_t i = 0; i < scannerText.length(); ++i) {
    fingerprint ^= static_cast<uint8_t>(scannerText[i]);
    fingerprint *= UINT64_C(1099511628211);
  }
  static uint64_t lastFingerprint = 0;
  static uint32_t lastDispatchedScanAt = 0;
  static bool hasFingerprint = false;
  if (mesflowQr && hasFingerprint && lastFingerprint == fingerprint &&
      nowMs - lastDispatchedScanAt <= 3000UL) {
    lastScan.result = mfls::Result::DUPLICATE;
    Serial.printf("[SCANNER FRAME] source=UART result=DUPLICATE bytes=%u\n",
                  static_cast<unsigned>(scannerFrameObservedBytes));
    refreshLastScanDisplay();
    clearScannerFrame();
    return;
  }
  if (mesflowQr) {
    lastFingerprint = fingerprint;
    lastDispatchedScanAt = nowMs;
    hasFingerprint = true;
  }

  const bool employee = scannerText.startsWith("WF|EMP|");
  const bool operation = isOperationQr(scannerText.c_str());
  const bool acceptedFormat = employee || operation;
  if (otaInstallInProgress && acceptedFormat) {
    lastScan.result = mfls::Result::REJECTED;
    otaScanRefusedAt = millis();
  } else if (acceptedFormat) {
    scanAdmission.tryAcquire(millis());
    ScanAdmissionRelease admissionRelease;
    lastInputWasVirtual = false;
    lastInputWasKeypad = false;
    scannerDispatchInProgress = true;
    LastScanCompletion completion;
    completion.active = true;
    completion.startedAt = millis();
    completion.previousHttpGeneration = scannerHttpGeneration;
    handleSerialLine(scannerText);
    scannerDispatchInProgress = false;
  } else {
    lastScan.result = mfls::Result::UNKNOWN;
    refreshLastScanDisplay();
  }

  Serial.printf("[SCANNER FRAME] source=UART type=%s result=%s bytes=%lu reason=%s\n",
                mfls::kindName(lastScan.summary.kind), mfls::resultName(lastScan.result),
                static_cast<unsigned long>(scannerFrameObservedBytes), reason);
  refreshLastScanDisplay();
  clearScannerFrame();
}

void readScannerCommands() {
  scanAdmission.expire(millis());
  updateScannerRest();
  if (serviceScannerAbCapture()) return;
  observeScannerUartErrors();
  while (ScannerSerial.available() > 0) {
    const int raw = ScannerSerial.read();
    if (raw < 0) continue;
    const uint8_t value = static_cast<uint8_t>(raw);
    if (scannerByteCount < UINT32_MAX) ++scannerByteCount;
    scannerLastByteAt = millis();
    if (scannerRestBoundaryDiscarding)
      scannerRestBoundaryLastByteAt = scannerLastByteAt;
    // A frame that STARTS while BUSY/cooling stays discarded up to its CR/LF
    // or quiet-gap boundary, even if that boundary is after the cooldown.
    if (scannerFrameObservedBytes == 0) scannerFrameGated = scanAdmission.blocked(scannerLastByteAt);
    if (scannerFrameObservedBytes < UINT32_MAX) ++scannerFrameObservedBytes;
    if (scannerFrameLength < SCANNER_FRAME_MAX) scannerFrame[scannerFrameLength++] = value;
    else scannerFrameOverflow = true;

    if (value == '\r' || value == '\n') {
      if (scannerFrameObservedBytes > 1) {
        if (mfscan::inputSuppressed(scannerRestScheduleSuppressed,
                                    scannerRestBoundaryDiscarding))
          finishSuppressedScannerFrame("CR_LF");
        else
          dispatchScannerFrame("CR_LF");
      } else clearScannerFrame();  // second byte of CRLF
    }
  }

  // A quiet gap of 50 ms marks the end of one scanner frame. During rest this
  // path is diagnostic only; it cannot call the business dispatcher.
  if (scannerFrameObservedBytes > 0 &&
      millis() - scannerLastByteAt >= SCANNER_FRAME_TIMEOUT_MS) {
    if (mfscan::inputSuppressed(scannerRestScheduleSuppressed,
                                scannerRestBoundaryDiscarding))
      finishSuppressedScannerFrame("TIMEOUT");
    else dispatchScannerFrame("TIMEOUT");
  }
  if (scannerRestBoundaryDiscarding && scannerFrameObservedBytes == 0 &&
      millis() - scannerRestBoundaryLastByteAt >= SCANNER_FRAME_TIMEOUT_MS) {
    scannerRestBoundaryDiscarding = false;
    scannerSuppressed = scannerRestScheduleSuppressed;
    scannerRestDisplayChanged();
  }
  recoverScannerUartIfNeeded();
}

static bool keypadWriteRead(uint8_t outputValue, uint8_t& inputValue) {
  touchWire.beginTransmission(keypadAddress);
  touchWire.write(outputValue);
  if (touchWire.endTransmission() != 0) return false;
  delayMicroseconds(250);
  const int received = touchWire.requestFrom(static_cast<int>(keypadAddress), 1);
  if (received != 1 || !touchWire.available()) return false;
  inputValue = touchWire.read();
  return true;
}

static void keypadReleaseAll() {
  uint8_t ignored = 0xFF;
  keypadWriteRead(0xFF, ignored);
}

// Returns encoded pair 0xAB for P(A)<->P(B), -1 for no key, -2 for multiple
// closed pairs, and -3 for an I2C communication error.
static int scanKeypadPair() {
  int foundPair = -1;
  uint8_t pairCount = 0;
  for (uint8_t first = 0; first < 8; ++first) {
    const uint8_t drive = static_cast<uint8_t>(0xFFU & ~(1U << first));
    uint8_t sample = 0xFF;
    if (!keypadWriteRead(drive, sample)) {
      keypadReleaseAll();
      return -3;
    }
    for (uint8_t second = first + 1; second < 8; ++second) {
      if ((sample & (1U << second)) == 0) {
        foundPair = (first << 4) | second;
        ++pairCount;
      }
    }
  }
  keypadReleaseAll();
  if (pairCount == 0) return -1;
  if (pairCount == 1) return foundPair;
  return -2;
}

// Test-only 3x4 matrix fast path: one I2C idle probe, four mapped rows
// only on a press. Production/calibration keep the exhaustive scanner.
static int scanMappedKeypadFast() {
  uint8_t degree[8] = {};
  for (uint8_t i = 0; i < KEYPAD_KEY_COUNT; ++i) {
    const uint8_t a = keypadPairs[i] >> 4, b = keypadPairs[i] & 15;
    if (a >= 8 || b >= 8 || a == b) return scanKeypadPair();
    ++degree[a]; ++degree[b];
  }
  uint8_t rowMask = 0, colMask = 0;
  for (uint8_t pin = 0; pin < 8; ++pin) {
    if (degree[pin] == 3) rowMask |= (1U << pin);
    else if (degree[pin] == 4) colMask |= (1U << pin);
  }
  if (__builtin_popcount(static_cast<unsigned>(rowMask)) != 4 ||
      __builtin_popcount(static_cast<unsigned>(colMask)) != 3)
    return scanKeypadPair();
  uint8_t sample = 0xFF;
  if (!keypadWriteRead(static_cast<uint8_t>(~rowMask), sample)) {
    keypadReleaseAll(); return -3;
  }
  if ((sample & colMask) == colMask) { keypadReleaseAll(); return -1; }
  int found = -1;
  uint8_t count = 0;
  for (uint8_t row = 0; row < 8; ++row) {
    if (!(rowMask & (1U << row))) continue;
    if (!keypadWriteRead(static_cast<uint8_t>(~(1U << row)), sample)) {
      keypadReleaseAll(); return -3;
    }
    for (uint8_t col = 0; col < 8; ++col) {
      if (!(colMask & (1U << col)) || (sample & (1U << col))) continue;
      const uint8_t low = row < col ? row : col;
      const uint8_t high = row < col ? col : row;
      found = (low << 4) | high;
      ++count;
    }
  }
  keypadReleaseAll();
  if (count == 0) return -1;
  return count == 1 ? found : -2;
}

static void printKeypadPair(uint8_t pair) {
  Serial.printf("P%u<->P%u", pair >> 4, pair & 0x0F);
}

static bool validateKeypadMapping() {
  uint8_t degree[8] = {0};
  for (uint8_t i = 0; i < KEYPAD_KEY_COUNT; ++i) {
    const uint8_t a = keypadPairs[i] >> 4;
    const uint8_t b = keypadPairs[i] & 0x0F;
    if (a >= 8 || b >= 8 || a == b) return false;
    for (uint8_t j = 0; j < i; ++j) {
      if (keypadPairs[j] == keypadPairs[i]) return false;
    }
    ++degree[a];
    ++degree[b];
  }
  uint8_t rows = 0, columns = 0, unused = 0;
  for (uint8_t pin = 0; pin < 8; ++pin) {
    if (degree[pin] == 3) ++rows;
    else if (degree[pin] == 4) ++columns;
    else if (degree[pin] == 0) ++unused;
    else return false;
  }
  return rows == 4 && columns == 3 && unused == 1;
}

static bool loadKeypadMapping() {
  Preferences storage;
  storage.begin(KEYPAD_NVS_NAMESPACE, true);
  const bool present = storage.getUInt("magic", 0) == KEYPAD_MAPPING_MAGIC &&
                       storage.getBytesLength("pairs") == sizeof(keypadPairs);
  if (present) storage.getBytes("pairs", keypadPairs, sizeof(keypadPairs));
  storage.end();
  keypadMappingReady = present && validateKeypadMapping();
  return keypadMappingReady;
}

static bool saveKeypadMapping() {
  if (!validateKeypadMapping()) return false;
  Preferences storage;
  if (!storage.begin(KEYPAD_NVS_NAMESPACE, false)) return false;
  const size_t pairBytes = storage.putBytes("pairs", keypadPairs, sizeof(keypadPairs));
  const size_t magicBytes = storage.putUInt("magic", KEYPAD_MAPPING_MAGIC);
  storage.end();
  keypadMappingReady = pairBytes == sizeof(keypadPairs) && magicBytes == sizeof(uint32_t);
  return keypadMappingReady;
}

static void drawKeypadCalibration(uint8_t index, const char* note, uint16_t accent = C_HEADER) {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(accent);
  drawPanel(12, 52, SW - 24, 246, C_PANEL_2);
  printCenteredFit("HIỆU CHỈNH PHÍM", 68, 2, C_TEXT, true);
  char prompt[24];
  snprintf(prompt, sizeof(prompt), "BẤM PHÍM %c", keypadCalibrationKeys[index]);
  printCenteredFit(prompt, 128, 3, accent, true);
  char progress[24];
  snprintf(progress, sizeof(progress), "%u / %u", index + 1, KEYPAD_KEY_COUNT);
  printCenteredFit(progress, 190, 2, C_TEXT, true);
  if (note && note[0]) printCenteredFit(note, 238, 1, C_MUTED, false);
  printCenteredFit("BẤM VÀ THẢ TỪNG PHÍM", 270, 1, C_MUTED, false);
}

// Bounded: false when a key stays pressed past the idle timeout.
static bool waitKeypadRelease() {
  uint32_t stableSince = 0;
  const uint32_t started = millis();
  while (true) {
    esp_task_wdt_reset();
    const int pair = scanKeypadPair();
    if (pair == -1) {
      if (stableSince == 0) stableSince = millis();
      if (millis() - stableSince >= 100) return true;
    } else {
      stableSince = 0;
    }
    if (mfkp::calibrationTimedOut(started, millis())) return false;
    delay(10);
  }
}

// Bounded: returns -4 when no stable key arrives within the idle timeout.
static int waitStableKeypadPair() {
  int candidate = -1;
  uint32_t stableSince = 0;
  uint32_t lastWarningAt = 0;
  const uint32_t started = millis();
  while (true) {
    esp_task_wdt_reset();
    if (mfkp::calibrationTimedOut(started, millis())) return -4;
    const int pair = scanKeypadPair();
    if (pair >= 0) {
      if (pair != candidate) {
        candidate = pair;
        stableSince = millis();
      } else if (millis() - stableSince >= 60) {
        return pair;
      }
    } else {
      candidate = -1;
      stableSince = 0;
      if ((pair == -2 || pair == -3) && millis() - lastWarningAt >= 1000) {
        Serial.println(pair == -2 ? "[KEYPAD CAL] Chi bam mot phim." :
                                    "[KEYPAD CAL] Loi giao tiep I2C.");
        lastWarningAt = millis();
      }
    }
    delay(10);
  }
}

// Explicit (maintenance/serial) calibration only. Bounded: aborts after
// CALIBRATION_IDLE_TIMEOUT_MS without key activity or CALIBRATION_MAX_ROUNDS
// invalid matrices. Works on a scratch copy; on any failure the mapping that
// is stored in NVS (if any) is reloaded unchanged -- never a partial/fake map.
static bool calibrateKeypadInteractive() {
  Serial.println("[KEYPAD CAL] Bat dau hieu chinh 12 phim; bam va tha theo man hinh.");
  keypadMappingReady = false;  // no key is interpreted while calibrating
  bool valid = false;
  bool timedOut = false;
  for (uint8_t round = 0; round < mfkp::CALIBRATION_MAX_ROUNDS && !valid && !timedOut; ++round) {
    memset(keypadPairs, 0xFF, sizeof(keypadPairs));
    if (!waitKeypadRelease()) { timedOut = true; break; }
    for (uint8_t index = 0; index < KEYPAD_KEY_COUNT && !timedOut; ++index) {
      while (true) {
        drawKeypadCalibration(index, "DANG CHO PHIM");
        const int pair = waitStableKeypadPair();
        if (pair == -4) { timedOut = true; break; }
        bool duplicate = false;
        for (uint8_t previous = 0; previous < index; ++previous) {
          if (keypadPairs[previous] == static_cast<uint8_t>(pair)) duplicate = true;
        }
        if (duplicate) {
          Serial.printf("[KEYPAD CAL] Phim %c trung cap ", keypadCalibrationKeys[index]);
          printKeypadPair(static_cast<uint8_t>(pair));
          Serial.println("; bam lai dung phim.");
          drawKeypadCalibration(index, "TRUNG PHIM - BAM LAI", C_ERR);
          if (!waitKeypadRelease()) { timedOut = true; break; }
          delay(500);
          continue;
        }
        keypadPairs[index] = static_cast<uint8_t>(pair);
        Serial.printf("[KEYPAD CAL] %c = ", keypadCalibrationKeys[index]);
        printKeypadPair(keypadPairs[index]);
        Serial.println();
        if (!waitKeypadRelease()) timedOut = true;
        break;
      }
    }
    if (timedOut) break;
    valid = validateKeypadMapping();
    if (!valid) {
      Serial.println("[KEYPAD CAL] Cau truc khong phai ma tran 3x4; thu lai tu dau.");
      drawSimple("HIỆU CHỈNH LỖI", "SAI MA TRẬN 3X4", "KIỂM TRA DÂY", "THỬ LẠI", C_ERR);
      delay(1800);
    }
  }
  if (!valid || !saveKeypadMapping()) {
    const bool restored = loadKeypadMapping();  // previous NVS mapping, untouched
    Serial.printf("[KEYPAD CAL] %s; giu mapping cu=%s.\n",
                  timedOut ? "Het thoi gian cho phim" : (valid ? "Khong luu duoc mapping vao NVS" : "Sai ma tran 3x4 qua nhieu lan"),
                  restored ? "CO" : "KHONG (keypad tat)");
    drawSimple("HIỆU CHỈNH DỪNG", timedOut ? "HẾT GIỜ CHỜ PHÍM" : "KHÔNG HOÀN TẤT",
               restored ? "GIỮ MAPPING CŨ" : "KEYPAD TẠM TẮT", "", C_ERR);
    delay(1800);
    return false;
  }
  drawSimple("HIỆU CHỈNH XONG", "KEYPAD 3X4", "ĐÃ LƯU BỘ NHỚ", "ĐANG HOÀN TẤT", C_OK);
  Serial.println("[KEYPAD CAL] Thanh cong va da luu NVS.");
  delay(1000);
  return true;
}

// Queue calibration instead of starting it inside a WebServer callback or in
// the middle of parsing a Serial line. The guided calibration is intentionally
// exclusive: while it is active, scanner, keypad, touch and MES transactions
// are paused so no production input can be mixed into the new mapping.
static bool requestRuntimeKeypadCalibration(const char* source) {
  if (!keypadAvailable || keypadAddress == 0) {
    Serial.println("[KEYPAD CAL] Tu choi: khong tim thay PCF8574T.");
    return false;
  }
  if (keypadCalibrationRequested || keypadCalibrationInProgress) {
    Serial.println("[KEYPAD CAL] Tu choi: dang co mot lan hieu chinh.");
    return false;
  }
  if (hasPendingTransaction()) {
    Serial.println("[KEYPAD CAL] Tu choi: dang co giao dich cho dong bo.");
    return false;
  }
  if (uiState != UiState::READY) {
    Serial.printf("[KEYPAD CAL] Tu choi: kiosk dang o state=%s, can READY.\n",
                  stateName(uiState));
    return false;
  }

  keypadCalibrationRequested = true;
  safeCopy(keypadCalibrationRequestSource,
           sizeof(keypadCalibrationRequestSource),
           source && source[0] ? source : "UNKNOWN");
  return true;
}

static void serviceRuntimeKeypadCalibration() {
  if (!keypadCalibrationRequested || keypadCalibrationInProgress) return;

  keypadCalibrationRequested = false;
  keypadCalibrationInProgress = true;
  Serial.printf("[KEYPAD CAL] Bat dau khi kiosk dang chay; source=%s.\n",
                keypadCalibrationRequestSource);

  // Discard scanner bytes that arrived just before calibration. New scanner
  // input is not consumed until calibration has completed.
  scannerFrameLength = 0;
  while (ScannerSerial.available() > 0) ScannerSerial.read();

  clearRuntimeSelection();
  demoGoodQty = 0;
  demoReworkQty = 0;
  demoDefectQty = 0;
  keypadNumberLength = 0;
  keypadNumberBuffer[0] = '\0';
  // The stored mapping is NOT wiped here: calibration works on a scratch copy
  // and reloads it if the operator does not finish.
  keypadReleaseAll();

  drawSimple("HIỆU CHỈNH KEYPAD", "TẠM KHÓA THAO TÁC", "LÀM THEO MÀN HÌNH", "KHÔNG TẮT NGUỒN", C_INFO);
  delay(700);
  const bool calibrated = calibrateKeypadInteractive();

  keypadCandidatePair = -1;
  keypadEmittedPair = -1;
  keypadCandidateSince = millis();
  keypadLastPollAt = millis();
  keypadBufferState = 0xFF;
  while (ScannerSerial.available() > 0) ScannerSerial.read();

  rt.lastError[0] = '\0';
  setUi(UiState::READY);
  lastUserActionAt = millis();
  keypadCalibrationInProgress = false;
  keypadCalibrationRequestSource[0] = '\0';

  if (calibrated) {
    Serial.println("[KEYPAD CAL] Hieu chinh runtime thanh cong; kiosk da tro ve READY.");
  } else {
    Serial.printf("[KEYPAD CAL] Hieu chinh runtime khong hoan tat; keypad=%s.\n",
                  keypadMappingReady ? "MAPPING CU" : "TAT (can hieu chinh qua maintenance)");
  }
}

static char keypadPairToKey(uint8_t pair) {
  for (uint8_t i = 0; i < KEYPAD_KEY_COUNT; ++i) {
    if (keypadPairs[i] == pair) return keypadCalibrationKeys[i];
  }
  return '\0';
}

bool initKeypad() {
#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  keypadAvailable = false;
  keypadMappingReady = false;
  keypadAddress = 0;
  Serial.println("[KEYPAD] DISABLED: JC compile-only profile has no verified keypad/I2C wiring.");
  return false;
#else
  keypadAvailable = false;
  keypadMappingReady = false;
  keypadAddress = 0;
  for (uint8_t address = KEYPAD_ADDRESS_FIRST; address <= KEYPAD_ADDRESS_LAST; ++address) {
    touchWire.beginTransmission(address);
    if (touchWire.endTransmission() == 0) {
      keypadAddress = address;
      break;
    }
  }
  if (keypadAddress == 0) {
    Serial.println("[KEYPAD] Khong tim thay PCF8574T tai 0x20..0x27; tiep tuc khong keypad.");
    return false;
  }
  keypadAvailable = true;
  keypadReleaseAll();
  loadKeypadMapping();
  if (!mfkp::keypadInputEnabled(mfkp::bootKeypadState(keypadAvailable, keypadMappingReady))) {
    // Never block boot on calibration: Wi-Fi, MESFlow, OTA and the GM65 scanner
    // must come up. Calibrate later via maintenance ("keypad-calibrate").
    Serial.println("[KEYPAD] Chua co mapping hop le -> keypad TAT; Wi-Fi/OTA/scanner van chay. "
                   "Hieu chinh qua maintenance: keypad-calibrate.");
  }
  keypadCandidatePair = -1;
  keypadEmittedPair = -1;
  keypadCandidateSince = millis();
  Serial.printf("[KEYPAD READY] 3x4 PCF8574T=0x%02X mapping=%s SDA=GPIO%d SCL=GPIO%d\n",
                keypadAddress, keypadMappingReady ? "CALIBRATED" : "DISABLED",
                TOUCH_SDA, TOUCH_SCL);
  Serial.println("[KEYPAD MAP] 0..9=nhap so, #=OK, *=xoa; tai XAC NHAN: 1/#=OK, 2/*=SUA.");
  return keypadMappingReady;
#endif
}


// Four isolated LCD pages. The first page works without an NVS mapping;
// after guided calibration, digits and #/* are interpreted normally.
static void drawKeypadGridTest();
static void drawKeypadTestMode() {
  if (!keypadTestActive) return;
  if (keypadTestPage == KEYPAD_TEST_PAGE_GRID) { drawKeypadGridTest(); return; }
  char a[84], b[84], c[84];
  if (keypadTestPage == 0) {
    snprintf(a, sizeof(a), "PCF8574T @ 0x%02X - %s", keypadAddress,
             keypadMappingReady ? "MAP OK" : "CHUA MAP");
    if (keypadTestRawPair >= 0)
      snprintf(b, sizeof(b), "RAW P%d - P%d | LAN %lu",
               keypadTestRawPair >> 4, keypadTestRawPair & 15,
               (unsigned long)keypadTestPressCount);
    else
      snprintf(b, sizeof(b), "BAM PHIM | LAN %lu", (unsigned long)keypadTestPressCount);
    snprintf(c, sizeof(c), keypadMappingReady ? "# NHAP SO | * THOAT" : "WEB: HIEU CHINH 12 PHIM");
    drawSimple("TEST KET NOI I2C", a, b, c, keypadMappingReady ? C_OK : C_WARN);
  } else if (keypadTestPage == 1) {
    snprintf(a, sizeof(a), "NHAP: %s", keypadTestDigitCount ? keypadTestDigits : "_");
    snprintf(b, sizeof(b), "PHIM CUOI: %c | LAN %lu", keypadTestLastKey,
             (unsigned long)keypadTestPressCount);
    drawSimple("TEST NHAP SO", a, b, "0-9 NHAP | * XOA | # TIEP", C_INFO);
  } else if (keypadTestPage == 2) {
    snprintf(a, sizeof(a), "MAN HINH %d / 3", (int)keypadTestDemoPage + 1);
    snprintf(b, sizeof(b), "SO DA NHAP: %s", keypadTestDigitCount ? keypadTestDigits : "_");
    drawSimple("TEST CHUYEN MAN", a, b, "2 TIEP | 8 LUI | # XONG", C_INFO);
  } else {
    snprintf(a, sizeof(a), "SO: %s", keypadTestDigitCount ? keypadTestDigits : "_");
    snprintf(b, sizeof(b), "SO LAN BAM: %lu", (unsigned long)keypadTestPressCount);
    drawSimple("TEST HOAN TAT", a, b, "# THOAT | * QUAY LAI", C_OK);
  }
}
// Update only the LCD value area; a full-screen redraw per key can hide
// fast presses while SPI operations hold the single-threaded loop.
static void drawKeypadTestNumberValue() {
  if (!keypadTestActive || keypadTestPage != 1) return;
  const uint32_t drawStartedUs = micros();
  // This board uses Adafruit_GFX, not TFT_eSPI. Its built-in 5x7 ASCII
  // raster font makes digit feedback much cheaper than UTF-8 text layout.
  const char* digits = keypadTestDigitCount ? keypadTestDigits : "_";
  tft.fillRect(SCREEN_LEFT_MARGIN, 125, 216, 103, C_BG);
  const uint8_t fontSize = strlen(digits) <= 10 ? 3 : 2;
  const int16_t digitsWidth = static_cast<int16_t>(strlen(digits) * 6 * fontSize);
  tft.setTextColor(C_TEXT, C_BG);
  tft.setTextSize(fontSize);
  tft.setTextWrap(false);
  tft.setCursor((SW - digitsWidth) / 2, 141);
  tft.print(digits);
  char last[50];
  snprintf(last, sizeof(last), "PHIM %c | LAN %lu", keypadTestLastKey,
           (unsigned long)keypadTestPressCount);
  const int16_t lastWidth = static_cast<int16_t>(strlen(last) * 6);
  tft.setTextSize(1);
  tft.setTextColor(C_MUTED, C_BG);
  tft.setCursor((SW - lastWidth) / 2, 198);
  tft.print(last);
  keypadTestDrawLastUs = micros() - drawStartedUs;
  if (keypadTestDrawLastUs > keypadTestDrawMaxUs)
    keypadTestDrawMaxUs = keypadTestDrawLastUs;
}

static bool startKeypadTestMode() {
  if (!keypadAvailable || keypadAddress == 0 || keypadCalibrationRequested ||
      keypadCalibrationInProgress || maintenanceMode || setupPortalActive ||
      uiState != UiState::READY || hasPendingTransaction()) return false;
  keypadTestActive = true;
  keypadTestPage = keypadMappingReady ? 1 : 0;  // Ready keypad starts on number entry, not raw I2C.
  keypadTestDemoPage = 0;
  keypadTestDigits[0] = '\0'; keypadTestDigitCount = 0;
  keypadTestRawPair = -1; keypadTestRawLatch = -1;
  keypadTestLastKey = '-'; keypadTestPressCount = 0;
  keypadTestScanLastUs = keypadTestScanMaxUs = 0;
  keypadTestDrawLastUs = keypadTestDrawMaxUs = 0;
  keypadTestLoopMaxGapMs = 0;
  keypadTestLoopPreviousMs = 0;
  keypadTestWebLastMs = 0;
  keypadTestLastActivity = millis();
  drawKeypadTestMode();
  Serial.println("[KEYPAD TEST] START, khong phat sinh giao dich MESFlow.");
  return true;
}
static void stopKeypadTestMode() {
  if (!keypadTestActive) return;
  keypadTestActive = false;
  keypadTestRawLatch = -1;
  Serial.println("[KEYPAD TEST] STOP.");
  setUi(UiState::READY);
}
static void handleKeypadTestKey(char key) {
  if (!keypadTestActive) return;
  if (keypadTestPage == KEYPAD_TEST_PAGE_GRID) {
    // Grid counts physical presses only (serviceKeypadGridSample); injected
    // console keys are ignored so the result cannot be faked.
    Serial.printf("[KEYPAD GRID] Bo qua phim gia lap '%c' (chi tinh phim that).\n", key);
    return;
  }
  const uint8_t formerPage = keypadTestPage;
  keypadTestLastActivity = millis();
  keypadTestLastKey = key;
  ++keypadTestPressCount;
  if (keypadTestPage == 0) {
    if (key == '#') keypadTestPage = 1;
    else if (key == '*') { stopKeypadTestMode(); return; }
  } else if (keypadTestPage == 1) {
    if (key >= '0' && key <= '9' && keypadTestDigitCount < sizeof(keypadTestDigits) - 1) {
      keypadTestDigits[keypadTestDigitCount++] = key;
      keypadTestDigits[keypadTestDigitCount] = '\0';
    } else if (key == '*' && keypadTestDigitCount) {
      keypadTestDigits[--keypadTestDigitCount] = '\0';
    } else if (key == '#') keypadTestPage = 2;
  } else if (keypadTestPage == 2) {
    if (key == '2') keypadTestDemoPage = (keypadTestDemoPage + 1) % 3;
    else if (key == '8') keypadTestDemoPage = (keypadTestDemoPage + 2) % 3;
    else if (key == '#') keypadTestPage = 3;
    else if (key == '*') keypadTestPage = 1;
  } else {
    if (key == '#') { stopKeypadTestMode(); return; }
    if (key == '*') keypadTestPage = 2;
  }
  if (formerPage == 1 && keypadTestPage == 1)
    drawKeypadTestNumberValue();
  else
    drawKeypadTestMode();
}

static bool detectBootWifiSetupShortcut() {
  if (!keypadAvailable || !keypadMappingReady) return false;
  const int firstPair = scanKeypadPair();
  if (firstPair < 0 || keypadPairToKey(static_cast<uint8_t>(firstPair)) != '*') return false;
  const uint32_t started = millis();
  while (millis() - started < WIFI_SETUP_BOOT_VERIFY_MS) {
    const int pair = scanKeypadPair();
    if (pair < 0 || keypadPairToKey(static_cast<uint8_t>(pair)) != '*') return false;
    delay(10);
  }
  return true;
}

// ---- Keypad grid test (3x4) -------------------------------------------------
static constexpr int16_t KGT_CELL_W = 62, KGT_CELL_H = 40, KGT_GAP = 6;
static constexpr int16_t KGT_LEFT = (SW - (3 * KGT_CELL_W + 2 * KGT_GAP)) / 2;
static constexpr int16_t KGT_TOP = 66;

static void drawKeypadGridCell(int8_t index) {
  if (index < 0 || index >= static_cast<int8_t>(mfkgt::KEY_COUNT)) return;
  const int16_t col = index % mfkgt::COLS, row = index / mfkgt::COLS;
  const int16_t x = KGT_LEFT + col * (KGT_CELL_W + KGT_GAP);
  const int16_t y = KGT_TOP + row * (KGT_CELL_H + KGT_GAP);
  const bool down = keypadGridState.downIndex == index;
  const bool tested = (keypadGridState.testedMask >> index) & 1U;
  const uint16_t fill = down ? C_HEADER : (tested ? C_OK : C_PANEL);
  tft.fillRoundRect(x, y, KGT_CELL_W, KGT_CELL_H, 6, fill);
  tft.drawRoundRect(x, y, KGT_CELL_W, KGT_CELL_H, 6, down ? C_TEXT : C_PANEL_2);
  tft.setTextSize(3);
  tft.setTextWrap(false);
  tft.setTextColor(tested || down ? C_TEXT : C_MUTED, fill);
  tft.setCursor(x + (KGT_CELL_W - 18) / 2, y + (KGT_CELL_H - 21) / 2);
  tft.print(mfkgt::KEYS[index]);
}

// Status band sits between the last grid row and the footer (never paints over it).
static constexpr int16_t KGT_STATUS_Y = KGT_TOP + mfkgt::ROWS * KGT_CELL_H + (mfkgt::ROWS - 1) * KGT_GAP + 2;
static constexpr int16_t KGT_STATUS_H = FOOTER_Y - KGT_STATUS_Y;
static_assert(KGT_STATUS_H >= 26, "keypad grid status band must fit above the footer");

static void drawKeypadGridStatus() {
  const int16_t y = KGT_STATUS_Y;
  tft.fillRect(0, y, SW, KGT_STATUS_H, C_BG);
  char line1[48], line2[48];
  snprintf(line1, sizeof(line1), "PHIM CUOI: %c   DA THU: %u/%u", keypadGridState.lastKey,
           static_cast<unsigned>(mfkgt::uniqueCount(keypadGridState)), static_cast<unsigned>(mfkgt::KEY_COUNT));
  snprintf(line2, sizeof(line2), "LAN BAM: %lu   LOI I2C: %lu", static_cast<unsigned long>(keypadGridState.presses),
           static_cast<unsigned long>(keypadTestI2cErrors));
  tft.setTextSize(1);
  tft.setTextWrap(false);
  tft.setTextColor(C_TEXT, C_BG);
  tft.setCursor((SW - static_cast<int16_t>(strlen(line1)) * 6) / 2, y + 3);
  tft.print(line1);
  tft.setTextColor(keypadTestI2cErrors ? C_ERR : C_MUTED, C_BG);
  tft.setCursor((SW - static_cast<int16_t>(strlen(line2)) * 6) / 2, y + 15);  // ends y+23 < FOOTER_Y
  tft.print(line2);
  keypadGridShownI2cErrors = keypadTestI2cErrors;
  keypadGridStatusDrawnAt = millis();
}

static void drawKeypadGridTest() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_INFO);
  drawCenteredTextFit("TEST BÀN PHÍM", SCREEN_LEFT_MARGIN, 38, 216, 22, FONT_SECTION, FONT_SECTION - 1, 1, C_INFO, true);
  for (uint8_t i = 0; i < mfkgt::KEY_COUNT; ++i) drawKeypadGridCell(static_cast<int8_t>(i));
  drawKeypadGridStatus();
  drawFooter("GIỮ * 2 GIÂY: THOÁT", "KHÔNG GỬI DỮ LIỆU");
}

static bool startKeypadTestMode();
// Grid test needs a saved mapping (keys are named from it); no calibration is
// ever started from here and nothing is written to NVS.
static bool startKeypadGridTest(const char* source) {
  if (!keypadMappingReady) {
    Serial.println("[KEYPAD GRID] Tu choi: keypad chua hieu chinh (keypad-calibrate).");
    return false;
  }
  if (!startKeypadTestMode()) return false;
  keypadGridState = mfkgt::State();
  keypadTestI2cErrors = 0;
  // A '*' hold that was running (e.g. the one that opened the recovery menu)
  // must not resume after the grid exits.
  wifiSetupHoldActive = false;
  wifiSetupHoldTriggered = false;
  wifiSetupHoldStartedAt = 0;
  recoveryCountdownShown = -1;
  keypadTestPage = KEYPAD_TEST_PAGE_GRID;
  keypadTestLastActivity = millis();
  Serial.printf("[KEYPAD GRID] START source=%s; giu * 2s de thoat; khong phat sinh giao dich.\n",
                source && source[0] ? source : "UNKNOWN");
  drawKeypadGridTest();
  return true;
}

static void stopKeypadTestMode();
// One debounced sample from serviceKeypad(); pair: -1 none, -2 multi,
// -3 I2C error (ignored), >=0 PCF8574 pin pair.
static void serviceKeypadGridSample(int pair) {
  if (keypadTestI2cErrors != keypadGridShownI2cErrors && millis() - keypadGridStatusDrawnAt >= 300)
    drawKeypadGridStatus();
  if (pair == -3) return;
  char key = mfkgt::AMBIGUOUS;
  if (pair == -1) key = mfkgt::NO_KEY;
  else if (pair >= 0) {
    const char mapped = keypadPairToKey(static_cast<uint8_t>(pair));
    key = mapped ? mapped : mfkgt::AMBIGUOUS;
  }
  const int8_t formerDown = keypadGridState.downIndex;
  const mfkgt::Step st = mfkgt::step(keypadGridState, key, millis());
  if (st.event == mfkgt::Event::NONE) return;
  keypadTestLastActivity = millis();
  lastUserActionAt = millis();
  if (st.event == mfkgt::Event::EXIT) {
    Serial.printf("[KEYPAD GRID] EXIT (giu *) da_thu=%u/12 lan_bam=%lu loi_i2c=%lu\n",
                  static_cast<unsigned>(mfkgt::uniqueCount(keypadGridState)),
                  static_cast<unsigned long>(keypadGridState.presses), static_cast<unsigned long>(keypadTestI2cErrors));
    // Swallow the rest of this '*' hold: the production hold (recovery menu
    // at 5 s, Wi-Fi portal at 10 s) must not start from the same press.
    setupKeyReleaseRequired = true;
    keypadEmittedPair = keypadCandidatePair;
    stopKeypadTestMode();
    return;
  }
  if (st.registered)
    Serial.printf("[KEYPAD GRID] KEY %c da_thu=%u/12 lan_bam=%lu\n", keypadGridState.lastKey,
                  static_cast<unsigned>(mfkgt::uniqueCount(keypadGridState)),
                  static_cast<unsigned long>(keypadGridState.presses));
  if (formerDown >= 0 && formerDown != keypadGridState.downIndex) drawKeypadGridCell(formerDown);
  drawKeypadGridCell(st.index);
  if (keypadGridState.downIndex >= 0 && keypadGridState.downIndex != st.index) drawKeypadGridCell(keypadGridState.downIndex);
  if (st.registered || st.event == mfkgt::Event::STAR_CANCELLED) drawKeypadGridStatus();
}


static bool isQuantityInputState() {
  return uiState == UiState::INPUT_GOOD || uiState == UiState::INPUT_REWORK || uiState == UiState::INPUT_DEFECT;
}

static int currentQuantityValue() {
  if (uiState == UiState::INPUT_REWORK) return demoReworkQty;
  return uiState == UiState::INPUT_DEFECT ? demoDefectQty : demoGoodQty;
}

static void redrawKeypadQuantity() {
  if (uiState == UiState::INPUT_GOOD) drawQtyInput("SẢN PHẨM ĐẠT", demoGoodQty);
  else if (uiState == UiState::INPUT_DEFECT) drawQtyInput("SẢN PHẨM LỖI", demoDefectQty);
  else if (uiState == UiState::INPUT_REWORK) drawQtyInput("LỖI SỬA ĐƯỢC", demoReworkQty);
}

static void clearKeypadNumber() {
  keypadNumberLength = 0;
  keypadNumberBuffer[0] = '\0';
  if (uiState == UiState::INPUT_GOOD) demoGoodQty = 0;
  else if (uiState == UiState::INPUT_REWORK) demoReworkQty = 0;
  else if (uiState == UiState::INPUT_DEFECT) demoDefectQty = 0;
}

static void backspaceKeypadNumber() {
  if (keypadNumberLength > 0) {
    --keypadNumberLength;
    keypadNumberBuffer[keypadNumberLength] = '\0';
  }
  const int value = keypadNumberLength > 0 ? atoi(keypadNumberBuffer) : 0;
  if (uiState == UiState::INPUT_GOOD) demoGoodQty = value;
  else if (uiState == UiState::INPUT_REWORK) demoReworkQty = value;
  else if (uiState == UiState::INPUT_DEFECT) demoDefectQty = value;
}

static void appendKeypadDigit(char key) {
  // A new entry replaces the default zero. Leading zeroes are collapsed.
  if (keypadNumberLength == 1 && keypadNumberBuffer[0] == '0') {
    keypadNumberLength = 0;
  }
  if (keypadNumberLength >= sizeof(keypadNumberBuffer) - 1) {
    Serial.println("[KEYPAD] Da dat gioi han 6 chu so (999999).");
    return;
  }
  keypadNumberBuffer[keypadNumberLength++] = key;
  keypadNumberBuffer[keypadNumberLength] = '\0';
  const int value = atoi(keypadNumberBuffer);
  if (uiState == UiState::INPUT_GOOD) demoGoodQty = value;
  else if (uiState == UiState::INPUT_REWORK) demoReworkQty = value;
  else if (uiState == UiState::INPUT_DEFECT) demoDefectQty = value;
  redrawKeypadQuantity();
}

// '*'-hold recovery menu, ported from v2 (docs/WIFI_RECOVERY.md there):
// hold '*' -> countdown from 3 s -> MENU KHOI PHUC at 5 s -> keep holding to
// 10 s -> Wi-Fi setup portal directly. Released before 3 s, '*' is the normal
// delete/back key. The menu works from every screen and never depends on the
// session state. Item 7 keeps v1's maintenance page (server / OTA URL).
constexpr uint32_t RECOVERY_COUNTDOWN_FROM_MS = 3000;
constexpr uint32_t RECOVERY_MENU_HOLD_MS = 5000;
bool recoveryMenuActive = false;

static void drawRecoveryMenu() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(WiFi.status() == WL_CONNECTED ? C_OK : C_ERR);
  drawCenteredTextFit("MENU KHÔI PHỤC", SCREEN_LEFT_MARGIN, 38, 216, 22, FONT_TITLE, FONT_TITLE - 1, 1, C_INFO, true);
  // 8 rows of 26 px (MF_FONT_16 line height 21) fit between the title
  // (ends y=60) and the footer (FOOTER_Y=272): 62 + 8*26 = 270.
  const char* items[] = {"Thử lại mạng", "Đồng bộ lại", "Cài đặt Wi-Fi", "Kiểm tra bàn phím", "Khởi động lại",
                         "Thông tin thiết bị", "Bảo trì (đổi server)", "Kiểm tra máy quét"};
  for (uint8_t i = 0; i < 8; i++) {
    char number[3]; snprintf(number, sizeof(number), "%u", (unsigned)(i + 1));
    drawOptionRow(number, items[i], 62 + i * 26, 26);
  }
  drawFooter("* GIỮ: WI-FI", "# QUAY LẠI");
}

static void drawRecoveryCountdown(int secondsLeft) {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_INFO);
  drawCenteredTextFit("ĐANG GIỮ *", SCREEN_LEFT_MARGIN, 80, 216, 40, FONT_TITLE, FONT_TITLE - 1, 1, C_TEXT, true);
  char line[40]; snprintf(line, sizeof(line), "MENU SAU %d GIÂY", secondsLeft);
  drawCenteredTextFit(line, SCREEN_LEFT_MARGIN, 140, 216, 40, FONT_SECTION, FONT_SECTION - 1, 1, C_INFO, true);
  drawCenteredTextFit("THẢ TAY ĐỂ HỦY", SCREEN_LEFT_MARGIN, 200, 216, 30, FONT_SECTION, FONT_SECTION - 1, 1, C_MUTED, false);
}

static void drawRecoveryInfo() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(WiFi.status() == WL_CONNECTED ? C_OK : C_ERR);
  drawCenteredTextFit("THÔNG TIN THIẾT BỊ", SCREEN_LEFT_MARGIN, 38, 216, 22, FONT_SECTION, FONT_SECTION - 1, 1, C_INFO, true);
  char lines[9][72];
  snprintf(lines[0], 72, "FW %s", FW_VERSION);
  snprintf(lines[1], 72, "ID %s", DEVICE_ID);
  snprintf(lines[2], 72, "Wi-Fi %s %ddBm", WiFi.status() == WL_CONNECTED ? WiFi.SSID().c_str() : "MẤT", (int)WiFi.RSSI());
  snprintf(lines[3], 72, "IP %s", WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "-");
  snprintf(lines[4], 72, "%s", SERVER_BASE[0] ? SERVER_BASE : "SERVER CHƯA ĐẶT");
  snprintf(lines[5], 72, "Liên kết %s  Chờ gửi %u", rt.bound ? "OK" : "CHƯA", (unsigned)countPendingOfflineEvents());
  snprintf(lines[6], 72, "Máy quét %lu baud", (unsigned long)scannerBaud);
  snprintf(lines[7], 72, "Bàn phím %s", keypadAvailable ? (keypadMappingReady ? "OK" : "CHƯA HIỆU CHỈNH") : "KHÔNG THẤY");
  snprintf(lines[8], 72, "UUID %.8s", DEVICE_UUID);
  for (uint8_t i = 0; i < 9; i++)
    drawTextBox(lines[i], 14, 66 + i * 22, 212, 21, FONT_HEADER, FONT_HEADER - 1, 1, TextAlign::LEFT, C_TEXT, false);
  drawFooter("8 QR  9 TEST PHÍM", "PHÍM KHÁC: MENU");
}

static void drawQrDiagScreen() {
  tft.fillScreen(C_BG);
  drawIndustrialHeader(C_INFO);
  drawCenteredTextFit(qrDiagScreen.debug ? "CHẨN ĐOÁN QR - DEBUG" : "CHẨN ĐOÁN QR", SCREEN_LEFT_MARGIN, 38, 216, 22,
                      FONT_SECTION, FONT_SECTION - 1, 1, qrDiagScreen.debug ? C_ERR : C_INFO, true);
  char lines[8][72] = {};
  const mfqrdiag::Entry* e = qrDiagRing.at(qrDiagScreen.age);
  if (!e) {
    snprintf(lines[0], 72, "CHƯA CÓ MÃ QUÉT");
    snprintf(lines[1], 72, "QUÉT THỬ: KHÔNG GỬI MÁY CHỦ");
    snprintf(lines[2], 72, "UART %lu baud", static_cast<unsigned long>(scannerBaud));
  } else {
    snprintf(lines[0], 72, "#%lu  %u/%u  %lus trước", static_cast<unsigned long>(e->seq),
             static_cast<unsigned>(qrDiagScreen.age + 1), static_cast<unsigned>(qrDiagRing.count()),
             static_cast<unsigned long>((millis() - e->atMs) / 1000UL));
    snprintf(lines[1], 72, "%s", (qrDiagScreen.debug && e->full[0]) ? e->full : e->masked);
    snprintf(lines[2], 72, "Byte %u  dữ liệu %u  %s%s", static_cast<unsigned>(e->bytes),
             static_cast<unsigned>(e->dataBytes), e->cr ? "CR" : "", e->lf ? "LF" : (e->cr ? "" : "-"));
    snprintf(lines[3], 72, "UART %lu  khung %s", static_cast<unsigned long>(scannerBaud), e->frameReason);
    snprintf(lines[4], 72, "Kiểm tra: %s%s", mfqrdiag::validityName(e->validity), e->truncated ? " (CẮT)" : "");
    snprintf(lines[5], 72, "UTF-8 %u  điều khiển %u", static_cast<unsigned>(e->nonAscii), static_cast<unsigned>(e->controls));
    if (e->diagOnly) snprintf(lines[6], 72, "Tra cứu: KHÔNG GỬI (chẩn đoán)");
    else if (e->finished) snprintf(lines[6], 72, "Tra cứu: %s HTTP %d", e->result, e->http);
    else snprintf(lines[6], 72, "Tra cứu: ĐANG XỬ LÝ");
    if (!e->diagOnly && e->finished) snprintf(lines[7], 72, "Thời gian %lu ms", static_cast<unsigned long>(e->lookupMs));
  }
  for (uint8_t i = 0; i < 8; i++)
    if (lines[i][0])
      drawTextBox(lines[i], 14, 66 + i * 24, 212, 23, FONT_HEADER, FONT_HEADER - 1, 1, TextAlign::LEFT,
                  i == 1 ? C_INFO : C_TEXT, false);
  drawFooter("1 CŨ 3 MỚI 0 DEBUG", "# THOÁT");
}

// Temporary: the diagnostic screen closes itself after 2 min without input.
static void serviceQrDiag() {
  if (!qrDiagScreen.idleExpired(millis())) return;
  qrDiagScreen.close();
  Serial.println("[QR DIAG] idle timeout; screen closed");
  closeRecoveryMenu();
}

static void openRecoveryMenu() {
  // Holding '*' >= 5 s during the keypad test is its exit; otherwise the
  // test would keep owning every key while the menu is drawn.
  if (keypadTestActive) stopKeypadTestMode();
  recoveryMenuActive = true;
  recoveryInfoActive = false;
  lastUserActionAt = millis();   // reached by holding '*', not via handleKeypadKey
  Serial.println("[RECOVERY] Mo menu khoi phuc (giu *).");
  drawRecoveryMenu();
}

static void closeRecoveryMenu() {
  recoveryMenuActive = false;
  recoveryInfoActive = false;
  redrawProductionUi();
}

// Scanner test (QR diagnostic): reachable as menu 8 and, unchanged, as
// Thông tin thiết bị > 8. Display only; frames never reach the business path.
static void openQrDiagFromRecoveryMenu() {
  recoveryInfoActive = false;
  qrDiagScreen.open(millis());
  Serial.println("[QR DIAG] screen open (scans are NOT dispatched while open)");
  drawQrDiagScreen();
}

static void handleRecoveryMenuKey(char key) {
  if (recoveryInfoActive) {
    recoveryInfoActive = false;
    if (key == '9') {   // Thông tin thiết bị > 9: keypad grid test
      recoveryMenuActive = false;
      if (!startKeypadGridTest("RECOVERY_MENU")) {
        drawSimple("TEST BÀN PHÍM", keypadMappingReady ? "CHỈ KHI SẴN SÀNG" : "CHƯA HIỆU CHỈNH",
                   "KHÔNG CÓ GIAO DỊCH CHỜ", "", C_WARN);
        delay(1500);
        redrawProductionUi();
      }
      return;
    }
    if (key == '8') {   // Thông tin thiết bị > 8: temporary QR diagnostic screen
      openQrDiagFromRecoveryMenu();
      return;
    }
    drawRecoveryMenu();
    return;
  }
  Serial.printf("[RECOVERY] chon '%c'\n", key);
  switch (key) {
    case '1':   // retry network
      drawSimple("THỬ LẠI MẠNG", "ĐANG KẾT NỐI LẠI", "", "", C_INFO);
      WiFi.reconnect();
      lastHeartbeatAt = 0;
      delay(800);
      closeRecoveryMenu();
      break;
    case '2':   // resync: send the queue now, refresh the catalog when idle
      drawSimple("ĐỒNG BỘ LẠI", "ĐANG GỬI DỮ LIỆU", "", "", C_INFO);
      lastOfflineSyncAt = 0; offlineNextSyncAt = 0;
      syncOneOfflineEvent();
      lastCatalogAutoRefreshAt = 0; lastCatalogAutoAttemptAt = 0;
      delay(600);
      closeRecoveryMenu();
      break;
    case '3':   // Wi-Fi setup portal
      startSetupPortal("Recovery menu");
      break;
    case '4':   // keypad test, no MES transaction: calibrated -> 3x4 grid (every key
                // incl. # and * is testable; exit = hold * 2 s); uncalibrated -> the
                // existing raw/paged test so an unmapped keypad can still be checked.
      closeRecoveryMenu();
      if (keypadMappingReady ? !startKeypadGridTest("RECOVERY_MENU") : !startKeypadTestMode()) {
        Serial.println("[KEYPAD TEST] Refused from recovery menu: require READY, keypad present and no pending transaction.");
        drawSimple("KIỂM TRA BÀN PHÍM", "CHƯA THỂ BẮT ĐẦU", "CẦN MÀN HÌNH CHỜ,", "KHÔNG CÓ GIAO DỊCH CHỜ", C_WARN);
        delay(1500);
        openRecoveryMenu();
      }
      break;
    case '*': case '#':
      closeRecoveryMenu();
      break;
    case '5':
      drawSimple("KHỞI ĐỘNG LẠI", "VUI LÒNG CHỜ", "", "", C_WARN);
      delay(600);
      ESP.restart();
      break;
    case '6':
      recoveryInfoActive = true;
      drawRecoveryInfo();
      break;
    case '7':
      recoveryMenuActive = false;
      enterMaintenanceMode(false);
      break;
    case '8':   // scanner test (QR diagnostic); # or * returns to this menu
      openQrDiagFromRecoveryMenu();
      break;
    default:
      break;
  }
}

void handleKeypadKey(char key) {
  lastUserActionAt = millis();
  stateEnteredAt = millis();  // quantity timeout is idle time, not total screen time
  lastInputAtMs = millis();
  ++inputEventCount;
  lastInputWasVirtual = false;
  lastInputWasKeypad = true;
  snprintf(lastInputPreview, sizeof(lastInputPreview), "KEYPAD '%c'", key);
  Serial.printf("[KEYPAD] phim='%c' state=%s\n", key, stateName(uiState));

  if (keypadTestActive) { handleKeypadTestKey(key); return; }
  if (handleSetupEntryWaitKey(key)) return;
  if (qrDiagScreen.active) {
    if (qrDiagScreen.key(key, qrDiagRing.count(), millis())) drawQrDiagScreen();
    else { Serial.println("[QR DIAG] screen closed"); drawRecoveryMenu(); }
    return;
  }
  if (recoveryMenuActive) { handleRecoveryMenuKey(key); return; }

  if (maintenanceMode) {
    lastMaintenanceActivityAt = millis();
    if (key == '1') {
      startSetupPortal("Maintenance WiFi setup");
    } else if (key == '2') {
      lastOfflineSyncAt=0;syncOneOfflineEvent();drawMaintenanceScreen();
    } else if (key == '#') {
      exitMaintenanceMode();
    }
    return;
  }

  if (uiState == UiState::ERROR_STATE) {
    // Error screen is already a safe, non-production state. Accept both the
    // advertised back key and any keypad key so a held/sticky '*' cannot trap
    // the kiosk in the maintenance-hold path.
    recoverUiFromStuck(key == '*' ? "USER_DISMISSED_ERROR" : "USER_DISMISSED_ERROR_KEY", true);
    return;
  }

  // Cancel only the local worker/operation selection. Durable and server-side
  // sessions remain untouched; the next worker scan refreshes the open list.
  if (key == '*' && (uiState == UiState::WORKER_OK || uiState == UiState::OPERATION_OK)) {
    emitActionEvent("USER_CANCELLED", "USER_ACTION", "CANCELLED");
    resetForNextWorker();
    return;
  }

  if (uiState == UiState::ASK_REWORK) {
    if (key == '#') { demoReworkQty = 0; setUi(UiState::CONFIRM_QTY); }      // KHONG -> xac nhan
    else if (key == '1') { demoReworkQty = 0; setUi(UiState::INPUT_REWORK); } // CO -> nhap so sua duoc
    else if (key == '*') setUi(UiState::INPUT_DEFECT);
    else Serial.println("[KEYPAD] # = KHONG (tiep tuc), 1 = CO loi sua duoc, * = quay lai.");
    return;
  }

  if (uiState == UiState::FINISH_RETRY) {
    if (key == '1' || key == '#') handleSerialLine("1");
    else if (key == '2' || key == '*') handleSerialLine("2");
    return;
  }

  if (uiState == UiState::CONFIRM_QTY) {
    if (key == '1' || key == '#') {
      handleSerialLine("1");
    } else if (key == '2' || key == '*') {
      handleSerialLine("2");
    } else {
      Serial.println("[KEYPAD] Man XAC NHAN chi nhan 1/# hoac 2/*.");
    }
    return;
  }

  if (!isQuantityInputState()) {
    Serial.println("[KEYPAD] Bo qua: kiosk khong o man hinh nhap so luong.");
    return;
  }

  if (key >= '0' && key <= '9') {
    appendKeypadDigit(key);
    return;
  }

  if (key == '*') {
    backspaceKeypadNumber();
    redrawKeypadQuantity();
    return;
  }

  if (key == '#') {
    const int value = keypadNumberLength > 0 ? atoi(keypadNumberBuffer) : currentQuantityValue();
    clearKeypadNumber();
    handleSerialLine(String(value));
    return;
  }

  Serial.println("[KEYPAD] Phim A/B/C/D khong duoc gan chuc nang.");
}

// Keypad hot-plug + rewiring (ported idea from v2, plus the part neither had):
// the 7 keypad wires can land on P0..P7 in any order per unit. The guided
// 12-key calibration turns whatever order into the right digits/positions.
//  - not found: probe the bus every 3 s; a keypad that (re)appears gets a
//    fresh calibration -- it may have been rewired while away;
//  - found but not calibrated: calibrate as soon as the kiosk is READY;
//  - a pressed pair that is not in the saved map = wiring changed -> recalibrate;
//  - sustained I2C errors: re-begin the bus (v2: 50 errors); still failing
//    -> treat the keypad as unplugged and go back to probing.
static uint32_t keypadLastProbeAt = 0;
static bool keypadWantsCalibration = false;
static uint16_t keypadI2cErrors = 0;
static const char* keypadCalibrationReason = "";
static void markKeypadNeedsCalibration(const char* reason) {
  if (!keypadWantsCalibration) Serial.printf("[KEYPAD] Can hieu chinh lai: %s\n", reason);
  keypadWantsCalibration = true;
  keypadCalibrationReason = reason;
}
static void serviceKeypadPresence() {
#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS
  keypadAvailable = false;
  keypadMappingReady = false;
  return;
#else
  if (!keypadAvailable) {
    if (millis() - keypadLastProbeAt < 3000) return;
    keypadLastProbeAt = millis();
    for (uint8_t address = KEYPAD_ADDRESS_FIRST; address <= KEYPAD_ADDRESS_LAST; ++address) {
      touchWire.beginTransmission(address);
      if (touchWire.endTransmission() == 0) {
        keypadAddress = address;
        keypadAvailable = true;
        keypadI2cErrors = 0;
        keypadReleaseAll();
        keypadCandidatePair = -1;
        keypadEmittedPair = -1;
        // Reuse the stored mapping; without one the keypad stays disabled
        // until an explicit maintenance calibration (never automatic).
        const bool mapped = loadKeypadMapping();
        Serial.printf("[KEYPAD] Phat hien PCF8574T=0x%02X (cam nong); mapping=%s.\n", address,
                      mapped ? "CU" : "CHUA CO (keypad tat)");
        if (!mapped) markKeypadNeedsCalibration("KEYPAD_ATTACHED");
        break;
      }
    }
    return;
  }
  if (!keypadMappingReady && !keypadWantsCalibration) markKeypadNeedsCalibration("NO_MAPPING");
  // Status only (console/heartbeat show NEEDS CALIBRATION). Calibration is
  // started exclusively by an explicit maintenance/serial request.
  if (keypadMappingReady && keypadWantsCalibration && strcmp(keypadCalibrationReason, "UNKNOWN_KEY_PAIR") != 0) keypadWantsCalibration = false;
#endif
}

// ---- Keypad sampler for the blocking employee lookup -----------------------
// loopTask hands the I2C bus to this task for exactly the lookup window and
// takes it back (waiting for the task to finish its scan) before touching I2C
// again. Never runs concurrently with any other keypad/touch I2C access.
static mflkb::Buffer lookupKeys;
static mflkb::Debounce lookupKeyDebounce;
static TaskHandle_t keypadSamplerHandle = nullptr;
static SemaphoreHandle_t keypadSamplerStart = nullptr, keypadSamplerDone = nullptr;
static volatile bool keypadSamplerStop = false;
static bool keypadSamplerBroken = false;

static void keypadSamplerWorker(void*) {
  for (;;) {
    xSemaphoreTake(keypadSamplerStart, portMAX_DELAY);
    while (!keypadSamplerStop) {
      const int pair = scanKeypadPair();
      const char key = lookupKeyDebounce.sample(pair, millis(), [](int p) {
        return keypadPairToKey(static_cast<uint8_t>(p));
      });
      if (key) lookupKeys.push(key);
      vTaskDelay(pdMS_TO_TICKS(12));
    }
    xSemaphoreGive(keypadSamplerDone);
  }
}

static bool beginLookupKeyCapture(uint32_t generation) {
  if (!keypadAvailable || !keypadMappingReady || keypadTestActive || keypadSamplerBroken) return false;
  if (!keypadSamplerHandle) {
    keypadSamplerStart = xSemaphoreCreateBinary();
    keypadSamplerDone = xSemaphoreCreateBinary();
    if (!keypadSamplerStart || !keypadSamplerDone ||
        xTaskCreatePinnedToCore(keypadSamplerWorker, "mesflow-keys", 4096, nullptr, 2,
                                &keypadSamplerHandle, 1) != pdPASS) {
      keypadSamplerBroken = true;
      Serial.println("[LOOKUP KEYS] sampler unavailable; keys during lookup are not captured");
      return false;
    }
  }
  lookupKeys.begin(generation);
  lookupKeyDebounce.candidate = keypadCandidatePair;   // a key still held from before is not new
  lookupKeyDebounce.emitted = keypadEmittedPair;
  lookupKeyDebounce.since = millis();
  keypadSamplerStop = false;
  xSemaphoreGive(keypadSamplerStart);
  return true;
}

static void endLookupKeyCapture(bool capturing) {
  if (!capturing) return;
  keypadSamplerStop = true;
  // One scan is 8 short I2C transactions bounded by Wire timeouts, and the
  // sampler outranks loopTask, so it stops within ~12 ms. ALWAYS join it before
  // returning: the keypad and touch share this I2C bus, and loopTask must never
  // touch it while the sampler might still be mid-scan.
  if (xSemaphoreTake(keypadSamplerDone, pdMS_TO_TICKS(2000)) != pdTRUE) {
    keypadSamplerBroken = true;   // never hand the bus out again
    Serial.println("[LOOKUP KEYS] sampler slow to stop; waiting for it, sampler retired");
    xSemaphoreTake(keypadSamplerDone, portMAX_DELAY);
  }
  keypadCandidatePair = lookupKeyDebounce.candidate;  // continue debounce where the sampler left it
  keypadEmittedPair = lookupKeyDebounce.emitted;
  keypadCandidateSince = millis();
}

static void applyLookupKeys(uint32_t generation, bool lookupOk) {
  mflkb::Outcome outcome;
  outcome.generation = generation;
  outcome.lookupOk = lookupOk;
  outcome.quantityScreen = uiState == UiState::INPUT_GOOD;
  outcome.sessionSelected = rt.hasWorker && rt.activeSessionId != 0;
  const mflkb::Verdict verdict = mflkb::decide(lookupKeys, outcome);
  if (lookupKeys.hasInput())
    Serial.printf("[LOOKUP KEYS] verdict=%s digits=%u confirm_ignored=%u other_ignored=%u overflow=%d\n",
                  mflkb::name(verdict), static_cast<unsigned>(lookupKeys.count),
                  static_cast<unsigned>(lookupKeys.submitDropped),
                  static_cast<unsigned>(lookupKeys.otherDropped), lookupKeys.overflow ? 1 : 0);
  if (verdict == mflkb::Verdict::APPLY) {
    // Same path as typing after the screen appeared; '#' is never replayed.
    keypadBufferState = static_cast<uint8_t>(uiState);
    for (uint8_t i = 0; i < lookupKeys.count; ++i) handleKeypadKey(lookupKeys.digits[i]);
  }
  lookupKeys.begin(0);   // exactly once
}

void serviceKeypad() {
  if (!MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS) {
    keypadAvailable = false;
    keypadMappingReady = false;
    return;
  }
  serviceKeypadPresence();
  if (keypadTestActive && millis() - keypadTestLastActivity > 10UL * 60UL * 1000UL)
    stopKeypadTestMode();  // Never leave a kiosk in the test view indefinitely.
  if (keypadTestActive && keypadTestPage == KEYPAD_TEST_PAGE_GRID &&
      mfkgt::idleTimedOut(keypadTestLastActivity, millis())) {
    Serial.println("[KEYPAD GRID] Het thoi gian (120s khong bam) -> READY.");
    stopKeypadTestMode();
  }
  if (!keypadAvailable || millis() - keypadLastPollAt < 12) return;
  keypadLastPollAt = millis();
  if (!keypadMappingReady) {
    if (!keypadTestActive) return;
    // Raw scanning is for human diagnostics only; 8 I2C round-trips at 12ms
    // starve the single-threaded HTTP server on some ESP32-S3 boards.
    if (millis() - keypadTestRawLastPoll < 85) return;
    keypadTestRawLastPoll = millis();
    const int raw = scanKeypadPair();
    if (raw == -1) keypadTestRawLatch = -1;
    else if (raw >= 0 && raw != keypadTestRawLatch) {
      keypadTestRawLatch = raw; keypadTestRawPair = raw;
      ++keypadTestPressCount; keypadTestLastActivity = millis();
      Serial.printf("[KEYPAD TEST] RAW P%d-P%d\n", raw >> 4, raw & 15);
      drawKeypadTestMode();
    } else if (raw == -3 && millis() - keypadTestLastI2cWarning > 5000) {
      keypadTestLastI2cWarning = millis();
      Serial.println("[KEYPAD TEST] I2C READ ERROR");
    }
    yield();
    return;
  }

  const uint8_t stateNow = static_cast<uint8_t>(uiState);
  if (keypadBufferState != stateNow) {
    keypadBufferState = stateNow;
    keypadNumberLength = 0;
    keypadNumberBuffer[0] = '\0';
  }

  const uint32_t scanStartUs = micros();
  const int pair = keypadTestActive ? scanMappedKeypadFast() : scanKeypadPair();
  if (keypadTestActive) {
    keypadTestScanLastUs = micros() - scanStartUs;
    if (keypadTestScanLastUs > keypadTestScanMaxUs)
      keypadTestScanMaxUs = keypadTestScanLastUs;
  }
  if (pair == -3) {
    if (keypadTestActive) ++keypadTestI2cErrors;
    if (++keypadI2cErrors == 50) {
      Serial.println("[KEYPAD] 50 loi I2C lien tiep -> khoi dong lai bus.");
      touchWire.begin(TOUCH_SDA, TOUCH_SCL, 100000);
      keypadReleaseAll();
    } else if (keypadI2cErrors >= 250) {
      Serial.println("[KEYPAD] Mat ket noi PCF8574T (rut ra?) -> chuyen sang do lai.");
      keypadAvailable = false;
      keypadMappingReady = false;
      keypadI2cErrors = 0;
      keypadLastProbeAt = millis();
      if (keypadTestActive) stopKeypadTestMode();
      return;
    }
  } else {
    keypadI2cErrors = 0;
  }
  if (pair != keypadCandidatePair) {
    keypadCandidatePair = pair;
    keypadCandidateSince = millis();
    return;
  }

  if (millis() - keypadCandidateSince < 40) return;

  const char stableKey = keypadCandidatePair >= 0
      ? keypadPairToKey(static_cast<uint8_t>(keypadCandidatePair)) : '\0';
  if (setupKeyReleaseRequired) {
    if (keypadCandidatePair == -1) {
      setupKeyReleaseRequired = false;
      keypadEmittedPair = -1;
    }
    return;
  }
  // Grid test owns every key, '*' included (short = key, 2 s hold = exit);
  // it runs before the production '*' hold so neither path sees the other.
  if (keypadTestActive && keypadTestPage == KEYPAD_TEST_PAGE_GRID) {
    serviceKeypadGridSample(keypadCandidatePair);
    return;
  }
  if (wifiSetupHoldActive) {
    if (stableKey == '*') {
      const uint32_t held = millis() - wifiSetupHoldStartedAt;
      if (!wifiSetupHoldTriggered && held >= WIFI_SETUP_HOLD_MS) {
        wifiSetupHoldTriggered = true;          // held through the menu: Wi-Fi setup (v2)
        startSetupPortal("Hold * 10s");
      } else if (!wifiSetupHoldTriggered && held >= RECOVERY_MENU_HOLD_MS && !recoveryMenuActive) {
        openRecoveryMenu();
      } else if (!recoveryMenuActive && held >= RECOVERY_COUNTDOWN_FROM_MS) {
        const int left = (int)((RECOVERY_MENU_HOLD_MS - held + 999) / 1000);
        if (left != recoveryCountdownShown) { recoveryCountdownShown = left; drawRecoveryCountdown(left); }
      }
    } else if (keypadCandidatePair == -1) {
      // A normal '*' action is deferred until release so a hold never
      // deletes/cancels anything while its timer is running. Released during
      // the countdown: just restore the screen. The menu stays open on release.
      const uint32_t held = millis() - wifiSetupHoldStartedAt;
      if (!wifiSetupHoldTriggered && !recoveryMenuActive) {
        if (held >= RECOVERY_COUNTDOWN_FROM_MS) {
          if (keypadTestActive) drawKeypadTestMode();  // countdown aborted: back to the test page
          else redrawProductionUi();
        } else handleKeypadKey('*');
      }
      recoveryCountdownShown = -1;
      wifiSetupHoldActive = false;
      wifiSetupHoldTriggered = false;
      wifiSetupHoldStartedAt = 0;
      keypadEmittedPair = -1;
    } else {
      // Another key or an invalid multi-key state cancels the hold completely.
      const bool anotherOverlayOwnsScreen = maintenanceMode || setupPortalActive ||
          keypadTestActive || keypadCalibrationRequested ||
          keypadCalibrationInProgress || recoveryMenuActive ||
          enrollmentPending || otaInstallInProgress;
      mfrecovery::cancelWifiSetupHold(
          wifiSetupHoldActive, wifiSetupHoldTriggered, wifiSetupHoldStartedAt,
          recoveryCountdownShown, anotherOverlayOwnsScreen,
          []() { redrawProductionUi(); });
    }
    return;
  }

  if (stableKey == '*') {
    wifiSetupHoldActive = true;
    wifiSetupHoldTriggered = false;
    wifiSetupHoldStartedAt = millis();
    lastUserActionAt = millis();   // operator input: menus defer the OTA check from here
    keypadEmittedPair = keypadCandidatePair;
    return;
  }

  if (keypadCandidatePair >= 0 && keypadCandidatePair != keypadEmittedPair) {
    const char key = keypadPairToKey(static_cast<uint8_t>(keypadCandidatePair));
    if (key != '\0') {
      handleKeypadKey(key);
    } else {
      Serial.print("[KEYPAD] Cap chan chua duoc map: ");
      printKeypadPair(static_cast<uint8_t>(keypadCandidatePair));
      Serial.println();
      // A pair the saved map does not know can only come from different
      // wiring: normalize again instead of silently ignoring keys.
      markKeypadNeedsCalibration("UNKNOWN_KEY_PAIR");
    }
    keypadEmittedPair = keypadCandidatePair;
  } else if (keypadCandidatePair == -1) {
    keypadEmittedPair = -1;
  } else if (keypadCandidatePair == -2 && keypadEmittedPair != -2) {
    Serial.println("[KEYPAD] Nhieu phim cung luc.");
    keypadEmittedPair = -2;
  } else if (keypadCandidatePair == -3 && keypadEmittedPair != -3) {
    Serial.println("[KEYPAD] Loi giao tiep I2C voi PCF8574T.");
    keypadEmittedPair = -3;
  }
}

static mfsetup::Entry setupPortalEntryDecision() {
  // A durable offline queue may wait; an in-flight workflow may not be interrupted.
  // A read-only OTA check is waited out (mesflow_setup_entry_policy.h).
  mfsetup::Inputs in;
  in.readyOrOffline = uiState == UiState::READY || uiState == UiState::OFFLINE;
  in.workflowActive = rt.hasWorker || rt.hasOperation || rt.activeSessionId != 0 || openOpCount != 0 ||
      deferredFinishReset || pendingWebCommandReady;
  in.pendingTransaction = hasPendingTransaction();
  in.scannerFrame = scannerFrameLength != 0;
  in.keypadService = keypadTestActive || keypadCalibrationRequested || keypadCalibrationInProgress;
  in.otaInstall = otaInstallInProgress;
  in.otaUpdateStaged = otaAvailableSince != 0;
  in.otaCheckRunning = otaCheckTaskRunning;
  portENTER_CRITICAL(&otaSleepMux);
  in.otaReservationHeld = otaSleepGate.ota || otaSleepGate.sleeping || otaSleepGate.setup;
  portEXIT_CRITICAL(&otaSleepMux);
  return mfsetup::decide(in);
}

static bool setupPortalEntryAllowed() { return setupPortalEntryDecision() == mfsetup::Entry::ALLOW; }

static void cancelSetupPortal() {
  if (!setupPortalActive) return;
  captiveDns.stop();
  setupWeb.stop();
  setupCancelNonce[0] = '\0';
  setupCancelRequested = false;
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  // Asynchronous: never trap the operator in connectWifi's 20-second wait.
  if (WIFI_SSID[0]) wifiStartStation(WIFI_SSID, WIFI_PASSWORD);
  wifiSetupHoldActive = wifiSetupHoldTriggered = false;
  wifiSetupHoldStartedAt = 0;
  recoveryCountdownShown = -1;
  setupKeyReleaseRequired = setupTouchReleaseRequired = true;
  setupTouchTracking = cancelTouchActive = false;
  keypadCandidatePair = keypadEmittedPair = -1;
  keypadCandidateSince = millis();
  lastUserActionAt = millis();
  rt.online = false;
  offlineMode = true;
  setupPortalActive = false;
  setUi(UiState::OFFLINE);
  drawFooter("GIỮ *: KHÔI PHỤC", "");
  setupResumePending = true;
  portENTER_CRITICAL(&otaSleepMux);
  otaSleepGate.endSetup();
  portEXIT_CRITICAL(&otaSleepMux);
  Serial.println("[SETUP PORTAL] CANCEL: configuration unchanged");
}

// Keypad while a setup entry waits or its refusal notice shows. Any key
// dismisses the notice (and then acts normally). While waiting, only a cancel
// key acts and nothing reaches the menu or production. Returns true if consumed.
static bool handleSetupEntryWaitKey(char key) {
  setupRefusalShownAt = 0;
  if (!setupEntryDeferred.active) return false;
  if (key == '#' || key == '*' || key == '4') {
    setupEntryDeferred.cancel();
    Serial.println("[SETUP PORTAL] WAIT cancelled by operator");
    redrawSetupEntryOwner();
  }
  return true;
}

// loopTask: open a waiting setup entry once the OTA check ends; expire the
// refusal notice back to the screen that asked (menu, maintenance, production).
static void serviceSetupEntry() {
  switch (mfsetup::tick(setupEntryDeferred, otaCheckTaskRunning, millis())) {
    case mfsetup::Tick::RETRY_ENTRY: {
      const char* reason = setupEntryDeferred.reason;
      Serial.println("[SETUP PORTAL] OTA check ended; retrying entry");
      startSetupPortal(reason);   // re-evaluates every safety guard
      break;
    }
    case mfsetup::Tick::TIMED_OUT:
      showSetupEntryRefusal(mfsetup::Entry::WAIT_OTA_CHECK);
      break;
    default: break;
  }
  if (setupRefusalShownAt && !setupPortalActive &&
      millis() - setupRefusalShownAt >= mfsetup::REFUSAL_NOTICE_MS) {
    setupRefusalShownAt = 0;
    redrawSetupEntryOwner();
  }
}

static void serviceSetupPortalInput() {
  // Drop scanner bytes collected during setup; never dispatch production scans.
  for (unsigned i = 0; i < 2048 && ScannerSerial.available() > 0; ++i) ScannerSerial.read();
  scannerFrameLength = 0;
  if (keypadAvailable && keypadMappingReady && millis() - keypadLastPollAt >= 12) {
    keypadLastPollAt = millis();
    const int pair = scanKeypadPair();
    if (pair != keypadCandidatePair) {
      keypadCandidatePair = pair;
      keypadCandidateSince = millis();
    } else if (millis() - keypadCandidateSince >= 40) {
      if (pair == -1) {
        setupKeyReleaseRequired = false;
        keypadEmittedPair = -1;
      } else if (!setupKeyReleaseRequired && pair >= 0 && pair != keypadEmittedPair) {
        keypadEmittedPair = pair;
        if (keypadPairToKey(static_cast<uint8_t>(pair)) == '#') setupCancelRequested = true;
      }
    }
  }
  uint16_t x = 0, y = 0;
  const bool down = readTouchPoint(x, y);
  if (setupTouchReleaseRequired) {
    if (!down) setupTouchReleaseRequired = false;
  } else if (!down) {
    setupTouchTracking = false;
  } else if (!pointIn(x, y, SETUP_BACK_X, SETUP_BACK_Y, SETUP_BACK_W, SETUP_BACK_H)) {
    setupTouchTracking = false;
    setupTouchReleaseRequired = true;  // sliding into Back is not a new press
  } else if (!setupTouchTracking) {
    setupTouchTracking = true;
    setupTouchSince = millis();
  } else if (millis() - setupTouchSince >= 60) {
    setupCancelRequested = true;
  }
  if (setupCancelRequested) cancelSetupPortal();
}

static mfroam::RoamTracker wifiRoam;
static mfroam::NoIpTracker wifiNoIp;
static uint8_t wifiNoIpBssid[6] = {};

// A proactive switch (higher-priority SSID or same-SSID roam) drops the link
// for a moment: only when nothing is in flight or waiting -- no pending
// transaction, no queued offline event, no scanner bytes, no recent operator
// action, no catalog job, no OTA. A real disconnect never waits for this.
static bool wifiProactiveSwitchAllowed() {
  return WiFi.status() == WL_CONNECTED && uiState == UiState::READY && !hasPendingTransaction() &&
         countPendingOfflineEvents() == 0 && scannerFrameLength == 0 && ScannerSerial.available() == 0 &&
         !(lastUserActionAt && millis() - lastUserActionAt < 1500UL) && !catalogJobBusy() &&
         !otaCheckTaskRunning && !otaInstallInProgress;
}

// Connected-state Wi-Fi housekeeping, one async scan at most:
//  * back to a higher-priority configured SSID (every WIFI_PRIMARY_RECHECK_MS);
//  * same-SSID roam: RSSI < -75 dBm for 30 s, candidate >= 15 dB stronger,
//    120 s cooldown (mesflow_wifi_roam_policy.h). The reconnect is unpinned:
//    the driver's all-channel scan joins the strongest AP of the SSID.
static void serviceWifiPreferredNetwork() {
  if(safeDegradedMode)return;
  if (WiFi.status() != WL_CONNECTED) return;
  wifiRoam.observe(millis(), WiFi.RSSI());
  const bool preferredApplies = wifiSlot != 0 && wifiExtraNetworks();
  if (wifiScanOwner != WifiScanOwner::PREFERRED) {
    if (wifiScanOwner != WifiScanOwner::NONE) return;
    if (uiState != UiState::READY || millis() - stateEnteredAt < 20000 || hasPendingTransaction()) return;
    const uint32_t now = millis();
    const bool preferredDue = preferredApplies && now - wifiPreferredCheckAt >= WIFI_PRIMARY_RECHECK_MS;
    const bool roamDue = wifiSlotSsid(wifiSlot)[0] && wifiRoam.scanDue(now);
    if (!preferredDue && !roamDue) return;
    if (preferredDue) wifiPreferredCheckAt = now;
    if (roamDue) wifiRoam.noteScan(now);
    wifiScanStart(WifiScanOwner::PREFERRED);
    return;
  }
  const int16_t n = wifiScanPoll(WifiScanOwner::PREFERRED);
  if (n < 0) return;   // running, failed or abandoned
  const int8_t pick = preferredApplies ? pickKnownNetwork(n) : -1;
  uint8_t current[6] = {};
  const bool haveCurrent = WiFi.BSSID(current) != nullptr;
  uint8_t candidate[6] = {};
  int32_t candidateRssi = -127;
  const bool haveCandidate = wifiScanBestSameSsid(n, wifiSlot, haveCurrent ? current : nullptr, candidate, candidateRssi);
  WiFi.scanDelete();
  if (!wifiProactiveSwitchAllowed()) return;
  if (pick >= 0 && pick < wifiSlot) {
    Serial.printf("[NETWORK] Higher-priority WiFi returned; switching to priority %d\n", pick + 1);
    wifiRoam.noteSwitch(millis());
    wifiBeginSlot(pick);
    return;
  }
  const int32_t rssi = WiFi.RSSI();
  if (!wifiRoam.shouldSwitch(millis(), rssi, haveCandidate, candidateRssi)) return;
  Serial.printf("[NETWORK] Roam: RSSI %ld dBm weak >= %lus; another AP of the same SSID at %ld dBm -> reconnect\n",
                static_cast<long>(rssi), static_cast<unsigned long>(mfroam::ROAM_WEAK_MS / 1000),
                static_cast<long>(candidateRssi));
  wifiRoam.noteSwitch(millis());
  wifiBeginSlot(wifiSlot);
}

// ---- Hooks for the disconnected branch of maintainConnection() ----------
static bool wifiScanBusy() { return wifiScanOwner != WifiScanOwner::NONE; }
static bool wifiNoIpScanPending() { return wifiScanOwner == WifiScanOwner::NO_IP; }
// Link down: restart the roam window; a connected-state scan cut short by the
// outage is dropped, never acted on later.
static void wifiNoteLinkDown() {
  wifiRoam.reset();
  if (wifiScanOwner == WifiScanOwner::PREFERRED && wifiScanPoll(WifiScanOwner::PREFERRED) >= 0) WiFi.scanDelete();
}
// Link up: DHCP strikes cleared; a leftover DHCP-retry scan is discarded.
static void wifiNoteLinkUp() {
  wifiNoIp.reset();
  if (wifiScanOwner == WifiScanOwner::NO_IP && wifiScanPoll(WifiScanOwner::NO_IP) >= 0) WiFi.scanDelete();
}
// DHCP-failure retry, once its async scan finished: ONE attempt on the
// strongest OTHER AP of the same SSID (BSSID pinned for that attempt only; the
// next reconnect check starts unpinned). Returns true once it acted.
static bool wifiServiceNoIpScan() {
  const int16_t n = wifiScanPoll(WifiScanOwner::NO_IP);
  if (n == WIFI_SCAN_RUNNING) return false;
  uint8_t other[6] = {};
  int32_t otherRssi = -127;
  const bool haveOther = n > 0 && wifiScanBestSameSsid(n, wifiSlot, wifiNoIpBssid, other, otherRssi);
  if (n >= 0) WiFi.scanDelete();
  if (haveOther) wifiBeginSlot(wifiSlot, other);
  else WiFi.reconnect();
  return true;
}
// The bounded reconnect request (every WIFI_RECONNECT_INTERVAL_MS while down).
// Associated but still no IP on consecutive checks = DHCP/L3 failure on this
// AP: look for another AP of the same SSID (async, no loop block). Otherwise a
// plain reconnect -- unpinned if the last attempt was a one-AP pin.
static void wifiReconnectTick() {
  wifi_ap_record_t ap;
  const bool associated = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  if (wifiNoIp.check(associated) && wifiScanStart(WifiScanOwner::NO_IP)) {
    memcpy(wifiNoIpBssid, ap.bssid, 6);
    Serial.println("[NETWORK] Associated without IP (DHCP); scanning for another AP of the same SSID");
    return;
  }
  if (wifiStationPinned) wifiBeginSlot(wifiSlot);   // never keep a one-attempt BSSID
  else WiFi.reconnect();
}

// Recheck hardware input at the actual dispatch boundary, including UART bytes
// which arrived after readScannerCommands(). No HTTP or filesystem work here.
static bool tryStartBackgroundWork(mfbackground::Work work) {
  const uint32_t now = millis();
  const mfbackground::Inputs inputs{
      scannerFrameLength > 0 || ScannerSerial.available() > 0,
      mfbackground::keypadPending(keypadAvailable, keypadMappingReady, keypadCandidatePair, keypadEmittedPair),
      (lastUserActionAt && now - lastUserActionAt < 1500UL) ||
          (lastWebCommandAcceptedAt && now - lastWebCommandAcceptedAt < 1500UL),
      otaCheckTaskRunning || otaInstallInProgress,
      safeDegradedMode || setupPortalActive || maintenanceMode || keypadTestActive ||
          keypadCalibrationRequested || keypadCalibrationInProgress || recoveryMenuActive,
  };
  return backgroundTurn.tryStart(work, inputs, now);
}

struct BackgroundWorkTiming {
  ~BackgroundWorkTiming() { backgroundTurn.finish(millis()); }
};

static void serviceHeartbeatIfDue(bool businessSyncPending) {
  const uint32_t now = millis();
  const bool recentOperatorAction = lastUserActionAt && now - lastUserActionAt < 1500UL;
  const mflink::HeartbeatScheduleInputs inputs{
      WiFi.status() == WL_CONNECTED,
      rt.bound,
      safeDegradedMode,
      now - lastHeartbeatAt >= HEARTBEAT_MS,
      businessSyncPending,
      scannerFrameLength > 0 || ScannerSerial.available() > 0,
      !canSendHeartbeat() || recentOperatorAction,
      otaCheckTaskRunning || otaInstallInProgress,
      false,  // maintainConnection() is the sole foreground HTTP owner here.
  };
  if (mflink::shouldScheduleHeartbeat(inputs) && tryStartBackgroundWork(mfbackground::Work::HEARTBEAT)) {
    BackgroundWorkTiming timing;
    sendHeartbeat();
  }
}

void maintainConnection() {
  if(safeDegradedMode)return;
  static uint32_t lastWifiAttempt = 0;
  static uint32_t lastSsidSwitchAt = 0;
  static uint32_t disconnectObservedAt = 0;
  constexpr uint32_t WIFI_TRANSIENT_GRACE_MS = 12000;
  constexpr uint32_t WIFI_RECONNECT_INTERVAL_MS = 20000;

  const bool connected = WiFi.status() == WL_CONNECTED;
  if (!connected) {
    otaLinkReady = false;
    if (!disconnectObservedAt) disconnectObservedAt = millis();
    const uint32_t disconnectedFor = millis() - disconnectObservedAt;

    // Ignore short status transitions caused by closing an HTTP socket. This
    // prevents FINISH from flashing a Wi-Fi error and restarting the station.
    if (disconnectedFor < WIFI_TRANSIENT_GRACE_MS) return;

    recordServerResult(false,true,-99,"WIFI");
    if (!wifiLostAt) {
      wifiLostAt = disconnectObservedAt;
      // Count it only once per outage, and only after the transient grace
      // period above -- a status blip while an HTTP socket closes is not an
      // outage and must not inflate this counter (that distinction is the
      // whole reason WIFI_TRANSIENT_GRACE_MS exists).
      if (wifiDropCount < 65535) wifiDropCount++;
      lastWifiDropAt = disconnectObservedAt;
    }
    if (!offlineMode && millis() - wifiLostAt >= OFFLINE_ENTER_AFTER_MS) {
      offlineMode = true;
      Serial.println("[NETWORK] Chuyen sang OFFLINE sau 45 giay mat mang.");
      if (uiState == UiState::READY) drawReady(0);
    }

    wifiNoteLinkDown();
    if (wifiNoIpScanPending()) {
      if (wifiServiceNoIpScan()) lastWifiAttempt = millis();
      return;
    }
    // Never call WiFi.disconnect() here: it turns a transient status change
    // into a real disconnect. Let the ESP-IDF auto reconnect first, then issue
    // a non-destructive reconnect request at a controlled interval.
    if (wifiExtraNetworks() && disconnectedFor >= WIFI_SWITCH_AFTER_MS && !wifiScanBusy() &&
        (!lastSsidSwitchAt || millis() - lastSsidSwitchAt >= WIFI_SWITCH_AFTER_MS)) {
      if (!tryStartBackgroundWork(mfbackground::Work::WIFI_SCAN)) return;
      BackgroundWorkTiming timing;
      lastSsidSwitchAt = millis();
      esp_task_wdt_reset();
      const int16_t n = WiFi.scanNetworks(false, true);
      const int8_t pick = n > 0 ? pickKnownNetwork(n) : -1;
      WiFi.scanDelete();
      int8_t target = pick;
      if (target < 0 || target == wifiSlot) {
        bool configured[mfwifi::SLOT_COUNT];
        wifiUsableSlots(configured);
        target = mfwifi::nextConfiguredNetwork(configured, wifiSlot);
      }
      if (target >= 0 && target < mfwifi::SLOT_COUNT && wifiSlotSsid(target)[0] && target != wifiSlot) {
        Serial.printf("[NETWORK] WiFi outage %lu ms -> trying configured priority %d\n",
                      static_cast<unsigned long>(disconnectedFor), target + 1);
        wifiBeginSlot(target);
      }
      esp_task_wdt_reset();
      return;
    }
    if (millis() - lastWifiAttempt >= WIFI_RECONNECT_INTERVAL_MS) {
      lastWifiAttempt = millis();
      Serial.printf("[NETWORK] WiFi mat %lu ms, yeu cau reconnect. status=%d\n",
                    static_cast<unsigned long>(disconnectedFor),
                    static_cast<int>(WiFi.status()));
      wifiReconnectTick();
    }
    return;
  }
  wifiNoteLinkUp();

  // Close out a confirmed outage exactly once, before wifiLostAt is cleared.
  if (wifiLostAt) {
    lastWifiRecoveredAt = millis();
    const uint32_t outage = lastWifiRecoveredAt - wifiLostAt;
    if (outage > longestWifiOutageMs) longestWifiOutageMs = outage;
    Serial.printf("[NETWORK] WiFi tro lai sau %lu ms (lan mat thu %u).\n",
                  static_cast<unsigned long>(outage), static_cast<unsigned>(wifiDropCount));
  }
  disconnectObservedAt = 0;
  wifiLostAt = 0;
  if(serverLinkState==ServerLinkState::WIFI_DOWN)serverLinkState=ServerLinkState::UNKNOWN;
  rt.online=serverLinkState==ServerLinkState::AVAILABLE;
  if (!rt.bound && AUTO_BIND) {
    static uint32_t lastBindAttempt = 0;
    if (millis() - lastBindAttempt >= 15000) {
      if (!tryStartBackgroundWork(mfbackground::Work::BIND)) return;
      BackgroundWorkTiming timing;
      lastBindAttempt = millis();
      const bool boundNow = bindKiosk();
      if (!boundNow && uiState == UiState::BINDING) setUi(UiState::READY);
    }
    // Do not block scanner/UI while waiting for station binding.
    return;
  }
  // A newly restored MES link gets an immediate OTA check only when no
  // existing poll owns the reservation (including its completion window).
  noteOtaLinkReady();
  // Do not start background network/flash work while scanner input or a
  // just-completed operator action is being handled by the foreground loop.
  if(scannerFrameLength>0||(lastUserActionAt&&millis()-lastUserActionAt<1500UL))return;
  if (rt.bound && hasPendingTransaction()) {
    rt.online = false;
    if (millis() - lastPendingRetryAt >= PENDING_RETRY_MS) {
      if (!tryStartBackgroundWork(mfbackground::Work::PENDING_RETRY)) return;
      BackgroundWorkTiming timing;
      lastPendingRetryAt = millis();
      syncPendingTransaction(false);
    }
    else serviceHeartbeatIfDue(true);
    return;
  }
  uint16_t queued = countPendingOfflineEvents();
  if (rt.bound && queued > 0) {
    rt.online = false;
    offlineMode = true; // remain visibly offline/syncing until durable ACKs complete
    static const uint32_t retryDelays[] = {5000,10000,30000,60000,120000};
    if (!offlineNextSyncAt || static_cast<int32_t>(millis()-offlineNextSyncAt)>=0) {
      if (!tryStartBackgroundWork(mfbackground::Work::OFFLINE_SYNC)) return;
      BackgroundWorkTiming timing;
      lastOfflineSyncAt = millis();
      if(syncOneOfflineEvent()) offlineSyncFailures=0; else if(offlineSyncFailures<4) offlineSyncFailures++;
      const uint32_t base=retryDelays[min<uint8_t>(offlineSyncFailures,4)];
      const uint32_t jitter=base/10U+(esp_random()%(base/10U+1U));
      offlineNextSyncAt=millis()+base+jitter;
      if (countPendingOfflineEvents() == 0) {
        offlineNextSyncAt=0;
        offlineMode = false;
        Serial.println("[OFFLINE SYNC] Queue da dong bo het; tro lai ONLINE.");
        compactEventLogIfNeeded();
        rt.online = serverLinkState == ServerLinkState::AVAILABLE && !safeDegradedMode;
        if (uiState == UiState::READY) drawReady(0);
      } else rt.online = false;
    } else serviceHeartbeatIfDue(true);
    return;
  }
  offlineMode = false;
  rt.online = serverLinkState == ServerLinkState::AVAILABLE && !safeDegradedMode;
  if(rt.bound&&uiState==UiState::READY&&!hasPendingTransaction()&&countPendingOfflineEvents()==0){
    const uint32_t sinceOk=millis()-lastCatalogAutoRefreshAt;
    const bool empty=workerCacheCount==0||operationCacheCount==0;
    const bool due=!lastCatalogAutoRefreshAt||sinceOk>=6UL*60UL*60UL*1000UL||(empty&&sinceOk>=CATALOG_EMPTY_RETRY_MS);
    if(due&&!catalogJobBusy()&&(!lastCatalogAutoAttemptAt||millis()-lastCatalogAutoAttemptAt>=CATALOG_FAIL_RETRY_MS)&&
       scannerFrameLength==0&&ScannerSerial.available()==0&&(!lastUserActionAt||millis()-lastUserActionAt>=10000UL)){
      if (!tryStartBackgroundWork(mfbackground::Work::CATALOG)) return;
      BackgroundWorkTiming timing;
      lastCatalogAutoAttemptAt=millis();String message;uint16_t workers=0,operations=0;
      // PSRAM boards refresh on the background catalog task (#50); the result is
      // applied by serviceCatalogJob() at the next idle loop point.
      if(startCatalogRefreshAsync(message)){Serial.printf("[OFFLINE] snapshot refresh %s\n",message.c_str());}
      else if(!psramFound()&&refreshCatalogFromMes(message,workers,operations)){lastCatalogAutoRefreshAt=millis();Serial.printf("[OFFLINE] snapshot revision=%s workers=%u operations=%u\n",offlineSnapshotRevision,workers,operations);}
      else Serial.printf("[OFFLINE] snapshot refresh failed: %s\n",message.c_str());
    }
  }
  if (rt.bound && uiState==UiState::READY && scannerFrameLength==0 && ScannerSerial.available()==0 &&
      (!lastUserActionAt||millis()-lastUserActionAt>=1500UL) && canSendHeartbeat())
    serviceHeartbeatIfDue(false);
  // Yield back to physical input after one synchronous background operation.
  // Do not also start the existing OTA task in that same loop turn.
  if (backgroundTurn.used()) return;
  scheduleOtaCheck();
  serviceWifiPreferredNetwork();
}

// ============================================================
// Arduino setup/loop
// ============================================================
void setup() {
#if defined(MESFLOW_PROFILE_JC4827_COMPILE_ONLY)
  // This target is deliberately non-operational if someone accidentally
  // loads it. It exercises the full application link, then initializes only
  // the documented display and halts before NVS, Wi-Fi, auth or MES traffic.
  Serial.begin(115200);
  pinMode(MESFLOW_JC_DISPLAY_BL, OUTPUT);
  digitalWrite(MESFLOW_JC_DISPLAY_BL, LOW);
  const bool displayStarted = tft.begin(40000000);
  digitalWrite(MESFLOW_JC_DISPLAY_BL, HIGH);
  tft.setRotation(LCD_ROTATION);
  tft.setTextWrap(false);
  tft.fillScreen(C_BG);
  tft.setTextColor(C_TEXT, C_BG);
  tft.setTextSize(2);
  tft.setCursor(12, 24);
  tft.println("COMPILE ONLY");
  tft.setTextSize(1);
  tft.setCursor(12, 58);
  tft.println("JC4827W543 NV3041A");
  tft.setCursor(12, 78);
  tft.println("Peripheral inputs disabled");
  Serial.printf("[TEST ONLY] display_begin=%s geometry=%dx%d UI_LAYOUT=UNACCEPTED; halted before NVS/WiFi/MES\n",
                displayStarted ? "OK" : "FAIL", tft.width(), tft.height());
  while (true) delay(1000);
#else
  // Capture BEFORE anything else can reset it. This is the one fact that
  // separates "the watchdog below force-rebooted us" (TASK-WDT) from "the
  // supply sagged when the scanner lit up" (BROWNOUT) from "somebody power
  // cycled it" (POWERON) -- see the FORENSICS block near wifiDropCount.
  bootResetReason = esp_reset_reason();
  bootAtMs = millis();
  otaBootPrepare();
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  // HWCDC console: bound TX so an enumerated-but-unread USB port cannot stall
  // loop() ~2 s per print (see mesflow_usb_console_tx_policy.h).
  mfconsole::beginBoundedConsole(Serial, 115200);
#else
  Serial.begin(115200);
#endif
  NetworkPhaseRecord priorNetworkPhase{};
  previousBootNetworkPhaseValid = readNetworkPhase(priorNetworkPhase);
  if (previousBootNetworkPhaseValid) {
    previousBootNetworkPhase = priorNetworkPhase;
    Serial.printf("[NETWORK PHASE PREVIOUS] phase=%s request=%s reset=%s\n",
                  networkPhaseName(priorNetworkPhase.phase), networkRequestName(priorNetworkPhase.request),
                  resetReasonName(bootResetReason));
  }
  setNetworkPhase(NetworkPhase::IDLE, NetworkRequestKind::UNKNOWN);

  // DNS requests are pre-resolved by the low-priority worker before HTTPClient
  // is allowed to connect. The main task has a 1.2s wait deadline; a stalled
  // resolver fails closed for that request and remains visible in the health
  // phase fields. HTTP/TLS and catalog body reads are still synchronous and
  // are measured separately; this does not prove the cause of an earlier WDT.
  esp_task_wdt_config_t wdtConfig;
  wdtConfig.timeout_ms = 40000;
  wdtConfig.idle_core_mask = 0;
  wdtConfig.trigger_panic = true;
  esp_err_t wdtResult=esp_task_wdt_init(&wdtConfig);
  if (wdtResult == ESP_ERR_INVALID_STATE) {
    // Already initialized by the framework's own default config; adopt our
    // timeout instead of erroring out.
    wdtResult=esp_task_wdt_reconfigure(&wdtConfig);
  }
  if(wdtResult==ESP_OK){
    const esp_err_t addResult=esp_task_wdt_add(NULL);
    const esp_err_t statusResult=addResult==ESP_OK?ESP_OK:esp_task_wdt_status(NULL);
    mainTaskWdtReady=addResult==ESP_OK||statusResult==ESP_OK;
    if(!mainTaskWdtReady)Serial.printf("[WDT] main task subscription failed err=%d\n",(int)addResult);
  }else Serial.printf("[WDT] init/reconfigure failed err=%d; reset protection unavailable\n",(int)wdtResult);

  recordBootHealth();
  Serial.printf("[BOOT] count=%lu abnormal_streak=%u safe_mode=%s task_wdt=%s\n",
                (unsigned long)kioskBootCount,(unsigned)abnormalBootStreak,
                safeDegradedMode?"YES":"NO",mainTaskWdtReady?"READY":"UNAVAILABLE");
  Serial.printf("[DNS] resolver_worker=%s deadline_ms=%lu\n",
                ensureDnsResolver() ? "READY" : "UNAVAILABLE",
                static_cast<unsigned long>(DNS_RESOLVE_TIMEOUT_MS));
  loadKioskSleep();
  recordTimerWake();
  Serial.printf("[KIOSK SLEEP] wake_cause=%d schedule=%s\n",int(esp_sleep_get_wakeup_cause()),kioskSleep.enabled ? "ON" : "OFF");
  loadScannerRestConfig();
  configTime(7 * 3600, 0, "pool.ntp.org", "time.google.com");
  pinMode(SCANNER_RX_PIN, INPUT_PULLUP);
  ScannerSerial.setRxBufferSize(1024);
  {
    Preferences p; p.begin("mesflow_cfg", true);
    const uint32_t stored = p.getUInt("scan_baud", 0);
    const bool saved = validScannerBaud(stored);
    scannerUartPolicy.configure(saved && p.getBool("scan_manual", false), saved);
    p.end();
    if (saved) scannerBaud = stored;
  }
  ScannerSerial.begin(scannerBaud, SERIAL_8N1, SCANNER_RX_PIN, -1);
  ScannerSerial.onReceiveError(onScannerReceiveError);
  delay(100);
  while (ScannerSerial.available() > 0) ScannerSerial.read();
  delay(800);
  Serial.printf("\n[SERIAL READY] %s - baud 115200\n", APP_VERSION);
  // Name it, don't just number it: this line is what somebody reads back
  // over serial (or photographs) after a field reset, and "reset_reason=6"
  // means nothing to anyone standing at the machine. 6 = TASK-WDT (the 40s
  // safety net above fired on a blocked network call), 9 = BROWNOUT (supply
  // sag), 1 = POWERON (power cut / plug pulled), 3 = SW (our own restart).
  Serial.printf("[BOOT] reset_reason=%s (%d) free_heap=%u\n",
                resetReasonName(bootResetReason),
                static_cast<int>(bootResetReason),
                static_cast<unsigned>(ESP.getFreeHeap()));
  Serial.printf("[SCANNER READY] UART1 RX=GPIO%d TX=DISABLED baud=%lu 8N1 inverted=NO frame_timeout=%lums\n",
                SCANNER_RX_PIN,
                static_cast<unsigned long>(scannerBaud),
                static_cast<unsigned long>(SCANNER_FRAME_TIMEOUT_MS));
  Serial.println("[SCANNER WIRING] GM865 TX -> ESP GPIO44/RX; GM865 RX de trong; GND chung; VCC 5V.");

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  lcdSPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, TFT_CS);
  tft.begin(20000000);
  tft.invertDisplay(true);
  delay(20);
  tft.setRotation(LCD_ROTATION);
  if (tft.width() > tft.height()) tft.setRotation(0);
  tft.invertDisplay(true);
  tft.setTextWrap(false);
#if MESFLOW_UI_SCREENSHOT
  uiShadowFramebuffer = static_cast<uint16_t*>(heap_caps_malloc(
      static_cast<size_t>(SW) * SH * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (uiShadowFramebuffer) {
    memset(uiShadowFramebuffer, 0, static_cast<size_t>(SW) * SH * sizeof(uint16_t));
    Serial.printf("[UI CAPTURE] RGB565 shadow framebuffer=%u bytes PSRAM\n",
                  static_cast<unsigned>(static_cast<size_t>(SW) * SH * sizeof(uint16_t)));
  } else {
    Serial.println("[UI CAPTURE] Shadow framebuffer allocation failed; LCD RAMRD fallback only.");
  }
#endif
  tft.fillScreen(C_BG);
  Serial.printf("[DISPLAY] ILI9341 %dx%d rotation=%u inversion=ON bg=0x%04X primary=0x%04X\n",
                tft.width(), tft.height(), LCD_ROTATION, C_BG, C_HEADER);
  initTouch();
  initKeypad();
  bootWifiSetupRequested = detectBootWifiSetupShortcut();
  setUi(UiState::BOOT);
  lastUserActionAt = millis();
  lastLoopAliveAt = millis();

  if (!loadOrCreateDeviceIdentity()) {
    safeCopy(rt.lastError, sizeof(rt.lastError), "DEVICE_IDENTITY_INIT_FAILED");
    drawSimple("LỖI DANH TÍNH", "KHÔNG TẠO ĐƯỢC ID", "KIỂM TRA NVS", "", C_ERR);
    return;
  }

  recoverServerSwitchAtBoot();  // before ANY config read: finish or fail closed
  loadDeviceConfig();
  migrateInsecureServerUrlAtBoot();  // public http://H -> https://H, journalled, credentials kept
  // No transport downgrade: a public server is always https:// with the
  // compiled CA (serverUrlAcceptable); a build without a CA cannot talk to it.
  if (SERVER_BASE[0] && !hasServerConfig()) {
    safeCopy(rt.lastError, sizeof(rt.lastError), "SERVER_URL_INSECURE");
    Serial.printf("[CONFIG ERROR] Server URL %s refused: public servers must use https://\n", SERVER_BASE);
  }
  Serial.printf("[CONFIG] SSID=%s server=%s device=%s station=%s identity=%s\n",
                WIFI_SSID[0] ? WIFI_SSID : "<NOT SET>",
                SERVER_BASE[0] ? SERVER_BASE : "<NOT SET>", DEVICE_ID, STATION_CODE, DEVICE_UUID);

  // Missing service configuration never opens the maintenance AP automatically.
  if (!hasServerConfig()) {
    safeCopy(rt.lastError, sizeof(rt.lastError), "SERVER_URL_NOT_CONFIGURED");
    Serial.println("[CONFIG ERROR] Chua cau hinh MES Server URL.");
    setUi(UiState::OFFLINE);
  }

  prefs.begin("mesflow", true);
  String storedToken = prefs.getString("token", "");
  String storedStation = prefs.getString("station", "");
  prefs.end();
  // On boards previously bound by another release, the approved station may
  // be saved in mesflow but not mesflow_cfg. Restore only with a stored token.
  if (storedToken.length() && storedStation.length() &&
      storedStation != STATION_CODE && storedStation.length() < sizeof(STATION_CODE)) {
    bool opened = prefs.begin("mesflow_cfg", false);
    bool written = opened && prefs.putString("station", storedStation) > 0;
    if (opened) prefs.end();
    if (written) {
      safeCopy(STATION_CODE, sizeof(STATION_CODE), storedStation.c_str());
      Serial.println("[CONFIG] Restored approved kiosk station from NVS");
    } else {
      Serial.println("[CONFIG] Could not restore approved station");
    }
  }

  demoGoodQty = 0;
  demoReworkQty = 0;
  demoDefectQty = 0;
  bootId = esp_random();
  Serial.printf("[MEM] Internal heap free=%u; PSRAM found=%s total=%u free=%u\n",
                static_cast<unsigned>(ESP.getFreeHeap()),
                psramFound() ? "YES" : "NO",
                static_cast<unsigned>(ESP.getPsramSize()),
                static_cast<unsigned>(ESP.getFreePsram()));
  allocateOfflineBuffers();
  fsReady = LittleFS.begin(false);
  if (fsReady && !recoverEventLogCompaction()) {
    fsReady = false;
    Serial.println("[STORAGE] STORAGE_RECOVERY_FAILED; LittleFS preserved and queue writes disabled");
  }
  if (fsReady && !recoverActionQueueFiles())
    Serial.println("[STORAGE] TELEMETRY_QUEUE_RECOVERY_FAILED; files preserved and telemetry writes paused");
  prefs.begin("mesflow", true);
  clientEventCounter = prefs.getULong("evt_counter", 0);
  safeCopy(offlineSnapshotRevision,sizeof(offlineSnapshotRevision),prefs.getString("snap_rev","unknown").c_str());
  prefs.end();
  clientEventCounterLimit = clientEventCounter;
  clientEventIdsReady = reserveClientEventIdBlock();
  if (!clientEventIdsReady) Serial.println("[TELEMETRY] durable device event IDs unavailable; queue-only telemetry disabled");
  emitActionEvent("KIOSK_BOOT", "SYSTEM", "SUCCESS");
  if (!fsReady) Serial.println("[OFFLINE] LittleFS mount FAIL; offline mode disabled.");
  else if (!offlineBuffersReady) Serial.println("[OFFLINE] PSRAM buffers unavailable; online mode only.");
  else { loadOfflineStorage(); compactEventLogIfNeeded(); recoverOfflineSessionIntents(); }
  loadPendingTransaction();
  applyDataOriginPolicyAtBoot();

  prefs.begin("mesflow", true);
  const String storedTokenServer = prefs.getString("token_srv", "");
  prefs.end();
  if (!serverSwitchFailClosed && hasServerConfig() && storedToken.length() && storedStation == STATION_CODE &&
      mfcred::tokenUsableFor(true, storedTokenServer.c_str(), SERVER_BASE)) {
    safeCopy(rt.kioskToken, sizeof(rt.kioskToken), storedToken.c_str());
    rt.bound = true;
    if (!storedTokenServer.length()) saveCurrentCredential();  // pre-5.6.6 NVS: record issuing server once
    Serial.println("Da nap kiosk token tu NVS.");
  } else if (storedToken.length()) {
    Serial.println("[CRED] Token trong NVS thuoc server khac; chua bind voi server hien tai (token van duoc giu).");
  }

  if(safeDegradedMode){
    rt.online=false;setUi(UiState::OFFLINE);
    drawSimple("SAFE MODE","Da tam dung mang nen","Nhat ky va NVS duoc giu","USB maintenance de kiem tra",C_WARN);
    Serial.println("[SAFE MODE] background network disabled after repeated WDT/panic reset; use maintenance command safe-mode clear confirm after stable diagnosis");
    return;
  }

  if (!wifiAnyUsable()) {
    rt.online = false;
    setUi(UiState::OFFLINE);
    if (bootWifiSetupRequested) enterMaintenanceMode(true);
    return;
  }

  if (!connectWifi()) {
    rt.online = false;
    setUi(UiState::OFFLINE);
    if (bootWifiSetupRequested) enterMaintenanceMode(true);
    return;
  } else {
    startLanProvisioning();
  }

  if (bootWifiSetupRequested) {
    setUi(UiState::READY);
    enterMaintenanceMode(true);
    return;
  }

  if (WiFi.status() == WL_CONNECTED && AUTO_BIND && !rt.bound) {
    // Initial bind is best-effort only. A server error must not block the UI.
    // maintainConnection() retries every 15 seconds in the background.
    if (!bindKiosk()) {
      Serial.println("[STARTUP] Bind chua thanh cong; tiep tuc READY va retry nen.");
    }
  }

  if (hasPendingTransaction()) {
    setUi(UiState::SYNC_PENDING);
    lastPendingRetryAt = millis() - PENDING_RETRY_MS;
    syncPendingTransaction(false);
  } else {
    setUi(UiState::READY);
    lastHeartbeatAt = millis() - HEARTBEAT_MS;
    sendHeartbeat();
    // Boot identity ACK is sent from the OTA task once the image is marked valid.
    lastHeartbeatAt = millis();
    Serial.println("[READY] Quet the nhan vien.");
  }
 #endif
}

void loop() {
  observeScannerUartErrors();
  backgroundTurn.beginLoop();
  otaLocalSelfCheck();
  otaUiTick();
  const uint32_t loopNow=millis();
  if(lastLoopAliveAt){const uint32_t gap=loopNow-lastLoopAliveAt;if(gap>maxMainLoopGapMs)maxMainLoopGapMs=gap;}
  lastLoopAliveAt = loopNow;
  if(mainTaskWdtReady)esp_task_wdt_reset();
  serviceScannerAbCapture(); // timeout/abort/drain before every mode early return
  serviceCatalogJob();       // O(1) unless a background catalog result is waiting
  serviceLastScanDisplay();
  clearAbnormalBootStreakAfterStableHealth();

  if (keypadTestActive) {
    // Handle physical keys BEFORE any synchronous HTTP operation.
    const uint32_t now = millis();
    if (keypadTestLoopPreviousMs) {
      const uint32_t gap = now - keypadTestLoopPreviousMs;
      if (gap > keypadTestLoopMaxGapMs) keypadTestLoopMaxGapMs = gap;
    }
    keypadTestLoopPreviousMs = now;
    serviceKeypad();
    // LAN status/Stop stay reachable, but an HTTP client should not be
    // serviced on every single matrix-scan tick.
    if (millis() - keypadTestWebLastMs >= 120) {
      keypadTestWebLastMs = millis();
      serviceDeviceManagement();
      servicePendingWebCommand();
      readSerialCommands();
    }
    delay(1);
    return;
  }
  keypadTestLoopPreviousMs = 0;

  // Display the server-confirmed FINISH only after the HTTP/JSON stack
  // unwinds. Previous firmware immediately reset to READY here, giving the
  // operator no time to verify the recorded worker, operation, and quantity.
  if (deferredFinishReset) {
    deferredFinishReset = false;
    setUi(UiState::FINISH_SUCCESS);
    Serial.printf("[FINISH] confirmation screen hold=%lu ms heap=%u\n",
                  static_cast<unsigned long>(FINISH_SUCCESS_HOLD_MS),
                  static_cast<unsigned>(ESP.getFreeHeap()));
  }

  // Serve LAN Web Console first so button presses are accepted with minimal latency.
  serviceDeviceManagement();
  if (setupPortalActive) {
    serviceSetupPortalInput();
    return;  // including the cancel tick: no production touch/key/scan fall-through
  }
  serviceSetupEntry();
  serviceQrDiag();
  if (setupPortalActive) return;
  if (maintenanceMode) {
    readSerialCommands();   // USB only; restricted to 'maintenance exit'/status/help
    serviceKeypad();
    if (setupPortalActive) return;
    serviceMaintenanceMode();
    static uint32_t lastMaintenanceReconnectAt = 0;
    if (WiFi.status() != WL_CONNECTED && millis() - lastMaintenanceReconnectAt >= 10000) {
      lastMaintenanceReconnectAt = millis(); WiFi.reconnect();
    }
    delay(2);
    return;
  }
  servicePendingWebCommand();
  readSerialCommands();
  serviceRuntimeKeypadCalibration();
  if (keypadTestActive) {
    // An active hardware test must keep the keypad responsive and the test
    // screen visible, even if MESFlow is unconfigured or unreachable.
    // Never perform remote bind/heartbeat/sync or production UI redraw here.
    serviceKeypad();
    delay(2);
    return;
  }
  serviceKioskSleep();
  readScannerCommands();
  serviceKeypad();
  if (setupPortalActive) return;
  handleTouch();
  serviceStateWatchdog();
  maintainConnection();
  if (readyNetworkRedrawNeeded) {
    readyNetworkRedrawNeeded = false;
    if (uiState == UiState::READY && !hasPendingTransaction()) drawReady(0);
  }
  if (setupResumePending && (rt.online || uiState != UiState::OFFLINE)) {
    setupResumePending = false;
    if (uiState == UiState::OFFLINE) setUi(UiState::READY);
  }
  refreshDeviceIdentityDisplay();
  // Background telemetry is lowest priority. Do not let its HTTP POST delay a
  // recent Web Console command or scanner interaction.
  if (millis() - lastWebCommandAcceptedAt > 8000 &&
      tryStartBackgroundWork(mfbackground::Work::TELEMETRY)) {
    BackgroundWorkTiming timing;
    serviceActionEventQueue();
  }
  if (uiState != UiState::TOUCH_TEST) { drawTopClock(); serviceNetworkIndicator(); }

  // UI tinh: khong con chu QUET THE / QUET MA chay dau cham.
  // Man hinh chi redraw khi state thay doi de giu phong cach sach, on dinh.
  static uint8_t waitAnimationFrame = 0;

  // Show START/FINISH confirmations long enough to read, without blocking
  // network polling or drawing a countdown every second.
  if (uiState == UiState::START_SUCCESS &&
      millis() - stateEnteredAt >= START_SUCCESS_HOLD_MS) {
    releaseKioskAfterStart();
    waitAnimationFrame = 0;
  }

  if (uiState == UiState::FINISH_SUCCESS &&
      millis() - stateEnteredAt >= FINISH_SUCCESS_HOLD_MS) {
    resetForNextWorker();
    waitAnimationFrame = 0;
  }

  if (uiState == UiState::ERROR_STATE && returnToReadyAfterError &&
      millis() - stateEnteredAt >= BUSINESS_ERROR_HOLD_MS) {
    returnToReadyAfterError = false;
    rt.lastHttpStatus = 0;
    rt.lastError[0] = '\0';
    waitAnimationFrame = 0;
    setUi(UiState::READY);
    emitActionEvent("RETURN_TO_READY", "UI_STATE", "SUCCESS");
    endSessionTrace();
  }

  delay(2);
}
