#!/usr/bin/env python3
"""Fit the MACH 5 fixtures from their logic alone.

Each case of tests/mach5-reference/manifest.json names a reference JEDEC
file, and tools/mach5_placement.py writes its logic as a fitter PLA. The
native fitter runs as `machfitr NAME.pla OPTION...` without a placement and
has to choose every pin, macrocell, cluster, control term, clock line and
route. It runs a second time as `machfitr NAME.pla OPTION... +p NAME.plc`
with a placement that holds the Pin records of the reference file and
nothing else: the pins of a board, with the buried nodes left open. For
both runs the test requires

- that the fixture fits,
- that tests/mach5_logic.py finds the logic of the new JEDEC file equal to
  the fixture's .pla,
- that tools/mach5_placement.py reads the new file back without a warning,
- that a second run writes the same file,
- that the placement written with `--save-placement FILE` is the given one
  followed by the chosen records, and fits to the same file again,

and for the run with fixed pins that every signal is on the pin that the
placement names.

Further designs: a pin number in the PLA is a fixed pin; a buried function
with a Node record keeps its macrocell while the other nodes and the pins
are placed, in a small design and in a fixture with half of its nodes
fixed; Power and Slew records in a placement that leaves places open are
written to the file, and the Power record of a block without logic is
refused; a T register fits and is found equal to its PLA by the logic
check, which a changed T function is not; a placement that leaves a place
open and states a cluster is refused; a register with a clock enable whose
clock is a product term is refused with the reason, with and without a
placement; and designs that cannot fit are refused with what did not fit.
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
from mach5_placement import Device, Translation

fitter = Path(sys.argv[1]).resolve()
corpus = ROOT / 'tests/mach5-reference'
manifest = json.loads((corpus / 'manifest.json').read_text())
PART = 'M5-128/68-10YC'


def records(data):
    """The part of a file that does not name the tool and the date: from the NOTE DEVICE line to ETX."""
    return data[data.index(b'NOTE DEVICE'):data.index(b'\x03')]


def fit(work, name, pla, placement, options=()):
    """Runs the fitter in a new directory; returns its result and the JEDEC file or None."""
    work.mkdir()
    (work / f'{name}.pla').write_text(pla)
    if placement is not None:
        (work / f'{name}.plc').write_text(placement)
    result = subprocess.run([str(fitter), f'{name}.pla', *options, *(['+p', f'{name}.plc'] if placement else [])],
                            cwd=work, capture_output=True, timeout=300)
    output = work / f'{name}.jed'
    return result, output.read_bytes() if not result.returncode and output.exists() else None


def message(result):
    return result.stderr.decode(errors='replace').strip()


def places(placement):
    """The Pin and Node records of a placement, without what follows the signal."""
    return [' '.join(line.split(';')[0].split()[:3]) for line in placement.splitlines()
            if line.split(' ')[0] in ('Pin', 'Node')]


def pla_text(part, pins, nodes, inputs, outputs, rows):
    """A fitter PLA; `pins` are names or (name, number) pairs."""
    pins = [pin if isinstance(pin, tuple) else (pin, 0) for pin in pins]
    lines = ['#AMD TITLE  made', f'#AMD DEVICE  {part}',
             f'#AMD PIN  {len(pins)} ' + ' '.join(f'{name}:{number}' for name, number in pins)]
    if nodes:
        lines.append(f'#AMD NODE  {len(nodes)} ' + ' '.join(f'{name}:0' for name in nodes))
    lines += [f'.i {len(inputs)}', f'.o {len(outputs)}', '.type f', '.ilb ' + ' '.join(inputs),
              '.ob ' + ' '.join(outputs), f'.p {len(rows)}']
    for literals, output in rows:
        lines.append(''.join(literals.get(name, '-') for name in inputs) + ' ' +
                     ''.join('1' if name == output else '0' for name in outputs))
    return '\n'.join(lines + ['.e', ''])


failures = []
with tempfile.TemporaryDirectory() as directory:
    directory = Path(directory)
    fitted = {'free': 0, 'pins': 0}
    for index, case in enumerate(manifest['cases']):
        name = case['name']
        stem = corpus / case['device'] / name
        fixture = stem.with_suffix('.pla').read_text()
        reference = Translation(stem.with_suffix('.JED').read_bytes(), name).plc(f'{name}.JED')
        pins = '\n'.join(line for line in reference.splitlines() if line.split(' ')[0] == 'Pin') + '\n'
        for mode, given in (('free', None), ('pins', pins)):
            label = f"{case['part']} {name}, {'no placement' if given is None else 'pins fixed'}"
            work = directory / f'{index}{mode}'
            saved = work / 'saved.plc'
            result, written = fit(work, name, fixture, given, [*case['options'], '--save-placement', str(saved)])
            if written is None:
                failures.append(f'{label}: not fitted: {message(result)}')
                continue
            differences = compare(parse(fixture), load(work / f'{name}.jed'))
            if differences:
                failures.append(f'{label}: the fit has other logic: {"; ".join(differences[:3])}')
                continue
            back = Translation(written, name)
            if back.differences:
                failures.append(f'{label}: tools/mach5_placement.py reads the file with warnings: '
                                f'{"; ".join(back.differences[:3])}')
                continue
            again = fit(directory / f'{index}{mode}again', name, fixture, given, case['options'])[1]
            if again is None or records(again) != records(written):
                failures.append(f'{label}: a second run writes another file')
                continue
            used = saved.read_text()
            chosen = used[len(given or ''):]
            read_back = places(back.plc(f'{name}.jed'))
            if not used.startswith(given or '') or sorted(places(used)) != sorted(read_back) or \
                    (places(chosen) and not chosen.startswith('; Places chosen by the fitter: ')):
                failures.append(f'{label}: the saved placement is not the given one with the places of the file')
                continue
            if given is None and not places(chosen):
                failures.append(f'{label}: the saved placement names no chosen place')
                continue
            if given is not None and not set(places(given)) <= set(read_back):
                failures.append(f'{label}: a signal is not on the pin that the placement names')
                continue
            refitted = fit(directory / f'{index}{mode}saved', name, fixture, used, case['options'])[1]
            if refitted is None or records(refitted) != records(written):
                failures.append(f'{label}: the saved placement does not fit to the same file')
                continue
            fitted[mode] += 1
    print(f'{len(manifest["cases"])} fixtures: {fitted["free"]} fitted without a placement, '
          f'{fitted["pins"]} with their pins fixed, logic equal')

    # A pin number in the PLA is a fixed pin, as a Pin record is.
    device = Device(PART)
    pins = [pin for pin in device.pad_pins if pin]
    pla = pla_text(PART, ['a', 'b', ('y', int(pins[20])), ('z', int(pins[40]))], ['n'], ['a', 'b', 'n'],
                   ['y', 'z', 'n'], [({'a': '1', 'n': '1'}, 'y'), ({'b': '0'}, 'z'), ({'a': '1', 'b': '1'}, 'n')])
    result, written = fit(directory / 'numbers', 'made', pla, None)
    if written is None or compare(parse(pla), load(directory / 'numbers/made.jed')):
        failures.append(f'pin numbers in the PLA: {message(result) or "other logic"}')
    elif not {f'Pin {pins[20]} y', f'Pin {pins[40]} z'} <= set(places(Translation(written, 'made').plc('made.jed'))):
        failures.append('pin numbers in the PLA: y and z are not on their pins')

    # Fixed nodes. A buried function with a Node record keeps its macrocell; the other node and
    # the pins are placed around it.
    buried = pla_text(PART, ['a', 'b', 'y', 'z'], ['n', 'm'], ['a', 'b', 'n', 'm'], ['y', 'z', 'n', 'm'],
                      [({'a': '1', 'n': '1'}, 'y'), ({'m': '0', 'n': '1'}, 'z'), ({'a': '1', 'b': '1'}, 'n'),
                       ({'a': '0', 'b': '1'}, 'm')])
    given = 'Node 39 n\n'
    result, written = fit(directory / 'node', 'made', buried, given, ['--save-placement', 'saved.plc'])
    if written is None or compare(parse(buried), load(directory / 'node/made.jed')):
        failures.append(f'a fixed node: {message(result) or "other logic"}')
    else:
        read_back = places(Translation(written, 'made').plc('made.jed'))
        used = (directory / 'node/saved.plc').read_text()
        if 'Node 39 n' not in read_back or sorted(places(used)) != sorted(read_back) or \
                not used.startswith(given + '; Places chosen by the fitter: ') or \
                sum(place.startswith('Node ') for place in read_back) != 2:
            failures.append(f'a fixed node: n is not in its macrocell, or the saved placement differs: {read_back}')
    # Every second buried node of a fixture stays where its Node record puts it; the fitter places
    # the other nodes and every pin, and the logic is that of the fixture.
    stem = corpus / 'MACH192208' / 'rd01'
    fixture = stem.with_suffix('.pla').read_text()
    nodes = [line for line in stem.with_suffix('.plc').read_text().splitlines() if line.startswith('Node ')]
    given = '\n'.join(nodes[::2]) + '\n'
    result, written = fit(directory / 'nodes', 'rd01', fixture, given, ['--save-placement', 'saved.plc'])
    if written is None or compare(parse(fixture), load(directory / 'nodes/rd01.jed')):
        failures.append(f'rd01 with {len(nodes[::2])} nodes fixed: {message(result) or "other logic"}')
    else:
        read_back = places(Translation(written, 'rd01').plc('rd01.jed'))
        used = (directory / 'nodes/saved.plc').read_text()
        again = fit(directory / 'nodes2', 'rd01', fixture, used)[1]
        if len(nodes) < 4 or not set(places(given)) <= set(read_back) or \
                sorted(places(used)) != sorted(read_back) or not used.startswith(given):
            failures.append(f'rd01 with {len(nodes[::2])} nodes fixed: a node is not in the macrocell of its record')
        elif again is None or records(again) != records(written):
            failures.append('rd01 with nodes fixed: the saved placement does not fit to the same file')

    # Power and slew rate in a placement that leaves places open. The outputs of a fixture keep
    # their pins, so the blocks of its Power records have logic; the inputs are placed. The file
    # holds the power of every block and the slew rates as the records state them.
    stem = corpus / 'MACH128100' / 'pwr5'
    fixture, complete = stem.with_suffix('.pla').read_text(), stem.with_suffix('.plc').read_text().splitlines()
    outputs = [line for line in complete if line.startswith('Pin ') and line.split()[2][0] in 'yq']
    settings = [line for line in complete if line.startswith('Power ')] + ['Slew y1 Slow', 'Slew q0 Slow']
    given = '\n'.join(outputs + settings) + '\n'
    result, written = fit(directory / 'power', 'pwr5', fixture, given, ['--save-placement', 'saved.plc'])
    if written is None or compare(parse(fixture), load(directory / 'power/pwr5.jed')):
        failures.append(f'pwr5 with power and slew rate and its inputs open: {message(result) or "other logic"}')
    else:
        read_back = [line for line in Translation(written, 'pwr5').plc('pwr5.jed').splitlines()
                     if line.split(' ')[0] in ('Power', 'Slew')]
        used = (directory / 'power/saved.plc').read_text()
        if len(outputs) != 5 or len(settings) != 6 or sorted(read_back) != sorted(settings) or \
                not used.startswith(given + '; Places chosen by the fitter: '):
            failures.append(f'pwr5 with its inputs open: the file has {read_back}, the placement {settings}')
    # The power record of a block that gets no logic is refused, with or without places.
    result, written = fit(directory / 'power2', 'pwr5', fixture, '\n'.join(outputs) + '\nPower 1D Low\n')
    if written is not None or 'block 1D' not in message(result):
        failures.append(f'pwr5 with the power of an empty block: {message(result) or "a JEDEC file"}')

    # T registers: a counter of three bits that counts when `en` is 1, and a register that
    # toggles when the complement of its function is 0. The registers become D registers with
    # an XOR term; the logic check reads the PLA the same way.
    outputs = ['q0.T', 'q0.C', 'q1.T', 'q1.C', 'q2.T', 'q2.C', 'q2.RE', 't.T-', 't.C']
    rows = [({'en': '1'}, 'q0.T'), ({'en': '1', 'q0': '1'}, 'q1.T'), ({'en': '1', 'q0': '1', 'q1': '1'}, 'q2.T'),
            ({'clr': '1'}, 'q2.RE'), ({'en': '1', 'clr': '0'}, 't.T-'), ({'q2': '0'}, 't.T-')]
    rows += [({'clk': '1'}, f'{name}.C') for name in ('q0', 'q1', 'q2', 't')]
    toggles = pla_text(PART, ['clk', 'en', 'clr', 'q0', 'q1', 'q2', 't'], [], ['clk', 'en', 'clr', 'q0', 'q1', 'q2'],
                       outputs, rows)
    result, written = fit(directory / 'toggle', 'made', toggles, None)
    if written is None:
        failures.append(f'T registers: not fitted: {message(result)}')
    else:
        differences = compare(parse(toggles), load(directory / 'toggle/made.jed'))
        wrong = toggles.replace('-1-1-- 001000000', '-1---- 001000000')
        if differences:
            failures.append(f'T registers: the fit has other logic: {"; ".join(differences[:3])}')
        elif wrong == toggles or not compare(parse(wrong), load(directory / 'toggle/made.jed')):
            failures.append('T registers: the logic check does not see another T function')
    both = pla_text(PART, ['clk', 'a', 'q'], [], ['clk', 'a'], ['q.XORR_T', 'q.XORL_T', 'q.C'],
                    [({'a': '1'}, 'q.XORR_T'), ({'a': '0'}, 'q.XORL_T'), ({'clk': '1'}, 'q.C')])
    result, written = fit(directory / 'xort', 'made', both, None)
    if written is not None or 'a T flip-flop with an XOR term does not fit a MACH 5 macrocell' not in message(result):
        failures.append(f'a T register with an XOR term: {message(result) or "a JEDEC file"}')

    # Refusals. A function of 33 signals fits no block; 32 do.
    for inputs in (33, 32):
        names = [f'i{n}' for n in range(inputs)]
        wide = pla_text(PART, ['y'] + names, [], names, ['y'], [({name: '1' for name in names}, 'y')])
        result, written = fit(directory / f'wide{inputs}', 'made', wide, None)
        wanted = 'the design cannot be placed on M5-128/68-10YC: y reads 33 signals, and a block has 32 array inputs'
        if (written is None) != (inputs == 33) or (inputs == 33 and wanted not in message(result)):
            failures.append(f'an AND of {inputs} inputs: {message(result) or "a JEDEC file"}')
    # More pin signals than the package has I/O pins.
    names = [f'i{n}' for n in range(len(pins))]
    crowd = pla_text(PART, ['y'] + names, [], names[:8], ['y'], [({name: '1' for name in names[:8]}, 'y')])
    result, written = fit(directory / 'crowd', 'made', crowd, None)
    if written is not None or 'no pin is left for the input' not in message(result):
        failures.append(f'{len(pins) + 1} pin signals: {message(result) or "a JEDEC file"}')
    # A block has two clock lines for product terms. Three registers with clocks of their own on
    # the pins of one block do not fit it; two there and one in the next block do.
    names = [f'c{n}' for n in range(3)]
    clocks = pla_text(PART, ['d'] + names + [f'r{n}' for n in range(3)], [], ['d'] + names,
                      [f'r{n}.{kind}' for n in range(3) for kind in ('REG', 'C')],
                      [row for n in range(3) for row in (({'d': '1'}, f'r{n}.REG'),
                                                          ({f'c{n}': '1', 'd': '0'}, f'r{n}.C'))])
    first, second = [[pin for pin in pins if device.pads[pin][0] == block] for block in (0, 1)]
    result, written = fit(directory / 'clocks', 'made', clocks,
                          ''.join(f'Pin {pin} r{n}\n' for n, pin in enumerate(first[:3])))
    if written is not None or 'block 0A cannot hold the functions that the design fixes there: it runs out of ' \
                              'clock lines' not in message(result):
        failures.append(f'three product-term clocks fixed in one block: {message(result) or "a JEDEC file"}')
    result, written = fit(directory / 'clocks2', 'made', clocks,
                          ''.join(f'Pin {pin} r{n}\n' for n, pin in enumerate(first[:2] + second[:1])))
    if written is None or compare(parse(clocks), load(directory / 'clocks2/made.jed')):
        failures.append(f'two product-term clocks fixed in a block: {message(result) or "other logic"}')
    # A clock enable gates a clock pin. A register whose clock is a product term has none: the
    # refusal names the register and says why its clock is a product term, before any search.
    def enabled(clock, pins=('clk', 'a', 'd', 'en', 'q'), more=(), rows=()):
        return pla_text(PART, list(pins), [], ['clk', 'a', 'd', 'en', *more], ['q.REG', clock, 'q.CE', *more],
                        [({'d': '1'}, 'q.REG'), ({'en': '1'}, 'q.CE'), *rows])
    refusal = 'q: a register on a product-term clock has no clock enable; '
    one = 'its clock is not one signal without a complement mark'
    cases = [('a product of two signals', enabled('q.C', rows=[({'clk': '1', 'a': '1'}, 'q.C')]), None, one),
             ('the same with the pins placed', enabled('q.C', rows=[({'clk': '1', 'a': '1'}, 'q.C')]),
              ''.join(f'Pin {pin} {name}\n' for pin, name in zip(pins, ('a', 'd', 'en', 'q'))), one),
             ('a complemented clock', enabled('q.C-', rows=[({'clk': '1'}, 'q.C-')]), None, one),
             ('an output as the clock', enabled('q.C', pins=('clk', 'a', 'd', 'en', 'q', 'y'), more=['y'],
                                              rows=[({'y': '1'}, 'q.C'), ({'a': '1'}, 'y')]),
              None, 'its clock y is not an input'),
             ('a clock on an I/O pin', enabled('q.C', pins=(('clk', int(pins[0])), 'a', 'd', 'en', 'q'),
                                             rows=[({'clk': '1'}, 'q.C')]),
              None, f'its clock clk is on pin {pins[0]}, which is not a clock pin'),
             ('a clock on an I/O pin of the placement', enabled('q.C', rows=[({'clk': '0'}, 'q.C')]),
              f'Pin {pins[3]} clk\n', f'its clock clk is on pin {pins[3]}, which is not a clock pin')]
    for number, (label, pla, placement, why) in enumerate(cases):
        result, written = fit(directory / f'enable{number}', 'made', pla, placement)
        if written is not None or not message(result).endswith(refusal + why):
            failures.append(f'a clock enable, {label}: {message(result) or "a JEDEC file"}')
    # On a clock pin the same register fits. A Control record that makes its clock a product
    # term is refused in the same words.
    pla = enabled('q.C', rows=[({'clk': '0'}, 'q.C')])
    saved = directory / 'enabled.plc'
    result, written = fit(directory / 'enable', 'made', pla, None, ['--save-placement', str(saved)])
    if written is None or compare(parse(pla), load(directory / 'enable/made.jed')):
        failures.append(f'a clock enable on a clock pin: {message(result) or "other logic"}')
    else:
        result, written = fit(directory / 'enable-term', 'made', pla, saved.read_text() + 'Control 0A CK0 q.C\n')
        if written is not None or not message(result).endswith(refusal + 'the record makes its clock a product term'):
            failures.append(f'a clock enable and a Control record for the clock: {message(result) or "a JEDEC file"}')

    # A placement that leaves a place open leaves the clusters open too.
    stem = corpus / 'MACH128100' / 'pwr5'
    pla, placement = stem.with_suffix('.pla').read_text(), stem.with_suffix('.plc').read_text()
    record = next(line for line in placement.splitlines() if line.startswith('Pin '))
    result, written = fit(directory / 'partial', 'pwr5', pla, placement.replace(record + '\n', ''))
    if written is not None or 'a placement that leaves the place of a signal open states Pin, Node, Power and ' \
                              'Slew records only' not in message(result):
        failures.append(f'pwr5 without {record}: {message(result) or "a JEDEC file"}')

if failures:
    print('\n'.join(failures))
    sys.exit(1)
