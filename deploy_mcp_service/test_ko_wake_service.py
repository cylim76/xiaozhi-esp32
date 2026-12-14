from contextlib import closing
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import AsyncMock, patch

from ko_wake_service import Store


class KoreanWakeStoreTest(unittest.TestCase):
    def setUp(self):
        self.directory = TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.store = Store(Path(self.directory.name))

    def pair(self):
        code = self.store.issue_code()
        token = self.store.pair(code)
        self.assertIsNotNone(token)
        self.assertIsNone(self.store.pair(code))
        device = self.store.authorized(f"Bearer {token}")
        self.assertIsNotNone(device)
        self.assertNotEqual(device, token)
        return device

    def test_expired_and_guess_limited_codes(self):
        code = self.store.issue_code()
        with closing(self.store.connect()) as db, db:
            db.execute("UPDATE pairing SET expires=0")
        self.assertIsNone(self.store.pair(code))

        code = self.store.issue_code()
        wrong = "00000000" if code != "00000000" else "11111111"
        for _ in range(8):
            self.assertIsNone(self.store.pair(wrong))
        self.assertIsNone(self.store.pair(code))

    @patch("ko_wake_service.generate", new_callable=AsyncMock)
    def test_job_idempotency_and_device_isolation(self, generate):
        generate.return_value = ("푸른고래", b"KWT2-test-packet", {"cutoff": 23})
        first, second = self.pair(), self.pair()
        self.assertNotEqual(first, second)
        job, status, is_new = self.store.create_job(first, "푸른고래")
        self.assertEqual((status, is_new), ("running", True))
        self.assertEqual(self.store.create_job(first, "푸른고래"), (job, "running", False))
        self.assertIsNone(self.store.create_job(second, "푸른고래"))
        self.store.run_job(job, "푸른고래")
        self.assertEqual(self.store.get_job(first, job), ("ready", "푸른고래", b"KWT2-test-packet"))
        self.assertIsNone(self.store.get_job(second, job))

    @patch("ko_wake_service.generate", new_callable=AsyncMock)
    def test_failed_generation_can_be_retried(self, generate):
        generate.side_effect = ValueError("near-sounding phrase too close")
        device = self.pair()
        job, _, _ = self.store.create_job(device, "보리")
        self.store.run_job(job, "보리")
        self.assertEqual(self.store.get_job(device, job), ("failed", None, None))
        next_job, status, is_new = self.store.create_job(device, "보리")
        self.assertNotEqual(job, next_job)
        self.assertEqual((status, is_new), ("running", True))

    @patch("ko_wake_service.generate", new_callable=AsyncMock)
    def test_completed_jobs_do_not_limit_subsequent_generation(self, generate):
        generate.side_effect = lambda name: (name, b"KWT2-test-packet", {})
        device = self.pair()
        for name in ("보라", "푸른고래", "산들바람", "고슴도치", "아침햇살", "별사탕", "숯불고기"):
            with self.subTest(name=name):
                job, status, is_new = self.store.create_job(device, name)
                self.assertEqual((status, is_new), ("running", True))
                self.store.run_job(job, name)
