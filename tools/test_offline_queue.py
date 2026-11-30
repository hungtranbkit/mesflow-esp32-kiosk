"""Host-side fault simulation for the ESP append-only queue protocol."""
from __future__ import annotations

import json
import os
import struct
import tempfile
import unittest
import zlib
import random
from pathlib import Path

HEADER = struct.Struct('<II')  # payload length, crc32


class Journal:
    def __init__(self, path: Path):
        self.path = path

    def append(self, record: dict, partial: int | None = None):
        payload = json.dumps(record, sort_keys=True, separators=(',', ':')).encode()
        framed = HEADER.pack(len(payload), zlib.crc32(payload)) + payload
        with self.path.open('ab') as stream:
            stream.write(framed if partial is None else framed[:partial])
            stream.flush()
            os.fsync(stream.fileno())

    @staticmethod
    def _write_records(path: Path, records: list[dict]):
        with path.open('wb') as stream:
            for record in records:
                payload = json.dumps(record, sort_keys=True, separators=(',', ':')).encode()
                stream.write(HEADER.pack(len(payload), zlib.crc32(payload)) + payload)
            stream.flush()
            os.fsync(stream.fileno())

    def load(self):
        records = []
        if not self.path.exists():
            return records
        with self.path.open('rb') as stream:
            while True:
                header = stream.read(HEADER.size)
                if not header:
                    break
                if len(header) != HEADER.size:
                    break
                length, checksum = HEADER.unpack(header)
                payload = stream.read(length)
                if len(payload) != length or zlib.crc32(payload) != checksum:
                    break
                records.append(json.loads(payload))
        return records

    def pending(self):
        rows = self.load()
        terminal = {r['id'] for r in rows if r['kind'] in {'ack', 'reject'}}
        return [r for r in rows if r['kind'] == 'event' and r['id'] not in terminal]

    def compact(self, active_session_ids: set[str] | None = None, crash_at: str | None = None):
        """Model the firmware temp/backup replacement and preserve live session ACKs."""
        active_session_ids = active_session_ids or set()
        rows = self.load()
        terminal = {r['id'] for r in rows if r['kind'] in {'ack', 'reject'}}
        compacted = [r for r in rows if (r['kind'] == 'event' and r['id'] not in terminal) or
                     (r['kind'] in {'ack', 'reject'} and r['id'] in active_session_ids)]
        tmp = self.path.with_suffix('.tmp')
        bak = self.path.with_suffix('.bak')
        self._write_records(tmp, compacted)
        if crash_at == 'after_temp':
            raise RuntimeError('simulated power loss')
        os.replace(self.path, bak)
        if crash_at == 'after_backup':
            raise RuntimeError('simulated power loss')
        os.replace(tmp, self.path)
        if crash_at == 'after_promote':
            raise RuntimeError('simulated power loss')
        bak.unlink(missing_ok=True)

    def recover_compaction(self):
        tmp = self.path.with_suffix('.tmp')
        bak = self.path.with_suffix('.bak')
        bad = self.path.with_suffix('.corrupt.preserved')

        def valid(path: Path) -> bool:
            if not path.exists():
                return False
            try:
                stream = path.open('rb')
                with stream:
                    while True:
                        header = stream.read(HEADER.size)
                        if not header:
                            return True
                        if len(header) != HEADER.size:
                            return False
                        length, checksum = HEADER.unpack(header)
                        payload = stream.read(length)
                        if len(payload) != length or zlib.crc32(payload) != checksum:
                            return False
                        json.loads(payload)
            except (OSError, ValueError, json.JSONDecodeError):
                return False

        if self.path.exists() and valid(self.path):
            tmp.unlink(missing_ok=True)
            bak.unlink(missing_ok=True)
            return
        if self.path.exists() and valid(bak) and not bad.exists():
            os.replace(self.path, bad)
            os.replace(bak, self.path)
            tmp.unlink(missing_ok=True)
            return
        if not self.path.exists() and valid(bak):
            os.replace(bak, self.path)
            tmp.unlink(missing_ok=True)
            return
        if tmp.exists():
            raise RuntimeError('orphan temp is preserved, not promoted')


class TelemetryQueue:
    def __init__(self, rows):
        self.rows = list(rows)
        self.dropped = 0

    def attempt(self, status):
        if not self.rows:
            return
        if 200 <= status < 300 or status in (400, 422):
            self.rows.pop(0)
            if status in (400, 422):
                self.dropped += 1


class OfflineQueueSimulation(unittest.TestCase):
    def test_enqueue_reboot_batch_timeout_duplicate_reject_and_corrupt_tail(self):
        with tempfile.TemporaryDirectory() as folder:
            journal = Journal(Path(folder) / 'offline.log')
            for sequence in range(1, 101):
                journal.append({'kind': 'event', 'id': f'KIOSK-01-{sequence}', 'sequence': sequence})
            self.assertEqual([x['sequence'] for x in Journal(journal.path).pending()], list(range(1, 101)))

            # Batch 1 committed server-side but its response was lost. Reboot
            # preserves all 100; retry ACKs the exact same IDs.
            retry_ids = [x['id'] for x in Journal(journal.path).pending()[:10]]
            for event_id in retry_ids:
                journal.append({'kind': 'ack', 'id': event_id})
            self.assertEqual(len(Journal(journal.path).pending()), 90)

            rejected = Journal(journal.path).pending()[0]['id']
            journal.append({'kind': 'reject', 'id': rejected, 'reason': 'BUSINESS_REJECT'})
            self.assertEqual(len(Journal(journal.path).pending()), 89)

            for row in list(Journal(journal.path).pending()):
                journal.append({'kind': 'ack', 'id': row['id']})
            self.assertEqual(Journal(journal.path).pending(), [])

            # Power loss midway through the final append must not corrupt any
            # prior record or resurrect an acknowledged event.
            journal.append({'kind': 'event', 'id': 'TORN', 'sequence': 101}, partial=11)
            self.assertEqual(Journal(journal.path).pending(), [])

    def test_partial_batch_lost_response_is_idempotent(self):
        """Server commits 1-6, response disappears, then all ten are replayed."""
        events = [f'KIOSK-01-{n}' for n in range(1, 11)]
        committed: set[str] = set()
        for event_id in events[:6]:
            committed.add(event_id)
        statuses = []
        for event_id in events:
            status = 'duplicate' if event_id in committed else 'accepted'
            committed.add(event_id)
            statuses.append(status)
        self.assertEqual(statuses[:6], ['duplicate'] * 6)
        self.assertEqual(statuses[6:], ['accepted'] * 4)
        self.assertEqual(len(committed), 10)

    def test_ack_then_power_loss_before_local_mark(self):
        with tempfile.TemporaryDirectory() as folder:
            journal = Journal(Path(folder) / 'offline.log')
            journal.append({'kind': 'event', 'id': 'ABC', 'sequence': 1})
            server = {'ABC'}  # committed, but local ACK was never appended
            self.assertEqual([r['id'] for r in Journal(journal.path).pending()], ['ABC'])
            self.assertIn('ABC', server)  # replay response is duplicate
            journal.append({'kind': 'ack', 'id': 'ABC'})
            self.assertEqual(Journal(journal.path).pending(), [])

    def test_fifty_events_flapping_and_reboot(self):
        with tempfile.TemporaryDirectory() as folder:
            journal = Journal(Path(folder) / 'offline.log')
            server: set[str] = set()
            for sequence in range(50):
                journal.append({'kind': 'event', 'id': f'E{sequence:02}', 'sequence': sequence})
            # Alternating batch capacity models online/offline flapping. A new
            # Journal object each round models reboot/recovery from disk.
            for capacity in (3, 0, 1, 0, 10, 4, 0, 25, 50):
                recovered = Journal(journal.path)
                for row in recovered.pending()[:capacity]:
                    server.add(row['id'])
                    journal.append({'kind': 'ack', 'id': row['id']})
            self.assertEqual(len(server), 50)
            self.assertEqual(Journal(journal.path).pending(), [])

    def test_ten_kiosks_have_jittered_retry_deadlines(self):
        base = 10_000
        deadlines = []
        for kiosk in range(10):
            rng = random.Random(kiosk)
            deadlines.append(base + base // 10 + rng.randrange(base // 10 + 1))
        self.assertTrue(all(11_000 <= value <= 12_000 for value in deadlines))
        self.assertGreater(len(set(deadlines)), 7)

    def test_compaction_survives_cumulative_acks_with_continuing_backlog(self):
        # Exercise both supported ACK scratch sizes and >500 cumulative events.
        for capacity, backlog in ((64, 12), (500, 40)):
            with self.subTest(capacity=capacity), tempfile.TemporaryDirectory() as folder:
                journal = Journal(Path(folder) / 'offline.log')
                expected = set()
                terminal_count = 0
                for sequence in range(1, 2401):
                    event_id = f'DEV-{sequence}'
                    journal.append({'kind': 'event', 'id': event_id, 'sequence': sequence})
                    expected.add(event_id)
                    if sequence > backlog:
                        completed = f'DEV-{sequence-backlog}'
                        journal.append({'kind': 'reject' if sequence % 7 == 0 else 'ack', 'id': completed})
                        terminal_count += 1
                        if sequence % 13 == 0:  # replayed response must remain idempotent
                            journal.append({'kind': 'ack', 'id': completed})
                            terminal_count += 1
                        if terminal_count >= capacity - 8:
                            journal.compact()
                            terminal_count = 0
                    if sequence % 37 == 0:
                        journal = Journal(journal.path)  # reboot / reconstruct scan state
                    pending = {row['id'] for row in journal.pending()}
                    self.assertEqual(len(pending), min(sequence, backlog))
                    self.assertTrue(expected >= pending)

    def test_power_loss_during_atomic_compaction_keeps_pending_events(self):
        for phase in ('after_temp', 'after_backup', 'after_promote'):
            with self.subTest(phase=phase), tempfile.TemporaryDirectory() as folder:
                journal = Journal(Path(folder) / 'offline.log')
                for n in range(100):
                    journal.append({'kind': 'event', 'id': f'E{n}'})
                for n in range(80):
                    journal.append({'kind': 'ack', 'id': f'E{n}'})
                before = {row['id'] for row in journal.pending()}
                with self.assertRaises(RuntimeError):
                    journal.compact(crash_at=phase)
                recovered = Journal(journal.path)
                recovered.recover_compaction()
                self.assertEqual({row['id'] for row in recovered.pending()}, before)

    def test_session_ack_survives_compaction_for_open_session_reconciliation(self):
        with tempfile.TemporaryDirectory() as folder:
            journal = Journal(Path(folder) / 'offline.log')
            journal.append({'kind': 'event', 'id': 'START-1'})
            journal.append({'kind': 'ack', 'id': 'START-1'})
            journal.append({'kind': 'event', 'id': 'PENDING-2'})
            journal.compact(active_session_ids={'START-1'})
            rows = journal.load()
            self.assertEqual([r['kind'] for r in rows], ['ack', 'event'])
            self.assertTrue(any(r['id'] == 'START-1' and r['kind'] == 'ack' for r in rows))
            self.assertEqual([r['id'] for r in journal.pending()], ['PENDING-2'])

    def test_corrupt_compacted_primary_restores_verified_backup_and_preserves_copy(self):
        with tempfile.TemporaryDirectory() as folder:
            journal = Journal(Path(folder) / 'offline.log')
            for n in range(20):
                journal.append({'kind': 'event', 'id': f'E{n}'})
            for n in range(10):
                journal.append({'kind': 'ack', 'id': f'E{n}'})
            expected = {row['id'] for row in journal.pending()}
            with self.assertRaises(RuntimeError):
                journal.compact(crash_at='after_promote')
            journal.path.write_bytes(b'corrupt-primary')
            journal.recover_compaction()
            self.assertEqual({row['id'] for row in journal.pending()}, expected)
            self.assertTrue(journal.path.with_suffix('.corrupt.preserved').exists())

    def test_failed_telemetry_post_does_not_rewrite_or_remove_head(self):
        queue = TelemetryQueue([{'id': 'head'}, {'id': 'next'}])
        before = list(queue.rows)
        for status in (0, 401, 429, 500, 503):
            queue.attempt(status)
        self.assertEqual(queue.rows, before)
        queue.attempt(422)  # a definitive invalid telemetry event is isolated
        self.assertEqual([row['id'] for row in queue.rows], ['next'])
        self.assertEqual(queue.dropped, 1)
        queue.attempt(201)
        self.assertEqual(queue.rows, [])

if __name__ == '__main__':
    unittest.main()
