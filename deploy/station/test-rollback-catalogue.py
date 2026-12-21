"""Exerce le retour RTKBase avec systemctl simulé."""
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).with_name("install.sh").read_text(encoding="utf-8")
catalogue = next(line for line in source.splitlines() if line.startswith("RTKBASE_UNITS="))
function = source.split("rollback() {", 1)[1].split('\nif [ "$ACTION" = rollback ]', 1)[0]
with tempfile.TemporaryDirectory() as directory:
    state = Path(directory) / "state"
    state.write_text("str2str_tcp\nssh\n--all\nstr2str_ntrip_A\n")
    script = '\n'.join([
        catalogue, 'STATE="$1"', 'say() { :; }', 'warn() { :; }',
        'die() { printf "DIE %s\\n" "$*"; exit 3; }',
        'systemctl() { printf "CALL %s\\n" "$*"; }',
        "rollback() {" + function, "rollback",
    ])
    result = subprocess.run(["bash", "-c", script, "test", str(state)],
                            text=True, capture_output=True, timeout=3)
    calls = [line for line in result.stdout.splitlines() if line.startswith(("CALL ", "DIE "))]
    # Relevé à root depuis 0095 : une unité hors du catalogue est une altération, le retour
    # s'arrête là (rien hors catalogue n'est relancé, ni option injectée).
    assert result.returncode == 3, (result.returncode, result.stdout, result.stderr)
    assert calls == [
        "CALL disable --now rtkc-station",
        "CALL enable --now str2str_tcp",
        "DIE service inconnu dans le relevé",
    ], calls
print("Retour RTKBase : catalogue autorisé, unité étrangère refusée, rien d'autre relancé.")
