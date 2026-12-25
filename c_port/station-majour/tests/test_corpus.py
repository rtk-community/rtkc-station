# SPDX-License-Identifier: AGPL-3.0-or-later
"""Contrôles des cibles de comparaison, sur deux exemples uniquement."""
from pathlib import Path
import tempfile
import subprocess
import sys

base = Path(__file__).resolve().parents[2]
src = Path(sys.argv[1]) if len(sys.argv)>1 else base/'station-majour/majour.mk'
text = src.read_text('utf-8')
targets = ('test-station-majour','normes-station-majour','asan-station-majour','valgrind-station-majour')
part = text[text.index('asan-station-majour: oracle-'):].split('if ls $$d/asan')[0]
ok = 'export ASAN_OPTIONS=' in part and 'UBSAN_OPTIONS=' in part
print('Journal commun à tous les bancs',ok)
with tempfile.TemporaryDirectory() as work:
    d = Path(work)
    (d/'station/gel-oracles').mkdir(parents=True)
    (d/'station/gel-oracles/station-majour.sommes.tsv').write_text('a\t1\nb\t1\n*\t2\n','utf-8')
    prefix = text[text.find('MJCONTROLES :=') if 'MJCONTROLES :=' in text else text.index('MJCORPUS   ='):text.index('MJTMP ')]
    for target in targets:
        assert '$(MJCORPUS)' in text.split(target+': oracle-')[1].split('\n\n')[0]
        tests = [('a\\nx',0,False),('a\\nb',0,True),('a\\nb',7,False),('a',0,False)]
        for lines,code,accept in tests:
            (d/'Makefile').write_text(prefix+"\nMJORACLE = sh -c 'printf \""+lines+"\\n\"; exit "+str(code)+"'\n"+target+":\n\t@$(MJCORPUS) cat >/dev/null\n","utf-8")
            r = subprocess.run(['make','-s','-j1',target],cwd=d,capture_output=True)
            if (r.returncode==0)!=accept:
                ok=False
                print(target,lines,code,'ECHEC',r.stderr[:200])
if not ok:
    raise SystemExit(1)
print("Contrôle des cibles OK")
