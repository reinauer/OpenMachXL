#!/usr/bin/env python3
"""Fit the MACH 5 fixtures from placements that leave choices to the fitter.

A MACH 5 placement can leave out four groups of records: Cluster and Term,
Control, PinClock and Clock, and the routes Input, Feed, Drive and Listen.
The fitter then chooses the clusters and rows of the product terms, the
control terms, the clock lines and the routes itself. A fifth group is the
places, Pin and Node: a placement without them leaves out the other four
and the Power records too, and the fitter chooses everything. For every case of
tests/mach5-reference/manifest.json and every choice of groups the script
writes the placement of the JEDEC file without these groups, as
`tools/mach5_placement.py --leave-out` does, and runs `machfitr NAME.pla
OPTION... +p NAME.plc --save-placement FILE`. The file that the fitter
writes need not be the JEDEC file of the case. The script requires

- that the file holds the logic of the PLA, which tests/mach5_logic.py
  compares,
- that its unused resources are filled by the fitter's rules and that the
  placement which tools/mach5_placement.py reads from it fits to the same
  file again,
- that the saved placement is the given one followed by records of the
  groups that were left out, each group under its comment line, and fits to
  the same file again,
- and, where all four groups are left out, that the placement has only Pin,
  Node, Power and Slew records and that a second run writes the same file;
  where the places are left out as well, that it has only Slew records.

The script counts the files that equal the JEDEC file of the case all the
same, with the routes given and the three other groups left out.

A block that cannot hold its logic must be refused with the block and the
resource that ran out: clusters within reach of a macrocell, output enables,
set/reset terms, clock lines.
"""
from itertools import combinations
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'tests'))
from mach5_logic import compare, parse
from mach5_placement import GROUPS, Device, Translation

fitter = Path(sys.argv[1]).resolve()
corpus = ROOT / 'tests/mach5-reference'


def records(data):
    """The part of a JEDEC file that does not name the tool and the date."""
    return data[data.index(b'NOTE DEVICE'):data.index(b'\x03')]


# The comment line above each group of records that the fitter adds to a saved placement.
TITLES = {'clusters': '; Clusters chosen by the fitter', 'controls': '; Control terms chosen by the fitter',
          'clocks': '; Clock lines chosen by the fitter', 'routes': '; Routes chosen by the fitter: signals ',
          'places': '; Places chosen by the fitter: '}
# The four groups that a placement with places can leave out one by one.
OTHERS = tuple(group for group in GROUPS if group != 'places')


def added(text):
    """The record kinds under each comment line of the fitter's part of a saved placement, by group."""
    groups, group = {}, None
    for line in text.splitlines():
        if line.startswith(';'):
            group = next((name for name, title in TITLES.items() if line.startswith(title)), line)
            groups[group] = set()
        else:
            groups.setdefault(group, set()).add(line.split(' ')[0])
    return groups


def fit(directory, name, pla, placement, options=()):
    directory.mkdir(parents=True)
    (directory / f'{name}.pla').write_text(pla)
    (directory / f'{name}.plc').write_text(placement)
    result = subprocess.run([str(fitter), f'{name}.pla', *options, '+p', f'{name}.plc'], cwd=directory,
                            capture_output=True, timeout=300)
    written = directory / f'{name}.jed'
    message = result.stderr.decode(errors='replace').strip()
    return (written.read_bytes() if result.returncode == 0 and written.exists() else None), message


def pla_text(part, pins, functions):
    """A PLA from functions as (label, terms), a term a dict of signal -> '0' or '1'."""
    inputs = []
    for _, terms in functions:
        for term in terms:
            inputs += [signal for signal in term if signal not in inputs]
    rows = [''.join(term.get(signal, '-') for signal in inputs) + ' ' +
            ''.join('1' if n == output else '0' for n in range(len(functions)))
            for output, (_, terms) in enumerate(functions) for term in terms]
    return '\n'.join(['#AMD TITLE  block', f'#AMD DEVICE  {part}',
                      f'#AMD PIN  {len(pins)} ' + ' '.join(f'{name}:0' for name, _ in pins),
                      f'.i {len(inputs)}', f'.o {len(functions)}', '.type f', '.ilb  ' + ' '.join(inputs),
                      '.ob   ' + ' '.join(label for label, _ in functions), f'.p {len(rows)}', *rows, '.e', ''])


def blocks():
    """Designs in block 0A of one part: (what, PLA, placement, the refusal or None)."""
    part = 'M5-128/68-10YC'
    device = Device(part)
    pads = [pad for pad in range(16) if device.pad_pins[pad]]
    inputs = [(f'i{n}', pad) for n, pad in enumerate(pads[:5])]
    outputs = [(f'y{n}', pad) for n, pad in enumerate(pads[5:9])]
    pins = [(name, device.pad_pins[pad]) for name, pad in inputs + outputs] + [('clk', device.clock_pins[0])]

    def placement(read):
        return ''.join(f'Pin {pin} {name}\n' for name, pin in pins) + \
            ''.join(f'Input 0A {16 + pad} {name} Local\n' for name, pad in inputs if name in read)

    def case(what, functions, refusal=None):
        read = {signal for _, terms in functions for term in terms for signal in term}
        return what, pla_text(part, pins, functions), placement(read), refusal

    one, two, both = [{'i0': '1'}], [{'i1': '1'}], [{'i0': '1', 'i1': '1'}]
    minterms = [{f'i{n}': str(value >> n & 1) for n in range(5)} for value in range(32)]
    registers = [function for n in range(4) for function in ((f'y{n}.REG', one), (f'y{n}.C', [{'clk': '1'}]))]
    yield case('16 product terms in four clusters', [('y0', minterms[:16])])
    yield case('17 product terms', [('y0', minterms[:17])],
               'block 0A has too few clusters within reach of its macrocells: y0 alone has 17 product terms')
    yield case('two output enables', [('y0', one), ('y1', one), ('y2', one), ('y0.OE', one), ('y1.OE', two),
                                      ('y2.OE', one)])
    yield case('three output enables', [('y0', one), ('y1', one), ('y2', one), ('y0.OE', one), ('y1.OE', two),
                                        ('y2.OE', both)],
               'block 0A has too few output enables: y2.OE is the third different one')
    yield case('three set/reset terms', registers + [('y0.RE', one), ('y1.PR', two), ('y2.RE-', both),
                                                    ('y3.RE', one)])
    yield case('three set/reset terms and a register without',
               registers + [('y0.RE', one), ('y1.PR', two), ('y2.RE', both)],
               'block 0A has too few set/reset terms')
    clocked = [function for n in range(3) for function in ((f'y{n}.REG', one),)]
    yield case('two product-term clocks and a clock pin',
               clocked + [('y0.C', two), ('y1.C-', both), ('y2.C', [{'clk': '0'}]), ('y2.CE', one)])
    yield case('three product-term clocks', clocked + [('y0.C', one), ('y1.C', two), ('y2.C', both)],
               'block 0A has too few clock lines: its registers have 3 different clocks')
    # The die has two segments: a latch rests on a clock line whose enable is constant 0, and takes
    # line 2 and with it CK3 when no register below it has that line.
    enabled = [('y1.REG', one), ('y1.C', [{'clk': '1'}]), ('y1.CE', both)]
    yield case('a latch below a register with a clock enable', [('y0.G', one), ('y0.C', two)] + enabled)
    yield case('a latch above a register with a clock enable', enabled + [('y2.G', one), ('y2.C', two)])


failures = []
manifest = json.loads((corpus / 'manifest.json').read_text())
identical = fits = places = free = 0
choices = [tuple(GROUPS)] + [choice for size in (4, 3, 2, 1) for choice in combinations(OTHERS, size)]
with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    for case in manifest['cases']:
        stem = corpus / case['device'] / case['name']
        label = f"{case['device']}/{case['name']}"
        name = case['name']
        reference = stem.with_suffix('.JED').read_bytes()
        pla = stem.with_suffix('.pla').read_text()
        translation = Translation(reference, name)
        for choice in choices:
            where = f'{label} without {" and ".join(choice)}'
            placement = translation.plc(f'{name}.JED', choice)
            saved = work / label / '-'.join(choice) / 'saved.plc'
            written, message = fit(saved.parent / 'left', name, pla, placement,
                                   [*case['options'], '--save-placement', str(saved)])
            if written is None:
                failures.append(f'{where}: not fitted: {message}')
                continue
            fits += 1
            own = Translation(written, name)
            differences = compare(parse(pla), parse(own.pla())) + own.differences
            if differences:
                failures.append(f'{where}: {"; ".join(differences)}')
                continue
            again, message = fit(saved.parent / 'own', name, own.pla(), own.plc(f'{name}.jed'), case['options'])
            if again is None or records(again) != records(written):
                failures.append(f'{where}: the fitter does not fit its own result again: {message}')
            complete = saved.read_text()
            groups = added(complete[len(placement):])
            if not complete.startswith(placement) or not set(groups) <= set(choice) or \
                    any(not kinds or not kinds <= set(GROUPS[group]) for group, kinds in groups.items()):
                failures.append(f'{where}: the saved placement is not the given one with the left-out groups')
                continue
            again, message = fit(saved.parent / 'saved', name, pla, complete, case['options'])
            if again is None or records(again) != records(written):
                failures.append(f'{where}: the saved placement does not fit to the same file: {message}')
            if len(choice) >= len(OTHERS):
                # Nothing but the places of the signals, and the power and slew settings; without
                # the places nothing but the slew settings.
                kinds = {line.split(' ')[0] for line in placement.splitlines() if not line.startswith(';')}
                again, message = fit(saved.parent / 'again', name, pla, placement, case['options'])
                if not kinds <= ({'Slew'} if 'places' in choice else {'Pin', 'Node', 'Power', 'Slew'}):
                    failures.append(f'{where}: the placement has {", ".join(sorted(kinds))} records')
                elif again is None or records(again) != records(written):
                    failures.append(f'{where}: a second run writes another file: {message}')
                elif 'places' in choice:
                    free += 1
                else:
                    places += 1
            identical += choice == tuple(group for group in OTHERS if group != 'routes') and \
                records(written) == records(reference)
    refused = 0
    for index, (what, pla, placement, refusal) in enumerate(blocks()):
        written, message = fit(work / f'block{index}', 'block', pla, placement)
        if refusal:
            refused += 1
            if written is not None or refusal not in message:
                failures.append(f'{what}: expected "{refusal}", got {message or "a JEDEC file"}')
        elif written is None:
            failures.append(f'{what}: not fitted: {message}')
        else:
            own = Translation(written, 'block')
            differences = compare(parse(pla), parse(own.pla())) + own.differences
            if differences:
                failures.append(f'{what}: {"; ".join(differences)}')

for failure in failures:
    print(failure, file=sys.stderr)
if failures:
    sys.exit(1)
print(f"{len(manifest['cases'])} fixtures fitted with every choice of clusters, control terms, clock lines and "
      f"routes left to the fitter in {fits} fits; {places} from the places of their signals alone and {free} "
      f"without them; with the routes "
      f"given and the others left out, {identical} equal the JEDEC file of the case; "
      f"{refused} blocks without room refused")
