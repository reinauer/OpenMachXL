#!/usr/bin/env python3
"""Fit other compilers' MACHFITR PLAs and compare with saved DOS MACHFITR runs.

Each case of tests/machfitr-pla-reference/manifest.json names a PLA, the
MACHFITR options and either the JEDEC file DOS MACHFITR wrote or the error
it reported. The native fitter runs as `machfitr NAME.pla OPTION...` in a
scratch directory and must write the same fuses, electrical fuses and device,
or fail without writing a JEDEC file. MACH446 follows the Lattice fitter
unless --compatibility, so its cases run with that option.
"""
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from jedec import read, compare

fitter = Path(sys.argv[1]).resolve()
corpus = ROOT / 'tests/machfitr-pla-reference'
manifest = json.loads((corpus / 'manifest.json').read_text())
failures = []
with tempfile.TemporaryDirectory() as directory:
    for index, case in enumerate(manifest['cases']):
        name, options = case['name'], case.get('options', [])
        label = ' '.join([name] + options)
        for file, digest in case['sha256'].items():
            if hashlib.sha256((corpus / file).read_bytes()).hexdigest() != digest:
                raise AssertionError(f'{file}: fixture changed')
        work = Path(directory) / str(index)
        work.mkdir()
        pla = work / Path(case['pla']).name.lower()
        shutil.copyfile(corpus / case['pla'], pla)
        mach446 = re.search(r'^#AMD DEVICE\s+mach446\s*$', pla.read_text(errors='replace'), re.M | re.I)
        native = [*options, '--compatibility'] if mach446 else options
        result = subprocess.run([str(fitter), pla.name, *native], cwd=work, capture_output=True, timeout=600)
        output = pla.with_suffix('.jed')
        if 'jedec' in case:
            if result.returncode or not output.exists():
                failures.append(f'{label}: native fitting failed: {result.stderr.decode(errors="replace").strip()}')
                continue
            # MACH446 writes the Lattice electrical form unless --compatibility.
            comparison = compare(read(corpus / case['jedec']), read(output),
                                 mach446_lattice='--compatibility' not in native)
            if not comparison['equal']:
                failures.append(f'{label}: differs from DOS: {comparison}')
                continue
            print(f'{label}: matches DOS MACHFITR')
        else:
            if result.returncode == 0 or output.exists():
                failures.append(f'{label}: fitted although DOS MACHFITR reports {case["error"]}')
                continue
            if case['error'] not in result.stderr.decode(errors='replace'):
                failures.append(f'{label}: expected {case["error"]}, got {result.stderr.decode(errors="replace")}')
                continue
            print(f'{label}: rejected like DOS MACHFITR ({case["error"]})')
for known in manifest['known_differences']:
    print(f"{' '.join([known['pla']] + known['options'])}: known difference: {known['reason']}")
if failures:
    print('\n'.join(failures), file=sys.stderr)
    sys.exit(1)
