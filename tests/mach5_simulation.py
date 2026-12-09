#!/usr/bin/env python3
"""Simulate MachXL sources that name a MACH 5 part.

The `sim_*.pds` sources of tests/mach5-sources have a SIMULATION section
whose CHECK statements state values worked out by hand; the comments beside
them say how. For each source the script runs `machxl --emit-jedec
--simulate --simulation-reports` and requires

- that every CHECK holds: no warning, exit status 0,
- that the history and the trace report equal the files stored beside the
  source,
- and that the JEDEC file is the one of a run without `--simulate`: the
  file of these parts carries no test vectors.

`sim_cells.pds` is there for what a MACH 5 macrocell does: both edges of a
clock pin, product-term clocks, latches, set and reset, complemented control
terms, outputs that leave their pins, a registered output that is read from
its pin, power-up values and signals that are active low.

The simulation must not depend on the places. `sim_cells.pds` states every
place; the script simulates it again with every place left open. The other
sources leave every place open; the script simulates them again with the
places that the first run saved, which must give the same reports. Each
time every signal must have the same history.

`sim_common.pds` and `sim_count.pds` use what every family has. Compiled
for a part of another family, each must give the same history for every
signal of the design.

`sim_enable.pds` gives registers clock enables: on both edges of a clock
pin, three enables in one block, an enable that is active low at its pin, a
complemented one and a product. A register with an enable takes its data at
a clock edge only if the enable was true. The script writes the same design
with every enable as a feedback term, `Q = EN * D + /EN * Q`, and requires
the same history from it on the MACH 5 part and on a MACH 4 part. QC, which
is active low, is compared there from its first load on: a MACH 5 register
holds a low pin level at power-up, which is the true value of QC. The
fitter report of the source must agree with the report that `machfitr`
writes for the PLA of the source at the saved places. For a part of another
family the `.CE` equation is refused.

`sim_xor.pds` writes equations as XORs: a parity, the bits of a counter, a
latch and an XNOR. Where that needs fewer product terms than the sum, the
compiler gives the macrocell its XOR term. The script writes the same design
with every XOR as a sum of product terms and requires that the PLA of the
source has the XOR terms and the product terms stated here and the PLA of
the sums has none, that the JEDEC file of the source holds the logic of the
PLA of the sums, which tests/mach5_logic.py compares, and that both give the
same history. The fitter reports of the source and of its PLA must agree.

`sim_input.pds` has an input register and an input latch, written as nodes
that store a pin. Compiled for a MACH 4 part, whose PLA must pair each pin
with its node, it must give the same history.

`sim_split.pds` has a sum of 20 product terms in front of an output and of
a register, and project settings beside it that turn gate splitting on: a
MACH 5 macrocell takes 16 product terms, so the compiler moves a part of
each sum into a node, for which the fitter finds a place. A MACH 4 part
takes such a sum whole: compiled for it without the settings, with a PLA
that has no node, the source must give the same history.

With its clock declared active low, `sim_count.pds` must pass its CHECK
statements as before and agree with the MACH 4 part: CLOCKF pulses the pin
low.

A CHECK that states a wrong value is reported as a warning with exit status
0, and the history names the clash. The `SIM_PLACE` setting of a project
changes nothing. Last, every other source of the directory, which has no
SIMULATION section, must pass `--simulate` with its JEDEC file unchanged:
the simulator takes the model of each fit.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
from mach5_logic import compare, load
from report_banner import without_banner

sys.path.insert(0, str(ROOT / 'tools'))
from mach5_report_sections import design_sections, sections

machxl = Path(sys.argv[1]).resolve()
machfitr = Path(sys.argv[2]).resolve()
SOURCES = ROOT / 'tests/mach5-sources'
PLACED = ['sim_cells', 'sim_enable', 'sim_xor']
# The equations of a source with clock enables, and the same with feedback terms.
FEEDBACK = {'sim_enable': [('QA = D\n', 'QA = EN0 * D + /EN0 * QA\n'), ('QA.CE = EN0\n', ''),
                           ('QB = D\n', 'QB = EN0 * D + /EN0 * QB\n'), ('QB.CE = EN0\n', ''),
                           ('QC = D * X\n', 'QC = EN1 * D * X + /EN1 * QC\n'), ('QC.CE = EN1\n', ''),
                           ('QD = /QD\n', 'QD = /EN1 * /QD + EN1 * QD\n'), ('/QD.CE = EN1\n', ''),
                           ('RT.T = D\n', 'RT.T = D * EN0 * X\n'), ('RT.CE = EN0 * X\n', '')]}
# Registers that are active low and not loaded before this column of the history: until then
# their value on a part of another family is the other one. The CHECK statements before that
# do not name them there.
POWER_UP = {'sim_enable': {'QC': 9}}



def parity(names):
    """The odd parity of the signals `names` as a sum of product terms."""
    return ' + '.join(' * '.join(('' if bit == '1' else '/') + name for name, bit in zip(names, f'{value:0{len(names)}b}'))
                      for value in range(2 ** len(names)) if f'{value:b}'.count('1') % 2)


# The equations of a source that are XORs, and the same as sums.
SUMS = {'sim_xor': [('P = A :+: B :+: C :+: D :+: EN\n', f'P = {parity(["A", "B", "C", "D", "EN"])}\n'),
                    ('Q0 = Q0 :+: EN\n', 'Q0 = Q0 * /EN + /Q0 * EN\n'),
                    ('Q1 = Q1 :+: (EN * Q0)\n', 'Q1 = Q1 * /EN + Q1 * /Q0 + /Q1 * EN * Q0\n'),
                    ('Q2 = Q2 :+: (EN * Q0 * Q1)\n', 'Q2 = Q2 * /EN + Q2 * /Q0 + Q2 * /Q1 + /Q2 * EN * Q0 * Q1\n'),
                    ('Q3 = Q3 :+: (EN * Q0 * Q1 * Q2)\n',
                     'Q3 = Q3 * /EN + Q3 * /Q0 + Q3 * /Q1 + Q3 * /Q2 + /Q3 * EN * Q0 * Q1 * Q2\n'),
                    ('E = A :+: B\n', 'E = A * /B + /A * B\n'),
                    ('L = (A * B + C) :+: D\n', 'L = A * B * /D + C * /D + /A * /C * D + /B * /C * D\n'),
                    ('X = D :*: (A * B + C)\n', 'X = A * B * D + C * D + /A * /C * /D + /B * /C * /D\n')]}
# The product terms of the data of each signal of such a source, its XOR term among them, and of
# the same signal as a sum. A signal with the same number in both stays a sum.
TERMS = {'sim_xor': {'P': (9, 16), 'Q0': (2, 2), 'Q1': (2, 3), 'Q2': (2, 4), 'Q3': (2, 5), 'E': (2, 2), 'L': (3, 4),
                     'X': (3, 4)}}
OPEN = ['sim_common', 'sim_count', 'sim_input', 'sim_split']
# The parts of other families for each of them, what the PLA for such a part must have, and the
# sources whose PLA for such a part must have no node that the compiler made.
OTHER_PARTS = {'sim_common': ['MACH435', 'MACH210'], 'sim_count': ['MACH435', 'MACH210'],
               'sim_input': ['MACH435', 'MACH445'], 'sim_split': ['MACH435']}
OTHER_PLA = {'sim_input': ['#AMD PIN 1 IN0:0/R0 ', '#AMD PIN 1 IN1:0/L1 ']}
WHOLE = ['sim_split']
ROW = re.compile(r'^[ /]([A-Za-z_]\w*) +([HLZX?]+) *$')


def settings(directory, name):
    """The options that give NAME.pds in `directory` the project settings stored beside the source."""
    stored = SOURCES / f'{name}.mxl'
    if not stored.exists():
        return []
    (directory / stored.name).write_bytes(stored.read_bytes())
    return ['--settings', stored.name]


def run(directory, name, *options, project=True):
    """machxl on NAME.pds in `directory`: the process, the history and the trace."""
    result = subprocess.run([machxl, '--emit-jedec', f'{name}.pds', '--simulate', '--simulation-reports', 'reports',
                             *(settings(directory, name) if project else []), *options],
                            cwd=directory, capture_output=True)
    reports = [directory / 'reports' / f'{name}.{kind}' for kind in ('HST', 'TRF')]
    return result, *[path.read_bytes() if path.exists() else b'' for path in reports]


def data_terms(pla):
    """The product terms of the data of each signal of a PLA, and the signals with an XOR term."""
    lines = pla.decode().splitlines()
    start = next(at for at, line in enumerate(lines) if line.startswith('.ob'))
    end = next(at for at in range(start + 1, len(lines)) if lines[at].startswith('.'))
    labels = [label.rstrip('-').partition('.') for label in ' '.join(lines[start:end]).split()[1:]]
    count = {}
    for line in lines[end:]:
        row = line.split()
        if len(row) == 2 and set(row[0]) <= set('01-') and len(row[1]) == len(labels):
            for (name, _, kind), mark in zip(labels, row[1]):
                if mark == '1' and kind.split('_')[0] in ('', 'REG', 'G', 'XORL', 'XORR'):
                    count[name] = count.get(name, 0) + 1
    return count, {name for name, _, kind in labels if kind.startswith('XORL')}


def history(report):
    """The values of every signal of a history report, page after page."""
    rows = {}
    for line in report.decode().split('\r\n'):
        row = ROW.match(line)
        if row and row[1] not in ('GND', 'VCC'):
            rows[row[1]] = rows.get(row[1], '') + row[2]
    return rows


failures = []
simulated = fixed_open = compared = vectors = feedback = sums = 0
with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    for name in PLACED + OPEN:
        source = (SOURCES / f'{name}.pds').read_text()
        directory = work / name
        directory.mkdir()
        (directory / f'{name}.pds').write_text(source)
        result, hst, trf = run(directory, name, '--save-placement', 'saved.plc')
        if result.returncode or result.stderr:
            failures.append(f'{name}: {result.stderr.decode().strip() or "no JEDEC file"}')
            continue
        for kind, report in (('HST', hst), ('TRF', trf)):
            if without_banner(report) != without_banner((SOURCES / f'{name}.{kind}').read_bytes()):
                failures.append(f'{name}: {name}.{kind} differs from the stored report')
        plain = subprocess.run([machxl, '--emit-jedec', f'{name}.pds', *settings(directory, name)], cwd=directory,
                               capture_output=True)
        if plain.returncode or plain.stdout != result.stdout:
            failures.append(f'{name}: the simulation changes the JEDEC file')
        simulated += 1
        rows = history(hst)
        signals = set(re.findall(r'^(?:PIN|NODE) +\S+ +/?(\w+)', source, re.M))
        if set(rows) != signals:
            failures.append(f'{name}: the history lists {sorted(rows)}')

        # Other places, the same history.
        other = work / f'{name}-places'
        other.mkdir()
        if name in PLACED:
            (other / f'{name}.pds').write_text(re.sub(r'^(PIN|NODE) +\S+', r'\1 ?', source, flags=re.M))
            again, again_hst, _ = run(other, name)
        else:
            (other / f'{name}.pds').write_text(source)
            (other / 'saved.plc').write_bytes((directory / 'saved.plc').read_bytes())
            again, again_hst, again_trf = run(other, name, '--placement', 'saved.plc')
            if (again_hst, again_trf) != (hst, trf):
                failures.append(f'{name}: the saved placement gives other reports')
        if again.returncode or again.stderr or history(again_hst) != rows:
            failures.append(f'{name}: other places give another history: {again.stderr.decode().strip()}')
        else:
            fixed_open += 1

        # Clock enables: the same design with feedback terms, on this part and on a MACH 4 part.
        # XOR terms: the same design with sums.
        for table, parts, marks, what in ((FEEDBACK, (None, 'MACH435'), ['.CE'], 'feedback'),
                                          (SUMS, (None,), [':+:', ':*:'], 'sums')):
            if name not in table:
                continue
            twin = source
            for old, new in table[name]:
                assert twin.count(old) == 1, old
                twin = twin.replace(old, new)
            assert not any(mark in twin for mark in marks)
            for part in parts:
                other = work / f'{name}-{what}-{part}'
                other.mkdir()
                text = re.sub(r'^(PIN|NODE) +\S+', r'\1 ?', twin, flags=re.M)
                if part:
                    text = re.sub(r'^(CHIP +\S+) +\S+', rf'\1 {part}', text, flags=re.M)
                    head, loaded = text.split('\nSETF CLK\n')
                    for signal in POWER_UP[name]:
                        head = re.sub(rf'^(CHECK.*?) /?{signal}\b', r'\1', head, flags=re.M)
                    text = head + '\nSETF CLK\n' + loaded
                (other / f'{name}.pds').write_text(text)
                written, twin_hst, _ = run(other, name)
                theirs = history(twin_hst)
                late = POWER_UP[name] if part else {}
                clashes = set(re.findall(r'CHECK mismatch at vector \d+ for (\w+)', written.stderr.decode()))
                if written.returncode or clashes - set(late) or set(theirs) != set(rows) or any(
                        theirs[signal][late.get(signal, 0):] != rows[signal][late.get(signal, 0):]
                        for signal in rows):
                    failures.append(f'{name} with {"sums" if table is SUMS else "feedback terms"}, {part or "MACH 5"}: '
                                    f'{written.stderr.decode().strip() or "another history"}')
                elif table is SUMS:
                    sums += 1
                else:
                    feedback += 1

        # The fitter report of such a source and of its PLA.
        if name in FEEDBACK or name in SUMS:
            other = work / f'{name}-report'
            other.mkdir()
            (other / f'{name}.pds').write_text(source)
            written = subprocess.run([machxl, '--emit-jedec', f'{name}.pds', '--fitter-reports', 'reports',
                                      '--save-placement', f'{name}.plc'], cwd=other, capture_output=True)
            logic = subprocess.run([machxl, '--emit-pla', f'{name}.pds'], cwd=other, capture_output=True)
            (other / 'pla').mkdir()
            (other / 'pla' / f'{name}.pla').write_bytes(logic.stdout)
            again = subprocess.run([machfitr, f'{name}.pla', '+p', f'../{name}.plc', '--fitter-reports', 'reports'],
                                   cwd=other / 'pla', capture_output=True)
            reports = [other / 'reports' / f'{name}.RPT', other / 'pla' / 'reports' / f'{name}.RPT']
            if written.returncode or again.returncode or not all(report.exists() for report in reports):
                failures.append(f'{name}: no fitter report: {(written.stderr + again.stderr).decode().strip()}')
            else:
                got, same = [sections(design_sections(report.read_text())) for report in reports]
                differing = [title for title in got if title != 'Signals_Fanout_List' and
                             (sorted if title.endswith('_Signal_List') else list)(got[title]) !=
                             (sorted if title.endswith('_Signal_List') else list)(same.get(title, []))]
                if list(got) != list(same) or 'Pinout_Listing' not in got or differing:
                    failures.append(f'{name}: the fitter reports of the source and of its PLA differ: {differing}')

        # XOR terms where they need fewer product terms, and the logic of the sums.
        if name in SUMS:
            flat = subprocess.run([machxl, '--emit-pla', f'{name}.pds'], cwd=work / f'{name}-sums-None',
                                  capture_output=True)
            (work / f'{name}-sums-None' / f'{name}.pla').write_bytes(flat.stdout)
            (directory / f'{name}.jed').write_bytes(result.stdout)
            (terms, exclusive), (flat_terms, flat_exclusive) = data_terms(logic.stdout), data_terms(flat.stdout)
            expected = TERMS[name]
            if terms != {signal: both[0] for signal, both in expected.items()}:
                failures.append(f'{name}: product terms {terms}')
            elif flat_terms != {signal: both[1] for signal, both in expected.items()} or flat_exclusive:
                failures.append(f'{name} with sums: product terms {flat_terms}, XOR terms {sorted(flat_exclusive)}')
            elif exclusive != {signal for signal, both in expected.items() if both[0] < both[1]}:
                failures.append(f'{name}: XOR terms of {sorted(exclusive)}')
            else:
                differences = compare(load(work / f'{name}-sums-None' / f'{name}.pla'), load(directory / f'{name}.jed'))
                failures.extend(f'{name} against its sums: {difference}' for difference in differences)

        # A clock enable is refused for another family.
        if name in FEEDBACK:
            other = work / f'{name}-family'
            other.mkdir()
            (other / f'{name}.pds').write_text(re.sub(r'^(PIN|NODE) +\S+', r'\1 ?', re.sub(
                r'^(CHIP +\S+) +\S+', r'\1 MACH435', source, flags=re.M), flags=re.M))
            refused = subprocess.run([machxl, '--emit-jedec', f'{name}.pds'], cwd=other, capture_output=True)
            if not refused.returncode or refused.stdout or b'Unsupported sequential function: CE' not in refused.stderr:
                failures.append(f'{name} for MACH435: {refused.stderr.decode().strip() or "taken"}')

        # Another family, the same history.
        if name not in OPEN:
            continue
        for part in OTHER_PARTS[name]:
            other = work / f'{name}-{part}'
            other.mkdir()
            (other / f'{name}.pds').write_text(re.sub(r'^(CHIP +\S+) +\S+', rf'\1 {part}', source, flags=re.M))
            family, family_hst, _ = run(other, name, project=False)
            theirs = history(family_hst)
            logic = subprocess.run([machxl, '--emit-pla', f'{name}.pds'], cwd=other, capture_output=True)
            if family.returncode or b'CHECK mismatch' in family.stderr:
                failures.append(f'{name} for {part}: {family.stderr.decode().strip()}')
            elif not all(line in logic.stdout.decode().splitlines() for line in OTHER_PLA.get(name, [])):
                failures.append(f'{name} for {part}: the PLA has no {" and ".join(OTHER_PLA[name])}')
            elif name in WHOLE and b'_N_O_D_E_' in logic.stdout:
                failures.append(f'{name} for {part}: the PLA has a node of the compiler')
            elif {signal: theirs.get(signal) for signal in rows} != rows:
                failures.append(f'{name} for {part}: another history')
            else:
                compared += 1
                vectors += len(next(iter(rows.values())))

    # A CHECK that does not hold.
    name = 'sim_count'
    source = (SOURCES / f'{name}.pds').read_text()
    assert source.count('CHECK C0 C1 CARRY') == 1
    directory = work / 'clash'
    directory.mkdir()
    (directory / f'{name}.pds').write_text(source.replace('CHECK C0 C1 CARRY', 'CHECK C0 /C1 CARRY'))
    result, hst, _ = run(directory, name)
    warning = f'{name}.pds: warning: simulation CHECK mismatch at vector '
    if (result.returncode or not result.stdout or result.stderr.decode().count(warning) != 1
            or not result.stderr.decode().strip().endswith(' for C1') or b'Check clash    1:C1' not in hst):
        failures.append(f'a CHECK that does not hold: {result.stderr.decode().strip() or "no warning"}')

    # A clock that is declared active low.
    low_clock = source.replace('PIN ? CLK', 'PIN ? /CLK')
    assert low_clock != source
    histories = []
    for part in (None, 'MACH435'):
        directory = work / f'low-clock-{part}'
        directory.mkdir()
        text = re.sub(r'^(CHIP +\S+) +\S+', rf'\1 {part}', low_clock, flags=re.M) if part else low_clock
        (directory / f'{name}.pds').write_text(text)
        result, hst, _ = run(directory, name)
        if result.returncode or b'CHECK mismatch' in result.stderr:
            failures.append(f'a clock declared active low, {part or "MACH 5"}: {result.stderr.decode().strip()}')
        histories.append(history(hst))
    clock = histories[0].get('CLK', '')
    if histories[0] != histories[1] or not clock.startswith('H') or 'L' not in clock:
        failures.append('a clock declared active low: another history')

    # The setting that chooses the placement of the simulation has no effect.
    name = 'sim_cells'
    directory = work / 'setting'
    directory.mkdir()
    (directory / f'{name}.pds').write_text((SOURCES / f'{name}.pds').read_text())
    (directory / 'project.mxl').write_text('[SIM_PLACE]=Design file\n')
    result, hst, _ = run(directory, name, '--settings', 'project.mxl')
    if result.returncode or result.stderr or hst != (work / name / 'reports' / f'{name}.HST').read_bytes():
        failures.append(f'SIM_PLACE: {result.stderr.decode().strip() or "another history"}')

    # The sources without a SIMULATION section.
    others = sorted(path.stem for path in SOURCES.glob('*.pds') if path.stem not in PLACED + OPEN)
    modelled = 0
    directory = work / 'others'
    directory.mkdir()
    for name in others:
        (directory / f'{name}.pds').write_text((SOURCES / f'{name}.pds').read_text())
        options = []
        if (SOURCES / f'{name}.plc').exists():
            (directory / f'{name}.plc').write_text((SOURCES / f'{name}.plc').read_text())
            options = ['--placement', f'{name}.plc']
        plain = subprocess.run([machxl, '--emit-jedec', f'{name}.pds', *options], cwd=directory, capture_output=True)
        result, _, _ = run(directory, name, *options)
        if result.returncode or result.stderr != plain.stderr or result.stdout != plain.stdout:
            failures.append(f'{name}: {result.stderr.decode().strip() or "the simulation changes the JEDEC file"}')
        else:
            modelled += 1

print(f'sources simulated with every CHECK true {simulated}/{len(PLACED + OPEN)}, other places with the same '
      f'history {fixed_open}/{len(PLACED + OPEN)}, other families with the same history '
      f'{compared}/{sum(len(parts) for parts in OTHER_PARTS.values())} ({vectors} history columns), clock enables '
      f'as feedback terms with the same history {feedback}/{2 * len(FEEDBACK)}, XOR terms as sums with the same '
      f'history {sums}/{len(SUMS)}, sources without a simulation taken {modelled}/{len(others)}')
for failure in failures:
    print(failure)
sys.exit(1 if failures else 0)
