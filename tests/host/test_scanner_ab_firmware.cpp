// Reuse the real receiver harness and its device/business boundary doubles.
#define main receiver_baseline_main
#include "test_scanner_uart_firmware.cpp"
#undef main
void eligible() {reset();maintenanceMode=true;}
void arm() {usbAbForTest("scanner-ab arm confirm");assert(scannerAbCapture.active());}
int main() {
  // All original actual-function assertions still pass with the feature off.
  assert(receiver_baseline_main()==0);
#if !MESFLOW_SCANNER_AB_DIAGNOSTIC
  eligible();usbAbForTest("scanner-ab arm confirm");assert(!scannerAbCapture.active());
  return 0;
#else
  eligible();arm();
  frame("WF|EMP|AB-SYNTHETIC");
  assert(businessCalls==0 && scannerAbCapture.active());
  clockMs+=50;readScannerCommands();
  assert(!scannerAbCapture.active());
  assert(scannerAbCapture.report().quiet.recognized==1);
  assert(scannerAbCapture.report().current.recognized==1);
  assert(nvsWrites==0 && ScannerSerial.begins==0);
  assert(logs.find("AB-SYNTHETIC")==std::string::npos);
  assert(scannerAbDraining);
  // Completed capture leaves no business/fingerprint state; resume only after quiet.
  maintenanceMode=false;clockMs+=51;readScannerCommands();
  assert(!scannerAbDraining);
  frame("WF|EMP|AB-RESUME");assert(businessCalls==1);
  for(unsigned gate=0;gate<33;++gate) {
    eligible();
    switch(gate) {
      case 0:std::strcpy(SERVER_BASE,"https://mesflow.net");break;
      case 1:std::strcpy(SERVER_BASE,"https://dev.mesflow.net.evil");break;
      case 2:maintenanceMode=false;break;
      case 3:profileSupported=false;break;
      case 4:rt.hasWorker=true;break;
      case 5:rt.hasOperation=true;break;
      case 6:pendingTransaction=true;break;
      case 7:pendingOfflineCountCache=1;break;
      case 8:pendingOfflineCountCacheValid=false;break;
      case 9:offlineJournalHealthy=false;break;
      case 10:rt.activeSessionId=1;break;
      case 11:openOpCount=1;break;
      case 12:safeDegradedMode=true;break;
      case 13:scannerSuppressed=true;break;
      case 14:scannerRestBoundaryDiscarding=true;break;
      case 15:setupPortalActive=true;break;
      case 16:otaInstallInProgress=true;break;
      case 17:otaCheckTaskRunning=true;break;
      case 18:keypadTestActive=true;break;
      case 19:recoveryMenuActive=true;break;
      case 20:enrollmentPending=true;break;
      case 21:ScannerSerial.input.push_back('X');break;
      case 22:scannerFrameObservedBytes=1;break;
      case 23:pendingWebCommandReady=true;break;
      case 24:deferredFinishReset=true;break;
      case 25:telemetryCount=1;break;
      case 26:otaAvailableSince=1;break;
      case 27:scannerAbDraining=true;break;
      case 28:fsReady=false;break;
      case 29:actionQueueHealthy=false;break;
      case 30:telemetryOpen=false;break;
      case 31:telemetryBackup=true;break;
      case 32:telemetryTemp=true;break;
    }
    usbAbForTest("scanner-ab arm confirm");assert(!scannerAbCapture.active());
    assert(nvsWrites==0 && ScannerSerial.begins==0 && businessCalls==0);
  }
  // Revocation and deadline must quarantine queued bytes, even after maintenance exit.
  for(unsigned revoke=0;revoke<5;++revoke) {
    eligible();arm();
    for(uint8_t b:std::string("WF|OPID|123\r"))ScannerSerial.input.push_back(b);
    switch(revoke) {
      case 0:maintenanceMode=false;break;
      case 1:scannerSuppressed=scannerRestScheduleSuppressed=true;break;
      case 2:setupPortalActive=true;break;
      case 3:clockMs+=30000;break;
      case 4:usbAbForTest("scanner-ab clear");break;
    }
    readScannerCommands();readScannerCommands();
    assert(!scannerAbCapture.active() && businessCalls==0);
    assert(nvsWrites==0 && ScannerSerial.begins==0);
    assert(logs.find("123")==std::string::npos);
    assert(lastScan.result==mfls::Result::NONE && lastScan.summary.preview[0]==0);
    for(uint8_t b:scannerFrame)assert(b==0);
    assert(scannerAbDraining && ScannerSerial.input.empty());
  }
  // Maintenance loop services the drain without calling the normal receiver.
  eligible();arm();frame("WF|EMP|AB-REARM");clockMs+=50;
  assert(serviceScannerAbCapture());assert(scannerAbDraining);
  usbAbForTest("scanner-ab clear");assert(scannerAbDraining);
  clockMs+=50;assert(serviceScannerAbCapture());assert(!scannerAbDraining);
  arm();assert(maintenanceMode);
  eligible();arm();
  for(unsigned i=0;i<400;++i)ScannerSerial.input.push_back('X');
  readScannerCommands();assert(ScannerSerial.input.size()==272);
  readScannerCommands();readScannerCommands();readScannerCommands();clockMs+=50;readScannerCommands();
  assert(businessCalls==0 && scannerAbCapture.report().quiet.overflows==1);
  usbAbForTest("scanner-ab clear");assert(scannerAbCapture.report().status==mfscanab::Status::NONE);
  std::puts("Actual scanner A/B USB hook, DEV/idle gates, quarantine, bounded reads and off path: PASS");
  return 0;
#endif
}
