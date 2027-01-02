"""Exercise the launcher setup contract without installing system software."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import prepare_windows as setup
import bootstrap_cmake


class CMakeTests(unittest.TestCase):
    def test_reject_corrupt_offline_archive_before_execution(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(subprocess, "check_output") as execute:
            cache = Path(tmp)
            filename = f"cmake-{bootstrap_cmake.VERSION}-{bootstrap_cmake.host_asset()}"
            (cache / filename).write_bytes(b"corrupt")
            with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch"):
                bootstrap_cmake.ensure_cmake(cache)
            execute.assert_not_called()
            self.assertEqual([p.name for p in cache.iterdir()], [filename])


class SetupTests(unittest.TestCase):
    def setUp(self):
        private = patch("client_tools.ensure_tools")
        private.start()
        self.addCleanup(private.stop)
        platform = patch.object(sys, "platform", "win32")
        platform.start()
        self.addCleanup(platform.stop)
        argv = patch.object(sys, "argv", ["setup.py", "cli.py", "prepare", "game & name"])
        argv.start()
        self.addCleanup(argv.stop)

    def test_first_prepare_resumes_same_command(self):
        with patch.object(setup, "configure", side_effect=[False, True]), \
                patch.object(setup, "install") as install, \
                patch.object(setup.runpy, "run_path") as run:
            setup.main()
            install.assert_called_once_with()
            run.assert_called_once_with("cli.py", run_name="__main__")
            self.assertEqual(sys.argv, ["cli.py", "prepare", "game & name"])

    def test_ready_never_installs(self):
        with patch.object(setup, "configure", return_value=True), \
                patch.object(setup, "install") as install, patch.object(setup.runpy, "run_path"):
            setup.main()
            install.assert_not_called()

    def test_canceled_before_download(self):
        with patch.object(setup, "configure", return_value=False), \
                patch.object(setup, "consent", side_effect=RuntimeError("canceled")), \
                patch.object(setup.subprocess, "run") as run:
            with self.assertRaisesRegex(RuntimeError, "canceled"):
                setup.main()
            run.assert_not_called()

    def test_installer_components_and_cancel(self):
        with patch.object(setup, "consent"), patch.object(setup, "verify_installer"), \
                patch.object(setup.subprocess, "run"), \
                patch.object(setup, "run_installer", return_value=3010) as invoked:
            with self.assertRaisesRegex(RuntimeError, "Restart Windows"):
                setup.install()
            self.assertEqual(invoked.call_args.args[1], [setup.VC, setup.SDK, setup.NINJA_COMPONENT])

    def test_existing_build_tools(self):
        with patch.object(setup, "LOCATOR") as locator, patch.object(setup.subprocess, "check_output") as query:
            locator.is_file.return_value = False
            self.assertEqual(setup.installer_arguments(["clang"]), ["--wait", "--add", "clang"])
            locator.is_file.return_value = True
            query.return_value = b'[{"channelId":"VisualStudio.18.Release","installationPath":"C:/Build Tools"}]'
            args = setup.installer_arguments(["clang"])
            self.assertEqual(args[:3], ["modify", "--installPath", "C:/Build Tools"])
            self.assertEqual(args[-2:], ["--add", "clang"])

    def test_invalid_publisher_never_runs(self):
        with patch.object(setup, "consent"), \
                patch.object(setup, "verify_installer", side_effect=ValueError("invalid publisher")), \
                patch.object(setup.subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "invalid publisher"):
                setup.install()
            self.assertEqual(run.call_count, 1)
            self.assertEqual(run.call_args.args[0][0].name, "curl.exe")


if __name__ == "__main__":
    unittest.main()
