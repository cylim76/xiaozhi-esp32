"""Isolated service upgrades. No systemd, remote API, or real credentials required."""

from contextlib import closing, redirect_stdout
import fcntl
import io
import os
from pathlib import Path
import shutil
import sqlite3
import ssl
import subprocess
import tarfile
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import ko_wake_service as wake
import mcp_admin as m
from mcp_archive import Credentials, TEMPLATE, digest
import service_snapshot as snapshot
import service_upgrade as up


class UpgradeTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = self.root = Path(tmp.name)
        self.actions = []
        self.home, self.other = m.unit_name("home"), m.unit_name("other")
        self.running = {self.home, up.KO_UNIT}
        self.initial = self.running.copy()
        self.health = Mock()
        self.wait = Mock()
        self.original_run = m.run

        def run(*args, **kwargs):
            if args[0] == "bash":
                return self.original_run(*args, **kwargs)
            if args[0] == "ffmpeg" or args[0].endswith("/bin/python"):
                return
            raise AssertionError(args[0])

        self.enter(patch.multiple(
            m, APP=root / "mcp", AGENTS=root / "configs/agents", LEGACY_ENV=root / "legacy",
            UNIT_DIR=root / "units", BRIDGE_SHA256=digest(b"# bridge\n"),
            systemctl=self.systemctl, wait_connected=self.wait, run=run))
        self.enter(patch.multiple(
            up, KO=root / "ko", KO_CONFIG=root / "tls", KO_DB=root / "state/wake.sqlite3",
            HISTORY=root / "history", KO_LOCK=root / "ko.lock", wake_health=self.health))
        self.enter(patch.multiple(snapshot, BACKUPS=root / "backups", KEY=root / "keys/backup.key"))
        self.enter(patch.dict(os.environ, GNUPGHOME=str(root / "gpg")))
        (root / "gpg").mkdir(mode=0o700)
        self.save = self.enter(patch.object(snapshot, "save", side_effect=self.fake_save))
        self.output = self.enter(redirect_stdout(io.StringIO()))
        m.AGENTS.mkdir(parents=True)
        m.UNIT_DIR.mkdir()
        (m.UNIT_DIR / TEMPLATE).write_bytes(m.UNIT)
        for name in ("home", "other"):
            cfg = Credentials(f"wss://example.invalid/{name}", "sk-fixture", "example-model")
            m.agent_file(name).write_bytes(cfg.encode())
        for app in (m.APP, up.KO):
            (app / ".venv/bin").mkdir(parents=True)
            app.chmod(0o755)
            (app / ".venv/bin/python").touch()
        self.original_run("bash", str(m.HERE / "deploymcp.sh"), "--extract", str(m.APP))
        (m.APP / "mcp_pipe.py").write_bytes(b"# bridge\n")
        (m.APP / up.REVISION).write_text(m.BRIDGE_REVISION + "\n")
        self.search = m.APP / "web_search.py"
        self.search.write_text("# previous\n")
        for name in up.KO_FILES:
            shutil.copy(m.HERE / name, up.KO / name)
        self.generator = up.KO / "ko_wake_generator.py"
        self.generator.write_text("# previous\n")
        self.db = wake.Store(up.KO_DB.parent)
        self.device = self.db.pair(self.db.issue_code())
        self.unit = m.UNIT_DIR / up.KO_UNIT
        self.command = (f"ExecStart={up.KO}/.venv/bin/python -u {up.KO}/ko_wake_service.py "
                        f"--state-dir {up.KO_DB.parent} serve --bind ")
        self.unit.write_text(self.command + "127.0.0.1 --port 18765\n")

    def enter(self, context):
        value = context.__enter__()
        self.addCleanup(context.__exit__, None, None, None)
        return value

    def systemctl(self, action, unit, *args, **kwargs):
        if action == "show":
            state = "active" if unit in self.running else "inactive"
            return SimpleNamespace(stdout=state if "ActiveState" in args else "")
        if action == "is-enabled":
            return SimpleNamespace(returncode=int(args[-1] == self.home))
        self.assertIn(action, ("start", "stop"))
        self.actions.append((action, unit))
        if action == "start":
            self.running.add(unit)
        else:
            self.running.discard(unit)

    def fake_save(self, tag, files, states, db):
        self.assertFalse(self.actions)
        return snapshot.paired_devices(db) if db else set()

    def assert_kept(self):
        self.assertTrue(self.db.authorized("Bearer " + self.device))
        self.assertEqual(self.running, self.initial)
        self.assertFalse((up.HISTORY / "pending.json").exists())
        self.assertNotIn(self.other, [unit for _, unit in self.actions])
        self.assertNotIn("sk-fixture", self.output.getvalue())
        self.assertNotIn(self.device, self.output.getvalue())

    def test_upgrade_then_noop_and_manual_rollback_preserves_new_pair_and_config(self):
        up.KO_CONFIG.mkdir()
        cert, key = up.KO_CONFIG / "fullchain.pem", up.KO_CONFIG / "privkey.pem"
        cert.write_text("fixture")
        key.write_text("fixture-key")
        self.unit.write_text(self.command + f"0.0.0.0 --port 8443 --cert {cert} --key {key}\n")
        keep = {p: p.read_bytes() for p in (self.unit, key, cert, *m.AGENTS.glob("*.env"))}
        up.maintain("check")
        self.assertFalse(up.HISTORY.exists())
        self.save.assert_not_called()
        up.maintain("upgrade")
        for path, data in keep.items():
            self.assertEqual(path.read_bytes(), data)
            self.assertIn(path, self.save.call_args.args[1])
        self.assertIn(b"def web_search", self.search.read_bytes())
        self.assertEqual(self.generator.read_bytes(), (m.HERE / self.generator.name).read_bytes())
        self.wait.assert_called_once_with(self.home)
        self.assertEqual(self.health.call_args.args[0].port, 8443)
        self.assert_kept()
        self.actions.clear()
        up.maintain("upgrade")
        self.save.assert_called_once()
        self.assertFalse(self.actions)
        fresh = self.db.pair(self.db.issue_code())
        m.agent_file("other").write_bytes(Credentials("wss://example.invalid/b", "sk-later", "other").encode())
        up.maintain("rollback")
        self.assertIn(b"sk-later", m.agent_file("other").read_bytes())
        self.assertTrue(self.db.authorized("Bearer " + fresh))
        self.assertEqual(self.search.read_text(), "# previous\n")
        self.assertEqual(self.generator.read_text(), "# previous\n")
        self.assert_kept()
        with self.assertRaisesRegex(m.OperationError, "已撤回"):
            up.maintain("rollback")

    def test_changed_dependency_rebuilds_only_staged_env_and_rollback_keeps_old(self):
        lock = up.KO / "ko_wake_requirements.txt"
        lock.write_bytes(b"older==1.0\n")
        actual_run = m.run
        created = []

        def install(*args, **kwargs):
            if args[:3] == ("python3", "-m", "venv"):
                env = Path(args[3])
                self.assertNotEqual(env, up.KO / ".venv")
                (env / "bin").mkdir(parents=True)
                (env / "bin/python").touch()
                (env / "bin/tool").write_text(f"#!{env}/bin/python\n")
                created.append(env)
                return
            return actual_run(*args, **kwargs)

        with patch.object(m, "run", install):
            up.maintain("upgrade")
        self.assertEqual(len(created), 1)
        self.assertEqual((up.KO / ".venv/bin/tool").read_text(), f"#!{up.KO}/.venv/bin/python\n")
        self.assertTrue((up.KO / ".venv").stat().st_mode & 0o005)
        self.actions.clear()
        up.maintain("rollback")
        self.assertFalse((up.KO / ".venv/bin/tool").exists())
        self.assertEqual(lock.read_bytes(), b"older==1.0\n")
        self.assert_kept()

    def test_drift_and_backup_corruption_refused(self):
        up.maintain("upgrade")
        self.actions.clear()
        self.search.write_text("# local change\n")
        with self.assertRaisesRegex(m.OperationError, "拒绝覆盖"):
            up.maintain("rollback")
        self.assertFalse(self.actions)
        self.assertEqual(self.search.read_text(), "# local change\n")
        with patch.object(snapshot, "gpg", side_effect=lambda src, dest, **kwargs: dest.write_bytes(b"bad")):
            with self.assertRaisesRegex(m.OperationError, "复读校验失败"):
                save_snapshot("bad", [self.unit], {}, up.KO_DB)
        self.assertEqual(list(snapshot.BACKUPS.iterdir()), [])

    def test_stop_failure_restores_previously_stopped_instance(self):
        def fail_stop(action, unit, *args, **kwargs):
            if action == "stop" and unit == up.KO_UNIT:
                raise m.OperationError("stop failed")
            return self.systemctl(action, unit, *args, **kwargs)

        with patch.object(m, "systemctl", fail_stop), self.assertRaisesRegex(m.OperationError, "stop failed"):
            up.maintain("upgrade")
        self.assertEqual(self.search.read_text(), "# previous\n")
        self.assert_kept()

    def test_health_failure_rolls_back_both_services(self):
        self.health.side_effect = [m.OperationError("unavailable"), None]
        with self.assertRaisesRegex(m.OperationError, "启动验证失败"):
            up.maintain("upgrade")
        self.assertEqual(self.generator.read_text(), "# previous\n")
        self.assertEqual(self.search.read_text(), "# previous\n")
        self.assertEqual(self.wait.call_count, 2)
        self.assert_kept()

    def test_failed_recovery_is_retriable(self):
        self.wait.side_effect = [m.OperationError("offline"), m.OperationError("offline"), None]
        with self.assertRaisesRegex(m.OperationError, "回滚未完成"):
            up.maintain("upgrade")
        with self.assertRaisesRegex(m.OperationError, "未完成的切换"):
            up.maintain("upgrade")
        up.maintain("rollback")
        self.assertEqual(self.search.read_text(), "# previous\n")
        self.assert_kept()

    def test_interruption_between_directory_renames(self):
        rename = Path.rename

        def interrupt(path, dest):
            if path.name == "new-ko":
                raise KeyboardInterrupt
            return rename(path, dest)

        with patch.object(Path, "rename", interrupt), self.assertRaises(KeyboardInterrupt):
            up.maintain("upgrade")
        self.assertEqual(self.search.read_text(), "# previous\n")
        self.assertEqual(self.generator.read_text(), "# previous\n")
        self.assert_kept()

    def test_backup_or_stage_error_does_not_touch_running_services(self):
        with patch.object(up, "stage", side_effect=OSError("no space")), self.assertRaises(OSError):
            up.maintain("upgrade")
        self.save.assert_not_called()
        self.save.side_effect = m.OperationError("backup error")
        with self.assertRaisesRegex(m.OperationError, "backup error"):
            up.maintain("upgrade")
        self.assertFalse(self.actions)
        self.assertEqual(self.generator.read_text(), "# previous\n")
        self.assert_kept()

    def test_busy_database_and_lock_prevent_upgrade(self):
        with up.KO_LOCK.open("a") as stream:
            fcntl.flock(stream, fcntl.LOCK_EX)
            with self.assertRaisesRegex(m.OperationError, "管理操作"):
                up.maintain("upgrade")
        self.db.create_job("device", "hello")
        with self.assertRaisesRegex(m.OperationError, "正在生成"):
            up.maintain("upgrade")
        self.assertFalse(self.actions)

    def test_no_mcp_does_not_create_default_instance_or_start_stopped_ko(self):
        shutil.rmtree(m.APP)
        shutil.rmtree(m.AGENTS)
        self.running.clear()
        up.maintain("upgrade")
        self.assertEqual(self.generator.read_bytes(), (m.HERE / self.generator.name).read_bytes())
        self.assertFalse(m.APP.exists())
        self.assertFalse(m.AGENTS.exists())
        self.assertFalse(self.actions)

    def test_backup_only_includes_both_services_without_switch(self):
        up.maintain("backup")
        self.save.assert_called_once()
        _, files, states, db = self.save.call_args.args
        self.assertIn(m.agent_file("other"), files)
        self.assertIn(self.unit, files)
        self.assertTrue(states[self.home]["active"])
        self.assertFalse(states[self.home]["enabled"])
        self.assertEqual(db, up.KO_DB)
        self.assertFalse(self.actions)
        self.assertFalse(up.HISTORY.exists())

    def test_no_korean_service_and_mcp_only(self):
        self.unit.unlink()
        shutil.rmtree(up.KO)
        self.running.remove(up.KO_UNIT)
        up.maintain("upgrade")
        self.assertIsNone(self.save.call_args.args[-1])
        self.assertEqual(self.actions, [("stop", self.home), ("start", self.home)])
        self.assertFalse(up.KO.exists())

    def test_refuse_legacy_custom_unit_and_symlink(self):
        m.LEGACY_ENV.touch()
        with self.assertRaisesRegex(m.OperationError, "迁移"):
            up.maintain("upgrade")
        m.LEGACY_ENV.unlink()
        original = self.unit.read_bytes()
        self.unit.write_text("ExecStart=/custom\n")
        with self.assertRaisesRegex(m.OperationError, "非标准"):
            up.maintain("upgrade")
        self.unit.write_bytes(original)
        (m.AGENTS / "unknown.env").symlink_to(m.agent_file("home"))
        with self.assertRaisesRegex(m.OperationError, "符号链接"):
            up.maintain("upgrade")
        self.assertFalse(self.actions)

    @unittest.skipUnless(shutil.which("gpg"), "GnuPG unavailable")
    def test_real_encrypted_archive_contains_wal_pair_and_config(self):
        with closing(self.db.connect()) as db:
            db.execute("PRAGMA journal_mode=WAL")
            new = self.db.pair(self.db.issue_code())
            files = [m.agent_file("home"), self.unit]
            devices = save_snapshot("example", files, {}, up.KO_DB)
            self.assertIn((wake.digest(new),), devices)
        archive = next(snapshot.BACKUPS.glob("*.gpg"))
        self.assertNotIn(b"sk-fixture", archive.read_bytes())
        self.assertEqual(archive.stat().st_mode & 0o777, 0o600)
        self.assertEqual(snapshot.KEY.stat().st_mode & 0o777, 0o600)
        plain = self.root / "restored"
        snapshot.gpg(archive, plain, decrypt=True)
        with tarfile.open(plain) as tar:
            self.assertEqual(tar.extractfile(str(files[0]).lstrip("/")).read(), files[0].read_bytes())
            restored = self.root / "saved.sqlite3"
            restored.write_bytes(tar.extractfile(str(up.KO_DB).lstrip("/")).read())
        self.assertEqual(snapshot.paired_devices(restored), devices)
        self.assertEqual(list(snapshot.BACKUPS.iterdir()), [archive])

    @unittest.skipUnless(shutil.which("openssl"), "OpenSSL unavailable")
    def test_real_local_http_and_tls_health(self):
        up.KO_CONFIG.mkdir()
        cert, key = up.KO_CONFIG / "fullchain.pem", up.KO_CONFIG / "privkey.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-days", "1", "-nodes",
                        "-subj", "/CN=example.invalid", "-keyout", str(key), "-out", str(cert)],
                       capture_output=True, check=True)
        for secure in (False, True):
            with wake.WakeModelServer(("127.0.0.1", 0), wake.Handler) as server:
                if secure:
                    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
                    tls.load_cert_chain(cert, key)
                    server.socket = tls.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
                thread = threading.Thread(target=server.serve_forever, daemon=True)
                thread.start()
                service = up.korean_service()
                service.port = server.server_port
                service.cert = cert if secure else None
                try:
                    with patch.object(m, "active", return_value=True):
                        wake_health(service)
                finally:
                    server.shutdown()
                    thread.join()


save_snapshot = snapshot.save
wake_health = up.wake_health


@unittest.skipIf(os.geteuid() == 0, "The Git sync entry point requires a non-root user")
class UpdateTest(unittest.TestCase):
    def test_clean_main_fast_forwards_but_local_edits_and_commits_block_update(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            checkout = root / "checkout"
            checkout.mkdir()
            deploy = checkout / "deploy.sh"
            shutil.copy(m.HERE.parent / "deploy.sh", deploy)
            (checkout / m.HERE.name).mkdir()
            for name in (*up.KO_FILES, "mcp_admin.py", "mcp_archive.py", "service_upgrade.py",
                         "service_snapshot.py", "deploymcp.sh", "backuprestore.sh"):
                shutil.copy(m.HERE / name, checkout / m.HERE.name / name)
            git = shutil.which("git")
            env = dict(os.environ, GIT_ALLOW_PROTOCOL="file", PATH=f"{root}:{os.environ['PATH']}",
                       LOCAL_GIT=git, LOCAL_REMOTE=str(root / "remote"), MARKER=str(root / "sudo-call"))

            def command(*args):
                return subprocess.run(args, cwd=checkout, capture_output=True, check=True, text=True, env=env)

            command(git, "init", "-b", "main")
            command(git, "config", "user.email", "test@example.invalid")
            command(git, "config", "user.name", "test")
            command(git, "remote", "add", "origin", "https://github.com/cylim76/xiaozhi-esp32.git")
            command(git, "add", ".")
            command(git, "commit", "-m", "initial")
            command(git, "clone", ".", env["LOCAL_REMOTE"])
            command(git, "-C", env["LOCAL_REMOTE"], "-c", "user.name=test", "-c", "user.email=test@example.invalid",
                    "commit", "--allow-empty", "-m", "new")
            (root / "git").write_text(
                '#!/bin/bash\nif [[ $1 == fetch ]]; then exec "$LOCAL_GIT" fetch "$LOCAL_REMOTE" main; fi\n'
                'exec "$LOCAL_GIT" "$@"\n')
            (root / "sudo").write_text('#!/bin/bash\necho "$@" > "$MARKER"\n')
            for tool in ("git", "sudo"):
                (root / tool).chmod(0o700)
            command("bash", "deploy.sh", "update")
            self.assertEqual(command(git, "log", "-1", "--format=%s").stdout.strip(), "new")
            marker = Path(env["MARKER"])
            self.assertEqual(marker.read_text().strip(), f"bash {deploy} upgrade")
            marker.unlink()
            (checkout / "unsaved").touch()
            with self.assertRaises(subprocess.CalledProcessError):
                command("bash", "deploy.sh", "update")
            command(git, "add", "unsaved")
            command(git, "commit", "-m", "independent")
            with self.assertRaises(subprocess.CalledProcessError):
                command("bash", "deploy.sh", "update")
            self.assertEqual(command(git, "log", "-1", "--format=%s").stdout.strip(), "independent")
            self.assertFalse(marker.exists())
