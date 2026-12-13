#!/usr/bin/env python3
"""A MACHFITR run that fails leaves an existing JEDEC file as it was.

machfitr writes NAME.jed as NAME.jed.new and renames it once every output
is complete. Each case fits a good PLA, then runs a failing one under the
same name: a PLA that does not fit (z8007), a MACH 5 PLA that fits but
whose placement file (--save-placement) cannot be written, and the good
PLA again with a directory in the way of the temporary file, which stands
for a disk that cannot be written. The run must fail, the earlier JEDEC
file must be the same byte for byte and no temporary file may stay behind.
"""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
fitter = Path(sys.argv[1]).resolve()
corpus = ROOT / 'tests/machfitr-pla-reference'


def run(work, *options):
    return subprocess.run([str(fitter), 'design.pla', *options], cwd=work, capture_output=True, text=True,
                          timeout=600)


# failing PLA, its options, the message, whether the temporary file is blocked
cases = [('r11101.pla', [], 'z8007', False),
         ('../mach5-reference/MACH192208/rd01.pla', ['--save-placement', 'placement'], 'Cannot write placement',
          False),
         ('c110.pla', [], 'Cannot write design.jed', True)]
for failing, options, message, block in cases:
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        shutil.copyfile(corpus / 'c110.pla', work / 'design.pla')
        result = run(work)
        assert result.returncode == 0, result.stderr
        jedec = work / 'design.jed'
        before = jedec.read_bytes()
        shutil.copyfile(corpus / failing, work / 'design.pla')
        if block:
            (work / 'design.jed.new').mkdir()
        (work / 'placement').mkdir()
        result = run(work, *options)
        assert result.returncode != 0, (failing, result.stderr)
        assert message in result.stderr, (failing, result.stderr)
        assert jedec.read_bytes() == before, failing
        if block:
            (work / 'design.jed.new').rmdir()
        left = [p.name for p in work.iterdir() if p.name.endswith('.new')]
        assert not left, (failing, left)
        print(f'{Path(failing).name}: {message}: earlier JEDEC file kept')
