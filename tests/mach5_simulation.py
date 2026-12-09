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
from report_banner import without_banner

machxl = Path(sys.argv[1]).resolve()
SOURCES = ROOT / 'tests/mach5-sources'
PLACED = ['sim_cells']
OPEN = ['sim_common', 'sim_count']
OTHER_PARTS = ['MACH435', 'MACH210']
ROW = re.compile(r'^[ /]([A-Za-z_]\w*) +([HLZX?]+) *$')


def run(directory, name, *options):
    """machxl on NAME.pds in `directory`: the process, the history and the trace."""
    result = subprocess.run([machxl, '--emit-jedec', f'{name}.pds', '--simulate', '--simulation-reports', 'reports',
                             *options], cwd=directory, capture_output=True)
    reports = [directory / 'reports' / f'{name}.{kind}' for kind in ('HST', 'TRF')]
    return result, *[path.read_bytes() if path.exists() else b'' for path in reports]


def history(report):
    """The values of every signal of a history report, page after page."""
    rows = {}
    for line in report.decode().split('\r\n'):
        row = ROW.match(line)
        if row and row[1] not in ('GND', 'VCC'):
            rows[row[1]] = rows.get(row[1], '') + row[2]
    return rows


failures = []
simulated = fixed_open = compared = vectors = 0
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
        plain = subprocess.run([machxl, '--emit-jedec', f'{name}.pds'], cwd=directory, capture_output=True)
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

        # Another family, the same history.
        if name not in OPEN:
            continue
        for part in OTHER_PARTS:
            other = work / f'{name}-{part}'
            other.mkdir()
            (other / f'{name}.pds').write_text(re.sub(r'^(CHIP +\S+) +\S+', rf'\1 {part}', source, flags=re.M))
            family, family_hst, _ = run(other, name)
            theirs = history(family_hst)
            if family.returncode or b'CHECK mismatch' in family.stderr:
                failures.append(f'{name} for {part}: {family.stderr.decode().strip()}')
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
      f'{compared}/{len(OPEN) * len(OTHER_PARTS)} ({vectors} history columns), sources without a simulation taken '
      f'{modelled}/{len(others)}')
for failure in failures:
    print(failure)
sys.exit(1 if failures else 0)
