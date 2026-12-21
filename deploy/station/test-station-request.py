"""Banc Linux local du lecteur installé, sans service système."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    installer = Path(__file__).with_name("install.sh").read_text(encoding="utf-8")
    helper = installer.split("station-request.py <<'EOF2'\n", 1)[1].split("\nEOF2", 1)[0]
    with tempfile.TemporaryDirectory() as temp:
        base = Path(temp)
        script = base / "helper.py"
        script.write_text(helper, encoding="utf-8")
        for name, allowed in [("os", ("refresh", "upgrade")), ("power", ("reboot", "poweroff"))]:
            queue = base / name
            queue.mkdir()
            request = queue / "request"

            def read():
                return subprocess.run(
                    [sys.executable, "-I", script, base, name, *allowed],
                    capture_output=True, timeout=3,
                )

            for action in allowed:
                request.write_bytes(action.encode())
                result = read()
                assert result.returncode == 0 and result.stdout == f"{action}\n".encode()
                assert not request.exists()
            for invalid in (b"", b"r!e!b!o!o!t", b"reboot\0", b"refresh\n", b"upgrade" + b"x" * 100):
                request.write_bytes(invalid)
                assert read().returncode == 1 and not request.exists()
            witness = base / "witness"
            witness.write_bytes(allowed[0].encode())
            request.symlink_to(witness)
            assert read().returncode == 1 and not request.is_symlink()
            assert witness.read_bytes() == allowed[0].encode()
            os.mkfifo(request)
            assert read().returncode == 1 and not request.exists()
            queue.rmdir()
            other = base / f"{name}-other"
            other.mkdir()
            (other / "request").write_bytes(allowed[0].encode())
            queue.symlink_to(other, target_is_directory=True)
            assert read().returncode == 1 and (other / "request").exists()
    print("Demandes système : actions exactes, suffixes, liens et FIFO vérifiés.")


if __name__ == "__main__":
    main()
