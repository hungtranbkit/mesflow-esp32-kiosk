"""Wiring contract for the #50 follow-ups (DNS admission, running heap floor,
PSRAM body download). Behaviour is proven by the host tests:
tests/host/test_bounded_dns_policy.cpp, test_bounded_dns_concurrency.cpp,
test_catalog_job.cpp (runningHeapOk), test_catalog_transfer_policy.cpp
(memoryBodyCapacity / MemorySink). These checks pin that firmware uses them.
"""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()
DNS = (ROOT / "esp/mesflow_bounded_dns_policy.h").read_text()


def _between(a: str, b: str) -> str:
    i = SOURCE.index(a)
    return SOURCE[i:SOURCE.index(b, i)]


def _job() -> str:
    return _between("static void runCatalogJob(", "static mfcatjob::Owner catalogJobOwner;")


def test_loop_task_never_waits_for_dns_admission():
    driver = _between("struct FreeRtosDnsDriver {", "static bool resolveHostAddressWithDeadline(")
    assert "xTaskGetCurrentTaskHandle() != loopTaskHandle" in driver
    assert "? DNS_BACKGROUND_ADMISSION_WAIT_MS : 0" in driver
    assert "xSemaphoreTake(dnsRequestMutex, waitMs ? pdMS_TO_TICKS(waitMs) : 0)" in driver
    assert "static_assert(DNS_BACKGROUND_ADMISSION_WAIT_MS <= mfdns::kMaxAdmissionWaitMs" in SOURCE
    # The policy clamps whatever the driver asks for.
    assert "if (admissionWaitMs > kMaxAdmissionWaitMs) admissionWaitMs = kMaxAdmissionWaitMs;" in DNS
    assert re.search(r"kMaxAdmissionWaitMs = 2500;", DNS)


def test_heap_is_rechecked_after_tls_and_during_copy_and_parse():
    job = _job()
    get = job.index("const int status = http.GET();")
    after_tls = job.index("if (!catalogHeapCheck(out)) { net.end(); catalogJobFail(out, \"fail-low-memory\"")
    copy = job.index("mfcatalog::copyBody(")
    parsed = job.index('catalogJobStage(out, "json-parsed");')
    assert get < after_tls < copy < parsed
    cancelled = job[copy:job.index("copyBuffer, mfcatalog::kCopyBufferBytes, copied);", copy)]
    assert "if (!catalogHeapCheck(out)) { lowMemory = true; return true; }" in cancelled
    assert "catalogHeapCheck(out)" in job[parsed:]
    assert '"fail-low-memory"' in job[job.index("if (written < 0 || actualLength == 0)"):]
    helper = _between("static bool catalogHeapCheck(CatalogJobOutput& out) {", "static void freeCatalogJobArrays(")
    assert "mfcatjob::runningHeapOk(freeHeap, largest)" in helper


def test_known_length_body_goes_to_psram_not_flash():
    job = _job()
    plan = job.index("mfcatalog::memoryBodyCapacity(declaredLength, ESP.getFreePsram(), kCatalogPsramReserveBytes)")
    open_w = job.index('temp = LittleFS.open(tempPath, "w");')
    assert plan < open_w
    guard = job[plan:open_w]
    assert "if (!body) {" in guard  # temp file only when no PSRAM buffer
    assert "body ? runCopy(psramSink) : runCopy(fileSink)" in job
    # Every early exit after the PSRAM allocation frees it.
    assert "if (body) heap_caps_free(body);\n    if (temp) temp.close();\n    net.end(); LittleFS.remove(tempPath);\n    catalogJobFail(out, \"fail-copy-buffer\"" in job
    fail_body = job[job.index("if (written < 0 || actualLength == 0)"):]
    assert "if (body) heap_caps_free(body);" in fail_body[:fail_body.index("return;")]
    assert "if (body) heap_caps_free(body);\n    if (input) input.close();\n    catalogJobFail(out, \"fail-json-alloc\"" in job

def test_catalog_debug_reports_job_heap_and_body_destination():
    dbg = _between("static void handleCatalogDebugApi() {", "static void handleCatalogRawApi")
    for key in ('doc["job_heap_min"]', 'doc["job_largest_block_min"]', 'doc["body_in_psram"]'):
        assert key in dbg


def test_loop_gap_during_catalog_job_is_reported():
    loop = _between("void loop() {", "serviceScannerAbCapture();")
    assert "if((catalogBusyAtLastLoopStart||catalogJobBusy())&&gap>catalogJobLoopGapMaxMs)catalogJobLoopGapMaxMs=gap;" in loop
    # the apply iteration's gap is attributed: busy flag sampled at loop start, before serviceCatalogJob()
    full = _between("void loop() {", "serviceLastScanDisplay();")
    assert full.index("catalogBusyAtLastLoopStart = catalogJobBusy();") < full.index("serviceCatalogJob();")
    assert "loopGapRecentMaxMs=loopGapWindowMaxMs" in loop
    for key in ('hardware["catalog_job_loop_gap_max_ms"]', 'hardware["main_loop_gap_recent_max_ms"]',
                'hardware["main_loop_gap_max_ms"]'):
        assert key in SOURCE
