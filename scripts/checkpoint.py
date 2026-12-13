"""Private, single-invocation checkpoints for offline overlay discovery."""
import hashlib
import json
import os
import subprocess

from bootstrap_aot import ROOT, sha


class Checkpoint:
    def __init__(self, directory):
        self.path = directory / "discovery.bin"
        self.binding = self.digest = None
        self.restores = 0
        self.cold = None

    @staticmethod
    def build_inputs():
        return {name: sha(ROOT / "src/runtime" / name) for name in ("checkpoint.hpp", "rdp_journal.hpp")}

    def execute(self, args, payload, timeout, identity, final):
        # Only the verified CPU overlay catalog may grow between passes.
        # The firmware, devices, RSP image IDs, compiler and input save must
        # still describe the exact same machine.
        self.cold = None
        binding = hashlib.sha256(json.dumps([identity, args[1:]], sort_keys=True).encode())
        binding.update(payload)
        key = binding.digest()
        env = os.environ.copy()
        for name in ("N64_RECORD", "N64_RESTORE"):
            env.pop(name, None)

        def run(mode=None):
            variables = dict(env, **{mode: str(self.path)}) if mode else env
            return subprocess.run(args, input=payload, stdout=subprocess.PIPE, timeout=timeout,
                                  cwd=args[0].parent, env=variables)

        if self.digest is None:
            if self.path.exists() or self.path.is_symlink():
                raise ValueError("Unexpected preparation checkpoint")
            native = run(None if final else "N64_RECORD")
            if native.returncode == 3 and self.path.is_file() and not self.path.is_symlink():
                self.digest, self.binding = sha(self.path), key
            return native
        if key != self.binding:
            return run()
        if self.path.is_symlink() or sha(self.path) != self.digest:
            raise ValueError("Changed preparation checkpoint")
        resumed = run("N64_RESTORE")
        if resumed.returncode not in (0, 3):
            raise ValueError("Native checkpoint restoration failed")
        self.restores += 1
        self.cold = run
        return resumed

    def confirm(self, resumed):
        if self.cold:
            cold = self.cold()
            self.cold = None
            if resumed.returncode != cold.returncode or resumed.stdout != cold.stdout:
                raise ValueError("Preparation checkpoint differs from full boot")
