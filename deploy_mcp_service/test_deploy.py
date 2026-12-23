"""Offline deployment tests. All service state and configuration are local fixtures."""

import io
import stat
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, call, patch

import mcp_admin as admin
from mcp_archive import Credentials


class DeployTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.agents = self.root / "agents"
        self.agents.mkdir()
        self.config = self.agents / "home.env"
        self.creds = Credentials("wss://example.invalid/mcp?token=sample", "sk-fixture", "demo-model")
        self.unit = "xiaozhi-mcp@home.service"
        self.out = io.StringIO()
        self.system = Mock()
        self.runtime = Mock()
        self.health = Mock()
        self.prompt = Mock(return_value=self.creds)
        self.running = Mock(return_value=False)
        self.enabled = Mock(return_value=False)
        mocks = patch.multiple(
            admin, AGENTS=self.agents, LEGACY_ENV=self.root / "legacy.env",
            UNIT_DIR=self.root / "units", systemctl=self.system, prepare_runtime=self.runtime,
            ensure_template=Mock(), wait_connected=self.health, read_new_credentials=self.prompt,
            active=self.running, enabled=self.enabled,
        )
        mocks.start()
        self.addCleanup(mocks.stop)
        for name, obj in (("stdout", self.out), ("stderr", self.out),
                          ("stdin", Mock(isatty=lambda: True))):
            stream = patch.object(admin.sys, name, obj)
            stream.start()
            self.addCleanup(stream.stop)

    def test_first_install_then_repeat_keeps_connection(self):
        admin.deploy_instance("home")
        self.assertEqual(self.config.read_bytes(), self.creds.encode())
        self.assertEqual(self.system.call_args_list,
                         [call("enable", self.unit), call("start", self.unit)])
        self.health.assert_called_once_with(self.unit)
        self.running.return_value = self.enabled.return_value = True
        self.system.reset_mock()
        admin.deploy_instance("home")
        self.system.assert_not_called()
        self.prompt.assert_called_once()
        self.assertNotIn(self.creds.endpoint, self.out.getvalue())
        self.assertNotIn(self.creds.key, self.out.getvalue())

    def test_env_file_only_accepts_private_regular_root_file(self):
        source = self.root / "input.env"
        source.write_bytes(self.creds.encode())
        for uid, mode in [(1, stat.S_IFREG | 0o600), (0, stat.S_IFREG | 0o644), (0, stat.S_IFIFO)]:
            with patch.object(admin.os, "fstat", return_value=SimpleNamespace(st_uid=uid, st_mode=mode)):
                with self.assertRaises(admin.OperationError):
                    admin.deployment_credentials(source)
        self.runtime.assert_not_called()
        private = SimpleNamespace(st_uid=0, st_mode=stat.S_IFREG | 0o600)
        with patch.object(admin.os, "fstat", return_value=private):
            self.assertEqual(admin.deployment_credentials(source), self.creds)
        with patch.object(admin, "deployment_credentials", return_value=self.creds):
            admin.deploy_instance("home", source)
        self.prompt.assert_not_called()
        self.assertEqual(self.config.read_bytes(), self.creds.encode())

    def test_missing_or_conflicting_configuration_is_rejected_before_changes(self):
        with patch.object(admin.sys.stdin, "isatty", return_value=False):
            with self.assertRaises(admin.OperationError):
                admin.deploy_instance("home")
        with self.assertRaises(ValueError):
            admin.deploy_instance("../bad")
        self.config.write_bytes(self.creds.encode())
        other = Credentials("wss://other.invalid/mcp", "sk-alternate", "demo")
        with patch.object(admin, "deployment_credentials", return_value=other):
            with self.assertRaises(admin.OperationError):
                admin.deploy_instance("home", self.root / "input.env")
        with self.assertRaises(admin.OperationError):
            admin.deploy_instance("another")
        self.runtime.assert_not_called()
        self.system.assert_not_called()
        self.assertEqual(self.config.read_bytes(), self.creds.encode())

    def test_new_and_stopped_instance_rollback(self):
        self.health.side_effect = admin.OperationError("test connection failure")
        for existing in (False, True):
            if existing:
                self.config.write_bytes(self.creds.encode())
            self.system.reset_mock()
            with self.assertRaises(admin.OperationError):
                admin.deploy_instance("home")
            self.assertEqual(self.config.exists(), existing)
            if existing:
                self.assertEqual(self.config.read_bytes(), self.creds.encode())
            self.assertIn(call("stop", self.unit, check=False), self.system.call_args_list)
            self.assertEqual(self.system.call_args_list[-1].args, ("disable", self.unit))

    def test_enabled_but_stopped_starts_without_rewriting(self):
        self.config.write_bytes(self.creds.encode())
        self.enabled.return_value = True
        with patch.object(admin, "atomic_write") as write:
            admin.deploy_instance("home")
        write.assert_not_called()
        self.prompt.assert_not_called()
        self.system.assert_called_once_with("start", self.unit)
        self.health.assert_called_once_with(self.unit)
