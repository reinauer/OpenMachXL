#!/usr/bin/env python3
"""Pass DesignDirect's MACH 5 JEDEC files through the native fuse codec.

Each case of tests/mach5-reference/manifest.json names a JEDEC file that
DesignDirect's fitter wrote. tools/jedec.py reads it and checks both of its
checksums. The driver decodes the fuses into the fields of the device,
encodes the fields again and writes the JEDEC file of the result. The fields
must encode to the fuses they were read from, and the native file must equal
DesignDirect's byte for byte from the NOTE DEVICE line to the end of the
user-code record: the notes with the placement, the fuse counts, every L
line, the E field, the fuse checksum and the user code. The free text before
the notes is not compared; it names the tool and the date. The .pla and
.plc files of a case belong to tests/mach5_placed_fit.py.

With JEDEC files as further arguments the same check runs on those files
instead of the cases of the manifest.
"""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from jedec import compare, parse

driver = Path(sys.argv[1]).resolve()
corpus = ROOT / 'tests/mach5-reference'
if len(sys.argv) > 2:
    cases = [(str(path), Path(path), None) for path in sys.argv[2:]]
else:
    manifest = json.loads((corpus / 'manifest.json').read_text())
    cases = []
    for case in manifest['cases']:
        for file, digest in case['sha256'].items():
            if hashlib.sha256((corpus / file).read_bytes()).hexdigest() != digest:
                raise AssertionError(f'{file}: fixture changed')
            if file.endswith('.JED'):
                cases.append((f"{case['part']} {case['name']}", corpus / file, case['part']))


def records(data):
    """The compared part of a file: from the NOTE DEVICE line to ETX."""
    return data[data.index(b'NOTE DEVICE'):data.index(b'\x03')]


failures = []
with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    for label, path, part in cases:
        data = path.read_bytes()
        reference = parse(data)
        if part is not None and reference.device != part:
            failures.append(f'{label}: the file names {reference.device}')
            continue
        placement = []
        for note in re.findall(rb'NOTE (?:PINS|NODES) [^*]*\*', data):
            pin = re.fullmatch(rb'NOTE PINS +(\S+) : (\S+)\*', note)
            node = re.fullmatch(rb'NOTE NODES +(\S+) : S(\d+)B([a-d])M(\d+) *\*', note)
            if pin:
                placement.append(f'pin {pin[2].decode()} {pin[1].decode()}')
            elif node:
                number = 16 * (4 * int(node[2]) + b'abcd'.index(node[3])) + int(node[4])
                placement.append(f'node {number} {node[1].decode()}')
            else:
                raise AssertionError(f'{label}: unknown note {note!r}')
        (work / 'fuses').write_bytes(reference.fuses)
        (work / 'electrical').write_bytes(reference.electrical_fuses)
        (work / 'placement').write_text(''.join(line + '\n' for line in placement))
        result = subprocess.run([str(driver), str(work / 'fuses'), str(work / 'electrical'), reference.device,
                                 str(work / 'placement')], capture_output=True, timeout=600)
        if result.returncode:
            failures.append(f'{label}: {result.stderr.decode(errors="replace").strip()}')
            continue
        comparison = compare(reference, parse(result.stdout))
        if not comparison['equal']:
            failures.append(f'{label}: differs from DesignDirect: {comparison}')
        elif records(result.stdout) != records(data):
            ours, theirs = records(result.stdout).split(b'\r\n'), records(data).split(b'\r\n')
            line = next((n for n, (a, b) in enumerate(zip(ours, theirs)) if a != b), min(len(ours), len(theirs)))
            failures.append(f'{label}: same fuses, but the file differs from DesignDirect at line {line + 1} '
                            f'after NOTE DEVICE: {ours[line:line + 1]} for {theirs[line:line + 1]}')
        else:
            print(f'{label}: {len(reference.fuses)} main and {len(reference.electrical_fuses)} electrical fuses, '
                  f'{len(placement)} placed signals and {len(records(data))} bytes match DesignDirect')
if failures:
    print('\n'.join(failures), file=sys.stderr)
    sys.exit(1)
