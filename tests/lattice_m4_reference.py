#!/usr/bin/env python3
"""Fit PLAs for the Lattice MACH 4 and 4A packages with ispLEVER's placement.

Each case of tests/lattice-m4-reference/manifest.json names a PLA, the
placement ispLEVER Machfitr chose for it and the JEDEC file it wrote. The
native fitter runs as `machfitr NAME.pla OPTION... +p NAME.plc` and must
write the same main fuses and the same electrical fuses: zero hold time,
block power, slew rates and, on MACH 4A parts, the pull-up bit. The device
header is not compared; ispLEVER writes its own device names.
"""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from jedec import read, compare

fitter = Path(sys.argv[1]).resolve()
corpus = ROOT / 'tests/lattice-m4-reference'
manifest = json.loads((corpus / 'manifest.json').read_text())
failures = []
with tempfile.TemporaryDirectory() as directory:
    for index, case in enumerate(manifest['cases']):
        label = f"{case['device']} {case['name']}"
        for file, digest in case['sha256'].items():
            if hashlib.sha256((corpus / file).read_bytes()).hexdigest() != digest:
                raise AssertionError(f'{file}: fixture changed')
        work = Path(directory) / str(index)
        work.mkdir()
        for suffix in ('pla', 'plc'):
            shutil.copyfile(corpus / case['device'] / f"{case['name']}.{suffix}", work / f"{case['name']}.{suffix}")
        result = subprocess.run([str(fitter), f"{case['name']}.pla", *case['options'], '+p', f"{case['name']}.plc"],
                                cwd=work, capture_output=True, timeout=600)
        output = work / f"{case['name']}.jed"
        if result.returncode or not output.exists():
            failures.append(f'{label}: native fitting failed: {result.stderr.decode(errors="replace").strip()}')
            continue
        comparison = compare(read(corpus / case['device'] / f"{case['name']}.jed"), read(output))
        if not (comparison['fuses_equal'] and comparison['electrical_fuses_equal']):
            failures.append(f'{label}: differs from ispLEVER: {comparison}')
            continue
        print(f'{label}: main and {comparison["electrical_fuse_counts"][1]} electrical fuses match ispLEVER')
if failures:
    print('\n'.join(failures), file=sys.stderr)
    sys.exit(1)
