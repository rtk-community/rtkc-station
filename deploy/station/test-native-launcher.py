#!/usr/bin/env python3
"""Native launcher coordination, temporary PC files only; no real service."""
import fcntl, os, subprocess, sys, tempfile, time, unittest
from pathlib import Path
BINARIES = sys.argv[1:]
sys.argv = sys.argv[:1]
LAUNCHER = Path(__file__).resolve().with_name("station-launcher.sh")
class NativeGuard(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.base = self.root / "base"
        self.versions = self.base / "bin"
        self.versions.mkdir(parents=True)
        self.installed = self.root / "installed"
        self.installed.write_text("#!/bin/sh\necho selected\n")
        self.installed.chmod(0o700)
        self.env = dict(os.environ, STATION_BASE_DIR=str(self.base))
    def tearDown(self): self.tmp.cleanup()
    def command(self, binary): return [binary, "--launcher-guard", str(LAUNCHER), str(self.installed)]
    def run_guard(self, binary):
        return subprocess.run(self.command(binary), env=self.env, capture_output=True, text=True, timeout=5)
    def test_conflicting_process_and_release(self):
        lock = self.versions / ".update.lock"
        with lock.open("w") as held:
            lock.chmod(0o600)
            fcntl.flock(held, fcntl.LOCK_EX | fcntl.LOCK_NB)
            for binary in BINARIES:
                self.assertNotEqual(self.run_guard(binary).returncode, 0)
                self.assertFalse((self.versions / "installed.sha256").exists())
        self.installed.write_text("""#!/usr/bin/python3
import fcntl, os
from pathlib import Path
for entry in Path('/proc/self/fd').iterdir():
    try: target = os.readlink(entry)
    except FileNotFoundError: continue
    assert not target.endswith('/.update.lock'), target
with open(Path(os.environ['STATION_BASE_DIR']) / 'bin/.update.lock', 'r+') as f:
    fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
print('released')
""")
        for binary in BINARIES:
            result = self.run_guard(binary)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('released', result.stdout)
    def test_unsafe_locks_fail_without_blocking(self):
        lock = self.versions / ".update.lock"
        outside = self.root / "outside"; outside.write_text('keep')
        for binary in BINARIES:
            for kind in ['link', 'fifo', 'shared', 'hardlink']:
                if kind == 'link': lock.symlink_to(outside)
                elif kind == 'fifo': os.mkfifo(lock, 0o600)
                elif kind == 'shared': lock.write_text(''); lock.chmod(0o644)
                else: os.link(outside, lock)
                self.assertNotEqual(self.run_guard(binary).returncode, 0, kind)
                self.assertEqual(outside.read_text(), 'keep')
                lock.unlink()
    def test_directory_replacement_stays_anchored(self):
        fake = self.root / 'commands'; fake.mkdir()
        ready = self.root / 'ready'; gate = self.root / 'gate'
        helper = fake / 'sha256sum'
        helper.write_text('#!/bin/sh\ntouch "$READY"\nwhile [ ! -e "$GATE" ]; do sleep 0.01; done\nexec /usr/bin/sha256sum "$@"\n')
        helper.chmod(0o700)
        self.env.update(PATH=str(fake)+':'+os.environ['PATH'], READY=str(ready), GATE=str(gate))
        process = subprocess.Popen(self.command(BINARIES[0]), env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            deadline = time.monotonic()+5
            while not ready.exists() and time.monotonic()<deadline: time.sleep(.01)
            self.assertTrue(ready.exists())
            retained = self.root / 'retained'; self.versions.rename(retained)
            outside = self.root / 'outside'; outside.mkdir()
            self.versions.symlink_to(outside)
            gate.touch()
            stdout, stderr = process.communicate(timeout=5)
            self.assertEqual(process.returncode, 0, stderr)
            self.assertTrue((retained / 'installed.sha256').is_file())
            self.assertEqual(list(outside.iterdir()), [])
        finally:
            if process.poll() is None: process.kill(); process.wait()
    def test_installed_change_preserves_legacy_backup(self):
        legacy = self.versions / 'system'; legacy.mkdir()
        witness = legacy / 'rtkc-station'; witness.write_bytes(b'preserve')
        version = self.versions / '9.9.9'; version.mkdir()
        executable = version / 'rtkc-station'
        executable.write_text('#!/bin/sh\necho pushed\n'); executable.chmod(0o700)
        (self.versions / 'current').symlink_to('9.9.9')
        (self.versions / 'installed.sha256').write_text('a'*64+'\n')
        result = self.run_guard(BINARIES[0])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), 'selected')
        self.assertEqual(witness.read_bytes(), b'preserve')
        self.assertFalse((self.versions / 'current').exists())

    def test_hash_failure_preserves_selection(self):
        fake = self.root / 'commands'; fake.mkdir()
        helper = fake / 'sha256sum'
        self.env['PATH'] = str(fake)+':'+os.environ['PATH']
        marker = self.versions / 'installed.sha256'
        marker.write_text('a'*64+'\n')
        version = self.versions / '9.9.9'; version.mkdir()
        executable = version / 'rtkc-station'
        executable.write_text('#!/bin/sh\necho pushed\n'); executable.chmod(0o700)
        current = self.versions / 'current'; current.symlink_to('9.9.9')
        for body in ['exit 1', "printf '%s\\n' '"+'b'*64+"'; exit 1", 'echo malformed; exit 0']:
            helper.write_text('#!/bin/sh\n'+body+'\n'); helper.chmod(0o700)
            result = self.run_guard(BINARIES[0])
            self.assertNotEqual(result.returncode, 0, body)
            self.assertEqual(result.stdout, '')
            self.assertEqual(marker.read_text(), 'a'*64+'\n')
            self.assertEqual(os.readlink(current), '9.9.9')
            self.assertEqual(list((self.versions / 'history').iterdir()), [])
    def test_history_replacement_stays_anchored(self):
        import json
        history = self.versions / 'history'; history.mkdir()
        pending = {'update_id': 1, 'attempts': 3}
        (self.versions / 'pending.json').write_text(json.dumps(pending))
        fake = self.root / 'commands'; fake.mkdir()
        ready = self.root / 'ready'; gate = self.root / 'gate'
        helper = fake / 'sha256sum'
        helper.write_text('#!/bin/sh\ntouch "$READY"\nwhile [ ! -e "$GATE" ]; do sleep 0.01; done\nexec /usr/bin/sha256sum "$@"\n')
        helper.chmod(0o700)
        self.env.update(PATH=str(fake)+':'+os.environ['PATH'], READY=str(ready), GATE=str(gate))
        process = subprocess.Popen(self.command(BINARIES[0]), env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            deadline = time.monotonic()+5
            while not ready.exists() and time.monotonic()<deadline: time.sleep(.01)
            self.assertTrue(ready.exists())
            retained = self.root / 'old-history'; history.rename(retained)
            outside = self.root / 'outside-history'; outside.mkdir()
            history.symlink_to(outside)
            gate.touch()
            _, stderr = process.communicate(timeout=5)
            self.assertEqual(process.returncode, 0, stderr)
            saved = list(retained.glob('*pending-rolled-back*.json'))
            self.assertEqual(len(saved), 1)
            self.assertEqual(json.loads(saved[0].read_text()), pending)
            self.assertEqual(list(outside.iterdir()), [])
        finally:
            if process.poll() is None: process.kill(); process.wait()
    def test_version_special_files_refused_before_hash_write(self):
        version = self.versions / '9.9.9'; version.mkdir()
        (self.versions / 'current').symlink_to(version.name)
        leaf = version / 'rtkc-station'
        witness = self.root / 'witness'; witness.write_text('#!/bin/sh\necho forbidden\n'); witness.chmod(0o700)
        for binary in BINARIES:
            for kind in ['link', 'fifo', 'hardlink', 'directory']:
                if kind == 'link': leaf.symlink_to(witness)
                elif kind == 'fifo': os.mkfifo(leaf)
                elif kind == 'hardlink': os.link(witness,leaf)
                else: leaf.mkdir()
                result = self.run_guard(binary)
                self.assertNotEqual(result.returncode,0,kind)
                self.assertEqual(result.stdout,'')
                self.assertFalse((self.versions/'installed.sha256').exists())
                if kind == 'directory': leaf.rmdir()
                else: leaf.unlink()
    def exercise_version_replacement(self, rollback):
        import hashlib, json
        version = self.versions / ('system' if rollback else '9.9.9'); version.mkdir()
        executable = version / 'rtkc-station'
        executable.write_text('#!/bin/sh\necho retained-version\n'); executable.chmod(0o700)
        (self.versions / ('previous' if rollback else 'current')).symlink_to(version.name)
        if rollback:
            (self.versions / 'pending.json').write_text(json.dumps({'update_id':1,'attempts':3}))
        (self.versions / 'installed.sha256').write_text(hashlib.sha256(self.installed.read_bytes()).hexdigest()+'\n')
        fake = self.root / 'commands'; fake.mkdir()
        ready = self.root / 'ready'; gate = self.root / 'gate'
        helper = fake / 'sha256sum'
        helper.write_text('#!/bin/sh\ntouch "$READY"\nwhile [ ! -e "$GATE" ]; do sleep 0.01; done\nexec /usr/bin/sha256sum "$@"\n'); helper.chmod(0o700)
        self.env.update(PATH=str(fake)+':'+os.environ['PATH'], READY=str(ready), GATE=str(gate))
        process = subprocess.Popen(self.command(BINARIES[0]), env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            deadline = time.monotonic()+5
            while not ready.exists() and time.monotonic()<deadline: time.sleep(.01)
            self.assertTrue(ready.exists())
            retained = self.root / 'old-version'; version.rename(retained)
            outside = self.root / 'outside-version'; outside.mkdir()
            attack = outside / 'rtkc-station'; attack.write_text('#!/bin/sh\necho outside-version\n'); attack.chmod(0o700)
            version.symlink_to(outside)
            gate.touch()
            stdout, stderr = process.communicate(timeout=5)
            self.assertEqual(process.returncode,0,stderr)
            self.assertEqual(stdout.strip(),'retained-version')
        finally:
            if process.poll() is None: process.kill(); process.wait()
    def test_current_version_replacement_keeps_open_binary(self):
        self.exercise_version_replacement(False)
    def test_rollback_version_replacement_keeps_open_binary(self):
        self.exercise_version_replacement(True)
if __name__ == '__main__':
    assert len(BINARIES)==2, 'pass Station and Master binaries'
    unittest.main()
