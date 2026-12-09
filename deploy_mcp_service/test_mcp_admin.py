import io
import json
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import mcp_admin as admin
from mcp_archive import LEGACY_UNIT, Agent, Backup, Credentials, decode_backup, digest, encode_backup


class MultipleAgentsTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.legacy_env = self.root / "legacy.env"
        self.units = self.root / "units"
        self.units.mkdir()
        self.agents = self.root / "agents"
        self.agents.mkdir()
        self.patch = patch.multiple(admin, AGENTS=self.agents, UNIT_DIR=self.units,
                                    LEGACY_ENV=self.legacy_env)
        self.patch.start()
        self.addCleanup(self.patch.stop)
        self.cfg = Credentials("wss://example.invalid/mcp?token=fixture", "sk-fixture", "gpt-6.2-sol")
        self.runtime = {"mcp_pipe.py": b"# bridge\n", "web_search.py": b"# search\n",
                        "requirements.lock": b"httpx==0.28.1\n"}
        self.rev = admin.BRIDGE_REVISION
        self.unit_bytes = b"# sample old unit\n"
        self.services = {admin.LEGACY_SERVICE: [True, True]}
        self.calls = []

    def systemctl(self, action, *args, **kwargs):
        self.calls.append((action, *args))
        if action == "show":
            return type("Result", (), {"stdout": ""})()
        if action == "daemon-reload":
            return None
        state = self.services.setdefault(args[-1], [False, False])
        if action in ("enable", "disable"):
            state[0] = action == "enable"
            if "--now" in args:
                state[1] = state[0]
        elif action in ("start", "stop"):
            state[1] = action == "start"

    def set_fake_host(self, fail_new=False):
        self.legacy_env.write_bytes(self.cfg.encode())
        (self.units / LEGACY_UNIT).write_bytes(self.unit_bytes)
        patches = dict(
            LEGACY_HASH=digest(self.unit_bytes),
            systemctl=self.systemctl, current_runtime=lambda: (self.runtime, self.rev),
            prepare_runtime=lambda: None, active=lambda unit: self.services.get(unit, [False, False])[1],
            enabled=lambda unit: self.services.get(unit, [False, False])[0],
            wait_connected=lambda unit: self.assert_connected(unit, fail_new),
        )
        host = patch.multiple(admin, **patches)
        host.start()
        self.addCleanup(host.stop)
        archive_crypto = patch.multiple(admin, crypt=lambda data, password, decrypt=False: data)
        archive_crypto.start()
        self.addCleanup(archive_crypto.stop)

    def assert_connected(self, unit, fail_new):
        if fail_new and unit != admin.LEGACY_SERVICE:
            raise admin.OperationError("mock connection failure")
        self.assertTrue(self.services[unit][1])
        if unit != admin.LEGACY_SERVICE:
            self.assertFalse(self.services[admin.LEGACY_SERVICE][1])

    def test_migration_backs_up_and_switches_once(self):
        self.set_fake_host()
        backups = self.root / "backups"
        admin.migrate("office", backups, "fixture")
        self.assertEqual(self.services[admin.LEGACY_SERVICE], [False, False])
        self.assertEqual(self.services[admin.unit_name("office")], [True, True])
        self.assertFalse(self.legacy_env.exists())
        self.assertFalse((self.units / LEGACY_UNIT).exists())
        self.assertEqual(admin.read_backup(next(backups.iterdir()), "fixture").agents["office"].credentials, self.cfg)
        self.assertEqual(Credentials.parse(admin.agent_file("office").read_bytes()), self.cfg)

    def test_failed_new_instance_preserves_existing_service(self):
        self.set_fake_host(fail_new=True)
        backups = self.root / "backups"
        with self.assertRaises(admin.OperationError):
            admin.migrate("office", backups, "fixture")
        self.assertEqual(self.services[admin.LEGACY_SERVICE], [True, True])
        self.assertEqual(self.services[admin.unit_name("office")], [False, False])
        self.assertFalse(admin.agent_file("office").exists())
        self.assertEqual(self.legacy_env.read_bytes(), self.cfg.encode())
        self.assertEqual((self.units / LEGACY_UNIT).read_bytes(), self.unit_bytes)
        self.assertEqual(len(list(backups.iterdir())), 1)

    def test_two_agents_keep_separate_credentials_and_state(self):
        home = Credentials("wss://example.invalid/mcp?token=other", "sk-other-fixture", "gpt-other")
        records = {"office": Agent(self.cfg.model, True, True, self.cfg),
                   "home": Agent(home.model, False, False, home)}
        for secret in (False, True):
            backup = Backup(self.runtime, self.rev, records, admin.UNIT)
            encoded = encode_backup(backup, secret)
            result = decode_backup(encoded, secret)
            self.assertEqual(result.runtime, self.runtime)
            self.assertEqual(result.agents["office"].credentials, self.cfg if secret else None)
            self.assertEqual(result.agents["home"].credentials, home if secret else None)
            self.assertEqual(result.agents["home"].model, "gpt-other")
            self.assertFalse(result.agents["home"].running)
            if not secret:
                with tarfile.open(fileobj=io.BytesIO(encoded), mode="r:gz") as tar:
                    self.assertNotIn("agent-office.env", tar.getnames())

    def test_reads_previous_single_agent_backup(self):
        files = dict(self.runtime)
        files[LEGACY_UNIT] = self.unit_bytes
        manifest = {"format": "xiaozhi-mcp-backup", "version": 1, "bridge_revision": self.rev,
                    "model": self.cfg.model, "has_credentials": False,
                    "sha256": {name: digest(data) for name, data in files.items()}}
        files["manifest.json"] = json.dumps(manifest).encode()
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w:gz") as tar:
            for name, data in files.items():
                member = tarfile.TarInfo(name)
                member.size = len(data)
                tar.addfile(member, io.BytesIO(data))
        with patch("mcp_archive.LEGACY_HASH", digest(self.unit_bytes)):
            result = decode_backup(buf.getvalue(), False)
        self.assertEqual(result.version, 1)
        self.assertEqual(result.agents["office"], Agent(self.cfg.model, True, True))

    def test_existing_endpoint_cannot_be_shared_by_instances(self):
        admin.agent_file("office").write_bytes(self.cfg.encode())
        with self.assertRaises(admin.OperationError):
            admin.check_endpoint(self.cfg.endpoint)
        admin.check_endpoint(self.cfg.endpoint, excluded=("office",))
