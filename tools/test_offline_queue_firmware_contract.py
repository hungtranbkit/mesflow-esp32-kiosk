from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / 'esp/mesflow_app.cpp').read_text()


class OfflineQueueFirmwareContract(unittest.TestCase):
    def test_normal_boot_never_formats_littlefs(self):
        self.assertIn('fsReady = LittleFS.begin(false);', SOURCE)
        self.assertIn('STORAGE_RECOVERY_FAILED', SOURCE)
        self.assertIn('if (!LittleFS.begin(true))', SOURCE)  # explicit factory-reset command only
        self.assertNotIn('fsReady = LittleFS.begin(true);', SOURCE)

    def test_ack_journal_compacts_before_bounded_scratch_saturates(self):
        self.assertIn('mfoj::shouldCompactAckJournal(countTerminalOfflineRecords(),offlineAckCapacity)', SOURCE)
        self.assertIn('EVENT_LOG_BAK_FILE', SOURCE)
        self.assertIn('EVENT_LOG_BAD_FILE', SOURCE)
        self.assertIn('validateEventLogFile(EVENT_LOG_BAK_FILE)', SOURCE)
        self.assertIn('recoverEventLogCompaction()', SOURCE)
        self.assertIn('sessionReferencesOfflineEvent(r.eventId)', SOURCE)
        self.assertIn('!eventExistsInLog(s.startEventId) && !eventAnswered(s.startEventId)', SOURCE)

    def test_business_append_reserves_ack_space_and_fails_closed_on_corruption(self):
        self.assertIn('mfoj::canAppendRecordWithReserve(total,used,sizeof(r),reserve)', SOURCE)
        self.assertIn('countRetainedSessionTerminalRecords()', SOURCE)
        self.assertIn('compactedJournalReserve(liveRecords,sizeof(r),4096U)', SOURCE)
        self.assertIn('offlineJournalHealthy=false', SOURCE)
        self.assertIn('partial record write; journal preserved and writes paused', SOURCE)

    def test_telemetry_is_separate_bounded_and_failure_does_not_rewrite(self):
        self.assertIn('ACTION_QUEUE_MAX_BYTES = 64U * 1024U', SOURCE)
        self.assertIn('if(sent){', SOURCE)
        self.assertIn('status==400||status==422', SOURCE)
        service = SOURCE[SOURCE.index('void serviceActionEventQueue() {'):SOURCE.index('uint32_t maxStateDurationMs')]
        self.assertLess(service.index('if(sent)'), service.index('rewriteActionQueueSkippingFirst()'))
        self.assertNotRegex(service, re.compile(r'if\s*\(!sent\)[\s\S]{0,300}rewriteActionQueueSkippingFirst'))
        self.assertNotIn('queue_size"] = countPendingOfflineEvents() + actionQueueCount()', SOURCE)

    def test_telemetry_ids_use_device_uuid_and_reserved_persistent_counter_ranges(self):
        self.assertIn('mfoj::formatTelemetryId(DEVICE_UUID, clientEventCounter', SOURCE)
        self.assertIn('reserveClientEventIdBlock()', SOURCE)
        self.assertIn('nextTelemetryCounterLimit(clientEventCounter,BLOCK_SIZE,limit)', SOURCE)

    def test_watchdog_and_safe_degraded_mode_are_observable_and_recoverable(self):
        self.assertIn('wdtResult=esp_task_wdt_reconfigure(&wdtConfig)', SOURCE)
        self.assertIn('const esp_err_t statusResult=addResult==ESP_OK?ESP_OK:esp_task_wdt_status(NULL)', SOURCE)
        self.assertIn('mainTaskWdtReady=addResult==ESP_OK||statusResult==ESP_OK', SOURCE)
        self.assertIn('mfoj::shouldEnterSafeMode(abnormalBootStreak)', SOURCE)
        self.assertIn('safe-mode clear confirm', SOURCE)
        self.assertIn('safe_mode_reason', SOURCE)

    def test_background_memory_guard_has_resume_hysteresis_and_metrics(self):
        guard = (ROOT / 'esp/mesflow_background_memory_guard.h').read_text()
        self.assertIn('BACKGROUND_HEAP_DEFER_KB = 56', guard)
        self.assertIn('BACKGROUND_HEAP_RESUME_KB = 64', guard)
        self.assertIn('BACKGROUND_BLOCK_DEFER_KB = 32', guard)
        self.assertIn('BACKGROUND_BLOCK_RESUME_KB = 40', guard)
        self.assertIn('!backgroundMemoryAllowed()', SOURCE)
        self.assertIn('low_memory_deferrals', SOURCE)


if __name__ == '__main__':
    unittest.main()
