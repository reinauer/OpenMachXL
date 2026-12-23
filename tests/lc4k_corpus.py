#!/usr/bin/env python3
"""Fit local ispMACH 4000 designs with the pins of the fuse maps they came with
and prove the fits equivalent with FuseCraft's jedcompare.

lc4k_corpus.py MACHFITR LC4K_CHECK

LC4K_CORPUS names a directory with pairs NAME.tt4 and NAME.jed (a fit of
the same design to an ispMACH 4000 part) and, if the project
has one, its NAME.lci; LC4K_JEDCOMPARE names the jedcompare program.
Without them the test is skipped. The designs stay where they are; the
fits go to a scratch directory. Every design is fitted with the pins its
fuse map names and compared with that map, sequentially where it has
registers; a proof that runs into jedcompare's limits falls back to random
sequences. A map that does not even compare equal to itself (a loop through
pins that leaves them undetermined) cannot judge a fit; such designs are
only checked with lc4k_check. Every design is also fitted without the pins
and checked with lc4k_check.
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

fitter, checker = (Path(p).resolve() for p in sys.argv[1:3])
corpus, jedcompare = os.environ.get('LC4K_CORPUS'), os.environ.get('LC4K_JEDCOMPARE')
if not corpus or not jedcompare:
    print('LC4K_CORPUS and LC4K_JEDCOMPARE are not set: skipped')
    sys.exit(77)
LC4K = re.compile(r'^L[AC]4(032|064|128|256|384|512)', re.I)


def run(args, cwd=None, timeout=1800):
    return subprocess.run([str(a) for a in args], cwd=cwd, capture_output=True, text=True, timeout=timeout)


pairs = []
for tt4 in sorted(Path(corpus).rglob('*')):
    if tt4.suffix.lower() != '.tt4' or not tt4.is_file():
        continue
    jeds = [p for p in tt4.parent.iterdir() if p.suffix.lower() == '.jed' and p.stem.lower() == tt4.stem.lower()]
    if not jeds:
        continue
    text = jeds[0].read_text(errors='replace')
    device = re.search(r'NOTE DEVICE NAME\s*:\s*([^\s*]+)', text)
    if device and LC4K.search(device.group(1)):
        pairs.append((tt4, jeds[0], device.group(1), text))
if not pairs:
    print(f'{corpus}: no ispMACH 4000 designs: skipped')
    sys.exit(77)

failures = []
with tempfile.TemporaryDirectory() as directory:
    for index, (tt4, jed, device, text) in enumerate(pairs):
        label = f'{tt4.relative_to(corpus)} ({device})'
        work = Path(directory) / str(index)
        work.mkdir()
        # The project's constraints, if it has them, with the pins of the map.
        own = [p for p in tt4.parent.iterdir() if p.suffix.lower() == '.lci' and p.stem.lower() == tt4.stem.lower()]
        constraints = re.sub(r'(?ms)^\[(Device|Location Assignments)\].*?(?=^\[|\Z)', '',
                             own[0].read_text(errors='replace')) if own else ''
        lines = ['[Device]', f'PartNumber = {device};', '', '[Location Assignments]']
        lines += [f'{name} = Pin, {pin}, -, -, -;' for name, pin in re.findall(r'NOTE PINS\s+(\S+)\s*:\s*(\S+)\s*:', text)]
        (work / 'pins.lci').write_text(constraints + '\n' + '\n'.join(lines) + '\n')
        shutil.copyfile(tt4, work / 'design.tt4')
        result = run([fitter, 'design.tt4', '-lci', 'pins.lci'], work)
        if result.returncode:
            failures.append(f'{label}: {result.stderr.strip()}')
            continue
        sequential = bool(re.search(r'\.(C|LH)\b', (work / 'design.tt4').read_text()))
        args = [jedcompare, *(['--sequential', '--max-states', '200000', '--max-transitions', '5000000']
                              if sequential else [])]
        compare = run([*args, 'design.jed', jed], work)
        if not sequential and 'use --sequential' in compare.stdout + compare.stderr:
            # Outputs that feed the array back.
            sequential = True
            args = [jedcompare, '--sequential', '--max-states', '200000', '--max-transitions', '5000000']
            compare = run([*args, 'design.jed', jed], work)
        how = 'equivalent'
        if compare.returncode == 2:
            sample = [jedcompare, *(['--sequential'] if sequential else []), '--sample', '2000', '--sample-length', '100']
            compare = run([*sample, 'design.jed', jed], work)
            how = 'no difference in 2000 random sequences'
            if compare.returncode == 3:
                compare.returncode = 0
            elif compare.returncode and run([*sample, jed, jed], work).returncode not in (0, 3):
                how = 'not comparable: the map it came with differs from itself'
                compare.returncode = 0
        if compare.returncode:
            failures.append(f'{label}: differs from the map it came with: {(compare.stdout + compare.stderr).strip()}')
            continue
        check = run([checker, 'design.tt4', 'design.jed', '-lci', 'pins.lci', '-defaults'], work)
        if check.returncode:
            failures.append(f'{label}: {check.stderr.strip()}')
            continue
        free = work / 'free'
        free.mkdir()
        shutil.copyfile(tt4, free / 'design.tt4')
        result = run([fitter, 'design.tt4', '-dev', device], free)
        if result.returncode:
            failures.append(f'{label} without its pins: {result.stderr.strip()}')
            continue
        check = run([checker, 'design.tt4', 'design.jed', '-defaults'], free)
        if check.returncode:
            failures.append(f'{label} without its pins: {check.stderr.strip()}')
            continue
        print(f'{label}: {how}; fitted and checked without its pins')
if failures:
    print('\n'.join(failures), file=sys.stderr)
    sys.exit(1)
