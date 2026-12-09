#!/usr/bin/env python3
"""Fit the MACH 5 fixtures from their logic and a placement without routes.

Each case of tests/mach5-reference/manifest.json names a reference JEDEC
file. tools/mach5_placement.py writes its logic and, with the routes left
out, a placement that has no Input, Feed, Drive and Listen record. The
native fitter runs as `machfitr NAME.pla OPTION... +p NAME.plc` and has to
route the design itself. It chooses its own routes, so its file differs from
the reference file in the routing fuses and in the fuses of the unused
resources, which are filled around the routes. The test requires

- that every fixture fits,
- that tests/mach5_logic.py finds the logic of the new JEDEC file equal to
  the fixture's .pla,
- that tools/mach5_placement.py reads the new file back without a warning
  and writes the fixture's .pla from it, text for text,
- that a second run writes the same file,
- and that the placement written with `--save-placement FILE` is the given
  one followed by the chosen routes, and fits to the same file again.

A placement that states some routes states all of them: the fitter does not
complete it and refuses it as before. A design whose block reads more
signals than it has array inputs is refused with the name of the block; with
one signal less it fits, with every array input of the block in use.
"""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'tests'))
from mach5_logic import compare, load, parse
from mach5_placement import ROUTES, Device, Translation

fitter = Path(sys.argv[1]).resolve()
corpus = ROOT / 'tests/mach5-reference'
manifest = json.loads((corpus / 'manifest.json').read_text())


def records(data):
    """The part of a file that does not name the tool and the date: from the NOTE DEVICE line to ETX."""
    return data[data.index(b'NOTE DEVICE'):data.index(b'\x03')]


def fit(work, name, pla, placement, options=()):
    """Runs the fitter in a new directory; returns its result and the JEDEC file or None."""
    work.mkdir()
    (work / f'{name}.pla').write_text(pla)
    (work / f'{name}.plc').write_text(placement)
    result = subprocess.run([str(fitter), f'{name}.pla', *options, '+p', f'{name}.plc'],
                            cwd=work, capture_output=True, timeout=300)
    output = work / f'{name}.jed'
    return result, output.read_bytes() if not result.returncode and output.exists() else None


def message(result):
    return result.stderr.decode(errors='replace').strip()


def routes(placement):
    """The records of the routes in a placement."""
    return [line for line in placement.splitlines() if line.split(' ')[0] in ROUTES]


def wide_and(inputs):
    """One block of M5-128/68-10YC whose output is the AND of `inputs` input pins: the PLA and the placement."""
    device = Device('M5-128/68-10YC')
    pins = [pin for pin in device.pad_pins if pin]
    names = [f'i{n}' for n in range(inputs)]
    block, pad = device.pads[pins[0]]
    pla = [f'#AMD TITLE  wide', f'#AMD DEVICE  {device.part}',
           f'#AMD PIN  {inputs + 1} y:0 ' + ' '.join(f'{name}:0' for name in names),
           f'.i {inputs}', '.o 1', '.type f', '.ilb ' + ' '.join(names), '.ob y', '.p 1', '1' * inputs + ' 1', '.e', '']
    block_name = f'{block // 4}{"ABCD"[block % 4]}'
    placement = [f'Pin {pins[0]} y'] + [f'Pin {pin} {name}' for pin, name in zip(pins[1:], names)]
    placement += [f'Cluster {block_name} {pad} y', f'Term {block_name} {pad}.1 y 0', '']
    return '\n'.join(pla), '\n'.join(placement), block_name


failures = []
with tempfile.TemporaryDirectory() as directory:
    directory = Path(directory)
    signals = iterations = 0
    for index, case in enumerate(manifest['cases']):
        label = f"{case['part']} {case['name']}"
        name = case['name']
        stem = corpus / case['device'] / name
        fixture = stem.with_suffix('.pla').read_text()
        translation = Translation(stem.with_suffix('.JED').read_bytes(), name)
        complete, unrouted = translation.plc(f'{name}.JED'), translation.plc(f'{name}.JED', routes=False)
        if routes(unrouted) or not routes(complete) or \
                [line for line in complete.splitlines() if line not in routes(complete)] != unrouted.splitlines():
            failures.append(f'{label}: the placement without routes is not the placement less its routes')
            continue
        work = directory / str(index)
        saved = work / 'saved.plc'
        result, written = fit(work, name, fixture, unrouted, [*case['options'], '--save-placement', str(saved)])
        if written is None:
            failures.append(f'{label}: not fitted without routes: {message(result)}')
            continue
        differences = compare(parse(fixture), load(work / f'{name}.jed'))
        if differences:
            failures.append(f'{label}: the routed fit has other logic: {"; ".join(differences[:3])}')
            continue
        back = Translation(written, name)
        if back.differences or back.pla() != fixture:
            failures.append(f'{label}: tools/mach5_placement.py does not read the fixture\'s .pla from the routed '
                            f'file: {"; ".join(back.differences[:3]) or "the text differs"}')
            continue
        again = fit(directory / f'{index}again', name, fixture, unrouted, case['options'])[1]
        if again is None or records(again) != records(written):
            failures.append(f'{label}: a second run writes another file')
            continue
        used = saved.read_text()
        chosen = used[len(unrouted):]
        if not used.startswith(unrouted) or not chosen.startswith('; Routes chosen by the fitter: signals ') or \
                sorted(routes(chosen)) != sorted(routes(back.plc(f'{name}.jed'))):
            failures.append(f'{label}: the saved placement is not the given one with the routes of the file')
            continue
        refitted = fit(directory / f'{index}saved', name, fixture, used, case['options'])[1]
        if refitted is None or records(refitted) != records(written):
            failures.append(f'{label}: the saved placement does not fit to the same file')
            continue
        numbers = dict(zip(*[iter(chosen.splitlines()[0].split(': ')[1].replace(',', '').split(' ')[:4])] * 2))
        signals += int(numbers['signals'])
        iterations = max(iterations, int(numbers['iterations']))
        print(f'{label}: signals {numbers["signals"]}, iterations {numbers["iterations"]}, '
              f'{len(routes(used))} route records for {len(routes(complete))}, logic equal')
    print(f'{len(manifest["cases"])} fixtures, signals {signals}, iterations at most {iterations}')

    # Some routes are no routing: without its Input records, or with them alone, a placement is
    # refused as it was before the fitter routed.
    stem = corpus / 'MACH128100' / 'pwr5'
    pla, placement = stem.with_suffix('.pla').read_text(), stem.with_suffix('.plc').read_text()
    lines = placement.splitlines()
    partial = (
        ('Input', 'y1 reads a, which no array input of block 0B carries'),
        ('Feed', 'line 114 of segment 0 does not carry a'),
        ('Drive', 'segment-interconnect line 32 does not carry c'),
        ('Listen', 'line 99 of segment 1 does not carry a'),
    )
    for index, (kind, expected) in enumerate(partial):
        changed = '\n'.join(line for line in lines if not line.startswith(kind + ' ')) + '\n'
        result, written = fit(directory / f'partial{index}', 'pwr5', pla, changed)
        if written is not None or expected not in message(result):
            failures.append(f'pwr5 without its {kind} records: expected a refusal with "{expected}", got '
                            f'{message(result) or "a JEDEC file"}')
    # A route that the fitter cannot make is refused with what is in the way.
    pla, placement, block = wide_and(33)
    result, written = fit(directory / 'wide33', 'wide', pla, placement)
    expected = f'block {block} reads 33 signals, and a block has 32 array inputs'
    if written is not None or expected not in message(result):
        failures.append(f'33 inputs in one block: expected a refusal with "{expected}", got '
                        f'{message(result) or "a JEDEC file"}')
    pla, placement, block = wide_and(32)
    result, written = fit(directory / 'wide32', 'wide', pla, placement)
    if written is None:
        failures.append(f'32 inputs in one block: {message(result)}')
    else:
        work = directory / 'wide32'
        differences = compare(parse(pla), load(work / 'wide.jed'))
        inputs = [line for line in routes(Translation(written, 'wide').plc('wide.jed')) if line.startswith('Input ')]
        if differences or len(inputs) != 32:
            failures.append(f'32 inputs in one block: {len(inputs)} array inputs in use; '
                            f'{"; ".join(differences[:3]) or "logic equal"}')
    print(f'{len(partial)} placements with some routes refused, 2 full blocks checked')
if failures:
    print('\n'.join(failures), file=sys.stderr)
    sys.exit(1)
