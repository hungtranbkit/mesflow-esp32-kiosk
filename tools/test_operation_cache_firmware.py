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
        snapshot = between("static bool refreshCatalogFromMes(", "static void handleCatalogDebugApi()")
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
