"""Compile actual firmware cache/session functions with an in-memory LittleFS.

Set B06_CONTAINER_TESTS=1 on constrained HP to execute static binaries in a
network-disabled disposable container. No firmware, device or DB is involved.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()


def between(start, end):
    return SOURCE.split(start, 1)[1].split(end, 1)[0]


class OperationCacheFirmware(unittest.TestCase):
    def test_real_storage_and_session_compatibility(self):
        types = "constexpr uint32_t OFF_MAGIC" + between(
            "constexpr uint32_t OFF_MAGIC", "// Large offline buffers")
        types += "struct OpenOp {" + between("struct OpenOp {", "OpenOp openOps[")
        functions = "uint32_t fnv1a32" + between("uint32_t fnv1a32", "uint32_t pendingChecksum")
        functions += "uint32_t objectChecksum" + between("uint32_t objectChecksum", "uint32_t currentEpoch")
        functions += "template<typename T> bool saveArray" + between(
            "template<typename T> bool saveArray", "void loadOfflineStorage")
        functions += "void cacheOperationNow" + between("void cacheOperationNow", "CachedWorker* findCachedWorker")
        functions += "int resolveCachedOperation" + between("int resolveCachedOperation", "uint16_t countPendingOfflineEvents")
        functions += "bool appendOfflineEventWithIdentity" + between("bool appendOfflineEventWithIdentity", "bool enqueueOfflineEvent")
        functions += "bool isOperationQr" + between("bool isOperationQr", "// True when the server has answered")
        functions += "bool finishPendingFor" + between("bool finishPendingFor", "// After an employee scan")
        functions += "bool offlineLookupOperationAndStart" + between("bool offlineLookupOperationAndStart", "bool offlineFinishSession")
        with tempfile.TemporaryDirectory(prefix="b06-test-") as tmp:
            tmp = Path(tmp)
            (tmp / "b06_types.h").write_text(types)
            (tmp / "b06_functions.h").write_text(functions)
            binary = tmp / "test"
            subprocess.run(["g++", "-std=c++17", "-static", "-Wall", "-Wextra", "-Werror",
                            "-Wno-class-memaccess", "-Wno-misleading-indentation",
                            "-I", str(ROOT / "esp"), "-I", str(tmp),
                            str(ROOT / "tests/host/test_operation_cache_firmware.cpp"),
                            "-o", str(binary)], check=True)
            if os.environ.get("B06_CONTAINER_TESTS") == "1":
                command = ["docker", "run", "--rm", "--network", "none", "--memory", "64m",
                           "--cpus", "1", "--read-only", "--mount",
                           f"type=bind,src={binary},dst=/test,readonly", "alpine:3.22", "/test"]
            else:
                command = [str(binary)]
            subprocess.run(command, check=True)

    def test_snapshot_and_lookup_keep_canonical_fields(self):
        snapshot = between("static void runCatalogJob(", "static mfcatjob::Owner catalogJobOwner;")
        # Retaining the fields in the actual ArduinoJson filter is essential:
        # otherwise host resolver tests could pass while firmware discards IDs.
        for key in ("id", "qr", "code", "station_code"):
            self.assertIn(f'filter["operations"][0]["{key}"] = true;', snapshot)
        self.assertIn('incoming.operationId = x["id"] | 0;', snapshot)
        self.assertIn('mfoc::noteCollisions(operationCache[i], incoming);', snapshot)
        self.assertLess(snapshot.index('mfoc::noteCollisions(operationCache[i], incoming);'),
                        snapshot.index('if (operationCacheCount < operationCacheCapacity)'))
        self.assertIn('cacheOperationNow(operation["qr"] | qr, rt.operationId,', SOURCE)
        self.assertTrue('operation["code"] | operation["operation_code"] | "",' in SOURCE, 'cache must consume raw server code')
        self.assertNotIn('rt.operationId, rt.operationCode,', SOURCE)

    def test_server_working_set_consumer_is_thin_and_backward_compatible(self):
        job = between("static void runCatalogJob(", "static mfcatjob::Owner catalogJobOwner;")
        # Request: opt in with OUR capacity, never a base (always REPLACE).
        self.assertIn('/api/kiosk/offline-snapshot?working_set=1&capacity=', SOURCE)
        self.assertNotIn('since_seq', SOURCE)
        self.assertIn('char url[sizeof(SERVER_BASE) + 80]', SOURCE)
        # Same canonical row keys as the legacy array, plus server alias evidence.
        # The whole value is kept so a malformed shape is seen and rejected.
        self.assertIn('filter["working_set"] = true;', job)
        shape = job.index('mfws::shapeVerdict(workingSetKey, serverWorkingSet)')
        self.assertLess(shape, job.index(': doc["operations"].as<JsonArray>();'))
        for key in ("id", "qr", "code", "station_code", "alias_flags"):
            self.assertIn(f'x["{key}"]', job)
        # Legacy keys stay filtered so an old server keeps working.
        self.assertIn('filter["operations"][0]["qr"] = true;', job)
        self.assertIn(': doc["operations"].as<JsonArray>();', job)
        # Anything but REPLACE is refused before the cache is touched.
        run_body = between("static void runCatalogJob(", "bool validateWorkingSetReplace(const CatalogJobInput&")
        self.assertLess(run_body.index('if (!acceptCatalogOperations(in, out, doc, tempPath, operations)) return;'),
                        run_body.index('for (JsonObject x : operations)'))   # decide before staging any row
        self.assertIn('"fail-working-set-mode"', job)
        self.assertIn('strcmp(workingSet["mode"] | "", "REPLACE") != 0', job)
        # Server evidence only ADDS ambiguity, limited to the mfoc bits.
        self.assertIn('incoming.ambiguousAliases |= static_cast<uint32_t>(x["alias_flags"] | 0) & 7U;', job)
        # Capacity is still enforced locally; the server bound is not trusted.
        self.assertIn('if (operationCacheCount < operationCacheCapacity) operationCache[operationCacheCount++] = incoming;', job)
        # Whole-or-nothing validation happens before ANY row is staged, and a
        # rejection removes the temp body and fails the job (old cache kept).
        helper = between("bool __attribute__((noinline)) acceptCatalogOperations(",
                         "static mfcatjob::Owner catalogJobOwner;")
        self.assertIn('mfws::checkMeta(meta, in.operationCapacity, in.lastGeneratedAt)', helper)
        self.assertIn('mfws::checkRow(r, in.stationCode, sizeof(CachedOperation::qr))', helper)
        self.assertIn('mfws::hasDuplicate(ids, n)', helper)
        # Integers are type-checked, never coerced (320.5 must not pass as 320).
        self.assertIn("v.is<long>() ? v.as<long>() : invalid", helper)
        for field in ('workingSet["schema"]', 'workingSet["capacity"]', 'workingSet["selected_total"]',
                      'x["id"]', 'x["alias_flags"]'):
            self.assertIn(f"strictInt({field},", helper)
            self.assertNotIn(f"{field} | ", helper)
        self.assertIn('catalogJobFail(out, "fail-working-set-invalid", why);', helper)
        call = job.index('if (!acceptCatalogOperations(in, out, doc, tempPath, operations)) return;')
        self.assertLess(call, job.index('CachedOperation* operationCache = out.operations;'))
        for key in ("schema", "capacity", "selected_total"):
            self.assertIn(f'workingSet["{key}"]', helper)
        self.assertIn('filter["generated_at"] = true;', job)
        # The catalog job never touches the journal or offline sessions.
        for name in ("EVENT_LOG_FILE", "SESSION_FILE", "saveOfflineSessions"):
            self.assertNotIn(name, job)
        # Online learn: refuse+forget terminal ops, keep server alias evidence.
        lookup = SOURCE.split('JsonObject operation = response["operation"];', 1)[1][:1600]
        self.assertLess(lookup.index('mfws::learnable('), lookup.index('cacheOperationNow('))
        # The streaming filter must KEEP the policy fields, or they read as absent.
        lookup_fn = SOURCE.split("bool lookupQr(const char* qr, bool expectingWorker) {", 1)[1]
        lookup_fn = lookup_fn[:lookup_fn.index('JsonObject operation = response["operation"];')]
        for key in ("status", "po_status", "alias_flags", "cacheable"):
            self.assertIn(f'filter["operation"]["{key}"] = true;', lookup_fn)
        self.assertIn('operation["cacheable"].is<bool>()', lookup)
        # A present non-boolean verdict fails closed (0), never falls back to statuses.
        self.assertIn('? (operation["cacheable"].as<bool>() ? 1 : 0) : 0;', lookup)
        self.assertIn('operation["cacheable"].isNull() ? -1', lookup)
        self.assertIn('forgetCachedOperation(operation["id"] | 0);', lookup)
        self.assertIn('static_cast<uint32_t>(operation["alias_flags"] | 0)', lookup)
        # Staged replace path unchanged (journal/sessions are separate files).
        self.assertIn('saveArray(OP_CACHE_STAGED_FILE, operationCache, operationCacheCount)', job)

    def test_existing_replay_uses_persisted_identity_only(self):
        replay = between("bool syncOneOfflineEvent(){", "bool convertPendingTransactionToOfflineQueue")
        self.assertIn('x["operation_qr"]=e.operationQr', replay)
        self.assertIn('x["client_event_id"]=e.eventId', replay)
        self.assertNotIn('x["operation_id"]', replay)
        self.assertNotIn('findCachedOperation', replay)
        migration = between("bool convertPendingTransactionToOfflineQueue(){", "// Utility")
        self.assertIn('s.operationQr,sizeof(s.operationQr),pendingTx.operationQr', migration)
        self.assertIn('s.startEventId,sizeof(s.startEventId),pendingTx.token', migration)


if __name__ == "__main__":
    unittest.main()
