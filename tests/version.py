import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from compute_version import build_version, replay


class Version(unittest.TestCase):
    def test_family_history(self):
        history = ""
        for message, expected in [
            ("chore: setup", "0.0.0"), ("feat(cli): inspect", "0.1.0"), ("fix: repair", "0.1.1"),
            ("perf(hash): stream", "0.1.2"), ("Merge branch 'topic'", "0.1.2"),
            ("Feat: invalid", "0.1.2"), ("fix:missing space", "0.1.2"),
            ("feat!: replace", "0.2.0"), ("docs: change\x1fBREAKING CHANGE: old", "0.3.0"),
            ("chore: stable\x1fRelease-As: 1.0.0", "1.0.0"), ("feat(api)!: incompatible", "2.0.0"),
            ("fix: notes\x1fmentions BREAKING CHANGE: inline", "2.0.1"),
            ("build: change\x1fBREAKING-CHANGE: new", "3.0.0"),
        ]:
            history += message + "\x1e\n"
            self.assertEqual(replay(history), expected)
        for lower in ("3.0.0", "2.9.9"):
            with self.assertRaises(ValueError):
                replay(history + "chore: release\x1fRelease-As: " + lower)

    def test_channels(self):
        def version(event, ref):
            return build_version("0.1.0", event, ref, "17")
        self.assertEqual(version(None, ""), "0.1.0-dev")
        for event in ("pull_request", "workflow_dispatch"):
            self.assertEqual(version(event, "refs/tags/v0.1.0"), "0.1.0-ci.17")
        self.assertEqual(version("push", "refs/heads/main"), "0.1.0-ci.17")
        for suffix in ("", "-rc.1", "-alpha.2", "-beta", "-preview.1", "-technical-preview"):
            self.assertEqual(version("push", "refs/tags/v0.1.0" + suffix), "0.1.0" + suffix)
        for tag in ("v0.0.1", "v0.1.0-rc.01", "0.1.0", "v0.1.0-ci.1"):
            with self.assertRaises(ValueError):
                version("push", "refs/tags/" + tag)


if __name__ == "__main__":
    unittest.main()
