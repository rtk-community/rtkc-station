#!/usr/bin/env python3
"""Reject unsafe import files through the real Station CLI, without hardware or services."""
import os, subprocess, sys, tempfile, unittest
from pathlib import Path
BINARIES = sys.argv[1:]; sys.argv = sys.argv[:1]
class ImportSource(unittest.TestCase):
    def test_unsafe_sources_do_not_write_configuration(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d); witness = root / 'witness'; witness.write_text('synthetic only')
            link = root / 'link'; link.symlink_to(witness)
            fifo = root / 'fifo'; os.mkfifo(fifo)
            large = root / 'large'
            with large.open('wb') as f: f.truncate(4*1024*1024+1)
            directory = root / 'directory'; directory.mkdir()
            for binary in BINARIES:
                for source in [link, fifo, large, directory]:
                    target = root / 'destination/station.toml'
                    result = subprocess.run([binary, '--config', str(target), '--import-rtkbase', str(source)], capture_output=True, timeout=5)
                    self.assertNotEqual(result.returncode,0, str(source))
                    self.assertFalse(target.parent.exists())
                    self.assertEqual(witness.read_text(),'synthetic only')
    def test_relative_regular_source_reaches_import_validation(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / 'settings.conf').write_text("[main]\nreceiver_format='ubx'\ncom_port='ttyACM0'\n")
            for binary in BINARIES:
                result = subprocess.run([binary, '--config', str(root/'out/station.toml'), '--import-rtkbase', 'settings.conf'], cwd=d, capture_output=True, timeout=5)
                self.assertEqual(result.returncode,0, result.stderr.decode(errors='replace'))
                self.assertTrue((root/'out/station.toml').is_file())
                (root/'out/station.toml').unlink()
if __name__ == '__main__':
    assert len(BINARIES)==2
    unittest.main()
