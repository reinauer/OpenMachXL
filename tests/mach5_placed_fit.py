#!/usr/bin/env python3
"""Fit the MACH 5 fixtures from their logic and their placement.

Each case of tests/mach5-reference/manifest.json names a JEDEC file that
DesignDirect's fitter wrote. Beside it are NAME.pla, the logic as the fuses
hold it, and NAME.plc, a placement that states every choice of the fit.
tools/mach5_placement.py regenerates both from the JEDEC file, and they must
be what it writes today. The native fitter runs as `machfitr NAME.pla
OPTION... +p NAME.plc` and must write DesignDirect's file byte for byte from
the NOTE DEVICE line to the end of the user-code record: the notes with the
placement, the fuse counts, every L line, the E field, the fuse checksum and
the user code. The text before the notes is not compared; it names the tool
and the date.

The fitter fills resources that no logic uses by the rules of DesignDirect's
fitter, and tools/mach5_placement.py checks a JEDEC file against the same
rules. Every fixture must pass that check.

A placement that does not fit the device or the design must be refused. The
script changes single records of one fixture and requires the message of
each refusal. A record that states another choice must give another file,
and one that states what the fitter does without it the same file. Without a
placement the fit must say that automatic fitting is missing. A PLA that
names the device by its library name instead of the ordering part number
must fit to the same fuses.
"""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from jedec import compare, parse
from mach5_placement import Translation

fitter = Path(sys.argv[1]).resolve()
corpus = ROOT / 'tests/mach5-reference'
manifest = json.loads((corpus / 'manifest.json').read_text())


def records(data):
    """The compared part of a file: from the NOTE DEVICE line to ETX."""
    return data[data.index(b'NOTE DEVICE'):data.index(b'\x03')]


def fit(work, name, pla, placement, options=()):
    """Runs the fitter in a new directory; returns its result and the JEDEC file or None."""
    work.mkdir()
    (work / f'{name}.pla').write_text(pla)
    if placement is not None:
        (work / f'{name}.plc').write_text(placement)
    result = subprocess.run([str(fitter), f'{name}.pla', *options, *(['+p', f'{name}.plc'] if placement else [])],
                            cwd=work, capture_output=True, timeout=600)
    output = work / f'{name}.jed'
    return result, output.read_bytes() if not result.returncode and output.exists() else None


# One record of MACH128100/pwr5.plc changed or removed, and what the fitter must say.
REFUSED = (
    ('Feed 0 114 a Pad', 'Route 0 114 a Pad', 'unknown placement record Route'),
    ('Feed 0 114 a Pad', 'Feed 0 114 a', 'malformed Feed record'),
    ('Feed 0 114 a Pad', 'Feed 0 113 a Pad', 'the pad of a cannot drive line 113'),
    ('Pin 94 c', 'Pin 93 c', 'pin 93 carries a already'),
    ('Pin 94 c', 'Pin 64 c', 'pin 64 is no I/O or clock pin'),
    ('Pin 94 c', 'Pin 94 c Comb x', 'malformed Pin record'),
    ('Pin 94 c', 'Node 94 c', 'placement pin/node type differs for c'),
    ('Input 0B 3 b 116', 'Input 0B 4 b 116', 'array input 4 of block 0B reads a already'),
    ('Input 0B 7 c 27', 'Input 0B 7 c 28', 'array input 7 of block 0B cannot read line 28'),
    ('Input 0B 7 c 27', 'Input 0B 7 a 27', 'line 27 of segment 0 does not carry a'),
    ('Input 0B 7 c 27', '', 'y1 reads c, which no array input of block 0B carries'),
    ('Listen 1 9 c 32', 'Listen 1 111 c 3', 'segment-interconnect line 3 is connected in segment 1 already'),
    ('Drive 32 c 0 27', 'Drive 32 a 0 27', 'line 27 of segment 0 does not carry a'),
    ('Drive 32 c 0 27', '', 'segment-interconnect line 32 does not carry c'),
    ('Cluster 0B 7 y1', 'Cluster 0B 12 y1', 'the macrocell of y1 cannot take cluster 12'),
    ('Cluster 0B 7 y1', '', 'cluster 7 of block 0B does not serve y1'),
    ('Term 0B 7.1 y1 1', 'Term 0B 7.0 y1 1', 'row 7.0 of block 0B holds a term already'),
    ('Term 0B 7.1 y1 1', 'Term 0B 7.1 y1 0', 'product term 0 of y1 has a row already'),
    ('Term 0B 7.1 y1 1', '', 'a product term of y1 has no row: Term record missing'),
    ('Clock 1A 2 q0', 'Clock 1A 3 q0', 'clock line 2 is the rising edge of its clock pin'),
    ('Clock 1A 2 q0', '', 'q0 has no clock line: Clock or Control record missing'),
    ('PinClock 1A 2 clk', 'PinClock 1A 2 a', 'a is on no clock pin'),
    ('PinClock 1A 2 clk', '', 'has no clock pin: PinClock record missing'),
    ('Power 0B MedLow', 'Power 0B Medium', 'unknown word Medium'),
    ('Power 0B MedLow', 'Power 0B MedLow\nPower 0B High', 'block 0B has a power level already'),
    ('Power 0B MedLow', 'Power 0B MedLow\nPower 1B High', 'block 1B holds no logic: its power level is Low'),
    ('Power 0B MedLow', 'Power 0B MedLow\nSlew y1 Slow\nSlew y1 Fast', 'y1 has a slew rate already'),
    ('Power 0B MedLow', 'Power 0B MedLow\nSlew a Slow', 'a has no macrocell'),
    ('FillRow 0B 7.2 0 1', 'FillRow 0B 7.1 0 1', 'row 7.1 of block 0B serves y1 and is not constant 0'),
    ('FillRow 0B 7.2 0 1', '', 'row 7.2 of block 0B must be constant 0 for the sum of y1'),
    ('FillSetReset q0 RI0 Reset', '', 'q0 has no set/reset line: FillSetReset record missing'),
    ('FillSetReset q0 RI0 Reset', 'FillSetReset y1 RI0 Reset', 'y1 is no register without set and reset'),
    ('FillInput 0A 7 104', 'FillInput 0A 18 104', 'array input 18 of block 0A has a source already'),
    ('FillSource 0A Cell 3 98', 'FillSource 0A Cell 3 114', 'that source element cannot drive line 114'),
    ('FillSource 0A Cell 3 98', 'FillSource 0C Pad 2 114', 'line 114 carries a'),
    ('FillCluster 0A 3 3', 'FillCluster 0A 3 11', 'macrocell 11 cannot take cluster 3'),
    ('FillPinClock 0A 0 1', 'FillPinClock 1A 2 1', 'that pin-clock selector is set already'),
)
# Changes that the fitter must accept: a record that states another choice gives another file, a
# record that states what the fitter does without it gives the same file.
ACCEPTED = (
    ('Power 0B MedLow', '', False),
    ('Power 0B MedLow', 'Power 0B MedLow\nSlew y1 Slow', False),
    ('Power 0B MedLow', 'Power 0B MedLow\nPower 0D High\nSlew y1 Fast', True),
)

failures = []
with tempfile.TemporaryDirectory() as directory:
    for index, case in enumerate(manifest['cases']):
        label = f"{case['part']} {case['name']}"
        for file, digest in case['sha256'].items():
            if hashlib.sha256((corpus / file).read_bytes()).hexdigest() != digest:
                raise AssertionError(f'{file}: fixture changed')
        stem = corpus / case['device'] / case['name']
        reference = stem.with_suffix('.JED').read_bytes()
        pla, placement = stem.with_suffix('.pla').read_text(), stem.with_suffix('.plc').read_text()
        translation = Translation(reference, case['name'])
        if translation.pla() != pla or translation.plc(f"{case['name']}.JED") != placement:
            failures.append(f'{label}: the .pla or the .plc is not what tools/mach5_placement.py writes')
            continue
        if translation.differences:
            failures.append(f'{label}: not filled by the rules of the fitter: {"; ".join(translation.differences)}')
            continue
        result, written = fit(Path(directory) / str(index), case['name'], pla, placement, case['options'])
        if written is None:
            failures.append(f'{label}: native fitting failed: {result.stderr.decode(errors="replace").strip()}')
        elif records(written) != records(reference):
            ours, theirs = records(written).split(b'\r\n'), records(reference).split(b'\r\n')
            line = next((n for n, (a, b) in enumerate(zip(ours, theirs)) if a != b), min(len(ours), len(theirs)))
            failures.append(f'{label}: differs from DesignDirect at line {line + 1} after NOTE DEVICE: '
                            f'{ours[line:line + 1]} for {theirs[line:line + 1]}; '
                            f'{compare(parse(reference), parse(written))}')
        else:
            count = sum(1 for line in placement.splitlines() if line and not line.startswith(';'))
            print(f'{label}: {count} records, {len(records(reference))} bytes match DesignDirect')

    stem = corpus / 'MACH128100' / 'pwr5'
    reference = stem.with_suffix('.JED').read_bytes()
    pla, placement = stem.with_suffix('.pla').read_text(), stem.with_suffix('.plc').read_text()
    work = Path(directory) / 'refused'
    work.mkdir()
    for index, (record, replacement, message) in enumerate(REFUSED):
        if placement.count(record + '\n') != 1:
            raise AssertionError(f'pwr5.plc has no single record {record}')
        changed = placement.replace(record + '\n', replacement + '\n' if replacement else '')
        result, written = fit(work / str(index), 'pwr5', pla, changed)
        error = result.stderr.decode(errors='replace')
        if written is not None or not result.returncode or message not in error:
            failures.append(f'{record} -> {replacement or "(removed)"}: expected a refusal with "{message}", '
                            f'got {error.strip() or "a JEDEC file"}')
    for index, (record, replacement, same) in enumerate(ACCEPTED):
        if placement.count(record + '\n') != 1:
            raise AssertionError(f'pwr5.plc has no single record {record}')
        changed = placement.replace(record + '\n', replacement + '\n' if replacement else '')
        result, written = fit(work / f'accepted{index}', 'pwr5', pla, changed)
        if written is None or (records(written) == records(reference)) != same:
            failures.append(f'{record} -> {replacement or "(removed)"}: expected '
                            f'{"the same" if same else "another"} file, got '
                            f'{result.stderr.decode(errors="replace").strip() or "a JEDEC file"}')
    result, written = fit(work / 'unplaced', 'pwr5', pla, None)
    if written is not None or b'automatic fitting of MACH 5 devices is not implemented yet' not in result.stderr:
        failures.append(f'no placement: {result.stderr.decode(errors="replace").strip() or "a JEDEC file"}')
    # The library name of the device selects the M5 part; a name ending in A or LV selects M5A or
    # M5LV. The part number of the file then has no speed. A Pin record can carry the kind of its
    # macrocell, as in the placements of the other families.
    named = pla.replace('#AMD DEVICE  M5-128/68-10YC', '#AMD DEVICE  MACH128100')
    result, written = fit(work / 'named', 'pwr5', named, placement.replace('Pin 96 y0\n', 'Pin 96 y0 Comb ; S1=1\n'))
    if named == pla or written is None or \
            records(written) != records(reference).replace(b'AMD M5-128/68-10YC *', b'AMD M5-128/68-YC *'):
        failures.append(f'device by library name: {result.stderr.decode(errors="replace").strip() or "another file"}')
    print(f'{len(REFUSED)} wrong placements refused, {len(ACCEPTED)} other placements fitted')
if failures:
    print('\n'.join(failures), file=sys.stderr)
    sys.exit(1)
