"""Keep deployment checks in the existing Linux host-test job, without installing services."""

from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(sys.platform.startswith("linux"), "service management targets Linux")
class DeploymentTests(unittest.TestCase):
    def test_shell_entry_point_from_other_directory(self):
        subprocess.run(["bash", str(ROOT / "deploy.sh"), "--check"],
                       cwd=ROOT / "scripts", timeout=30, check=True)

    def test_combined_help_is_read_only(self):
        result = subprocess.run(["bash", str(ROOT / "deploy.sh"), "all", "--help"],
                                capture_output=True, text=True, timeout=10, check=True)
        self.assertIn("--env-file", result.stdout)

    def test_manager_and_korean_store(self):
        subprocess.run([sys.executable, "-B", "-m", "unittest", "discover", "-v"],
                       cwd=ROOT / "deploy_mcp_service", timeout=90, check=True)
