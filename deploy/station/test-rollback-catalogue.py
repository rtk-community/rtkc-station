"""Exerce le retour RTKBase avec systemctl simulé."""
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).with_name("install.sh").read_text(encoding="utf-8")
catalogue = next(line for line in source.splitlines() if line.startswith("RTKBASE_UNITS="))
function = source.split("rollback() {", 1)[1].split('\nif [ "$ACTION" = rollback ]', 1)[0]


def retour(state):
    script = '\n'.join([
        catalogue, 'STATE="$1"; RENDU="$1.rendu"', 'say() { :; }', 'warn() { :; }',
        'die() { printf "DIE %s\\n" "$*"; exit 3; }',
        'retirer_pare_feu_station() { echo "CALL retrait"; }',
        'systemctl() { printf "CALL %s\\n" "$*"; [ "$1" != is-active ]; }',
        "rollback() {" + function, "rollback",
    ])
    result = subprocess.run(["bash", "-c", script, "test", str(state)],
                            text=True, capture_output=True, timeout=3)
    calls = [line for line in result.stdout.splitlines() if line.startswith(("CALL ", "DIE "))]
    return result.returncode, calls


with tempfile.TemporaryDirectory() as directory:
    state = Path(directory) / "state"
    rendu = state.with_suffix(".rendu")
    # Même après une ligne valide, une unité étrangère ou une option interdit tout arrêt.
    for texte in ("str2str_tcp\nssh\n--all\nstr2str_ntrip_A\n",
                  "str2str_tcp\n--all\n", "str2str_tcp\nssh\n"):
        state.write_text(texte)
        rc, calls = retour(state)
        assert rc == 3, (rc, calls)
        assert calls == ["DIE service inconnu dans le relevé"], calls
        assert not rendu.exists()
    state.write_text("str2str_tcp\nstr2str_ntrip_A\n")
    rc, calls = retour(state)
    assert rc == 0 and rendu.is_file(), (rc, calls)
    assert calls == [
        "CALL disable --now rtkc-station",
        "CALL is-active --quiet rtkc-station",
        "CALL retrait",
        "CALL enable --now str2str_tcp",
        "CALL enable --now str2str_ntrip_A",
    ], calls
print("Retour RTKBase : catalogue autorisé, relevé invalide refusé avant tout changement.")
