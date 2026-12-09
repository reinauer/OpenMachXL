#!/usr/bin/env python3
"""Fit MachXL sources that name a MACH 5 part.

Most sources of tests/mach5-sources state the place of every signal: a pin
number or a ball in each PIN statement and a node number for each buried
signal. For each source the script runs `machxl --emit-pla` and `machxl
--emit-jedec` and requires

- that the JEDEC file names the part of the CHIP statement,
- that the fitter PLA has the functions the source is there for: registers
  and latches, clocks, set or reset, output enables, complemented sums,
  XOR terms and buried nodes,
- and that the JEDEC file holds the logic of the PLA, which
  tests/mach5_logic.py compares.

`low.pds` declares signals active low and writes equations with a complement.
`low_pins.pds` is the same design written for the levels of the pins, with
every register as a D equation without a complement, so that a set drives
the pin high and a reset drives it low: their PLAs must hold the same logic.
`float.pds` leaves every pin and node to the fitter, among them the state
bit of a state machine, and `board.pds` gives the pins and leaves the nodes:
a second run must write the same file, and so must the saved placement.
`placed.pds` leaves two places to the placement file beside it. A placement
saved with `--save-placement` must give the same file again, and the pull-up
setting of a project must reach the file.

Then the script puts one mistake into a source at a time and requires that
`machxl` refuses it with the message stated here.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'tests'))
from mach5_logic import compare, load

machxl = Path(sys.argv[1]).resolve()
sources = ROOT / 'tests/mach5-sources'

# Source, part of the JEDEC file, and output labels and records that its PLA must have.
DESIGNS = [
    ('features', 'M5-128/68-10YC',
     ['Y0', 'Y0.OE', 'Y1-', 'Q0.REG', 'Q0.C', 'Q0.RE', 'Q1.REG', 'Q1.C', 'Q1.PR', 'L0.G', 'L0.C', 'N0', 'R0.REG',
      'R0.C', 'Q2.REG-', 'Q2.C', 'Q2.PR', 'R1.REG-', 'R1.RE', 'Y2', '#AMD NODE 1 N0:18', '#AMD NODE 1 R0:19',
      '#AMD PIN 1 CLK:13']),
    ('low', 'M5A-256/68-7YC',
     ['Y0-', 'Y0.OE', 'Q0.REG-', 'Q0.PR', 'Q1.REG', 'Q1.PR', 'L0.G-', 'L0.C', 'QJ.REG-', 'QS.REG-', 'QS.PR', 'Y1-',
      'Q3.REG', 'Q3.RE', 'QT.T', 'QT.PR', 'Q4.REG-', 'Q4.PR']),
    ('low_pins', 'M5A-256/68-7YC', ['Y0', 'Q0.REG', 'Q0.PR', 'L0.G', 'QS.PR', 'Q3.RE', 'QT.REG', 'QT.PR', 'Q4.PR']),
    ('balls', 'M5LV-512/256-10AC', ['Y0', 'Q0.REG', 'Q0.C', 'Y1', 'Y1.OE', 'N0', '#AMD NODE 1 N0:451']),
    ('excitation', 'M5A-128/68-YC', ['QJ.REG', 'QJ.C', 'QS.REG', 'QS.C', 'QS.RE']),
    ('placed', 'M5-192/120-10YC', ['N0.REG', 'N0.C', 'Y0']),
    ('sim_xor', 'M5-128/68-10YC',
     ['P.XORL-', 'P.XORR-', 'Q0.REG', 'Q1.XORL_REG', 'Q1.XORR_REG', 'Q3.XORL_REG-', 'Q3.XORR_REG-', 'E', 'L.XORL_G',
      'L.XORR_G', 'X.XORL', 'X.XORR']),
    ('float', 'M5LV-256/68-10YC',
     ['Y', 'Y.OE', 'BUSY.REG', 'T0.T', 'T0.PR', 'L.G', 'N', 'R.REG', 'R.RE', '_ST0.REG', '#AMD PIN 1 CLK:0',
      '#AMD NODE 1 N:0', '#AMD NODE 1 _ST0:0']),
    ('board', 'M5-320/120-10HC',
     ['Q.REG', 'Q.C', 'Y', 'Y.OE', 'N0', 'N1.REG', 'N2', '#AMD PIN 1 Q:157', '#AMD NODE 1 N0:0', '#AMD NODE 1 N1:0']),
]
# Sources that leave places to the fitter: a second run must write the same file.
OPEN = ['float', 'board']
# Options of the fit of a source.
OPTIONS = {'placed': ['--placement', 'placed.plc']}

# Source, the text to replace, its replacement, and the message of the refusal.
MISTAKES = [
    # The device.
    ('features', 'M5-128/68-10YC', 'M5-128/99-10YC', 'Unsupported device: M5-128/99-10YC'),
    ('features', 'M5-128/68-10YC', 'MACH128999', 'Unsupported device: MACH128999'),
    # Pin numbers: beyond the package, a supply pin, a ground pin, a test pin, a pin taken twice.
    ('features', 'PIN 93  A', 'PIN 101 A', 'P127: invalid pin number for this device or macro: 101'),
    ('features', 'PIN 93  A', 'PIN 14  A', 'Invalid signal pin for M5-128/68-10YC: 14'),
    ('features', 'PIN 93  A', 'PIN 1   A', 'Invalid signal pin for M5-128/68-10YC: 1'),
    ('features', 'PIN 93  A', 'PIN 3   A', 'Invalid signal pin for M5-128/68-10YC: 3'),
    ('features', 'PIN 94  B', 'PIN 93  B', 'Duplicate physical pin assignment'),
    ('features', 'PIN 13  CLK', 'PIN 13  CLK\nPIN 5 GND', 'Invalid PIN position for GND'),
    # Balls: no ball of the package, a number, a ball without a connection, ground, supply, a test ball.
    ('balls', 'PIN E23  A', 'PIN ZZ9  A', 'P127: invalid pin number for this device or macro: ZZ9'),
    ('balls', 'PIN E23  A', 'PIN 5    A', 'P127: invalid pin number for this device or macro: 5'),
    ('balls', 'PIN E23  A', 'PIN A1   A', 'Invalid signal pin for M5LV-512/256-10AC: A1'),
    ('balls', 'PIN E23  A', 'PIN C26  A', 'Invalid signal pin for M5LV-512/256-10AC: C26'),
    ('balls', 'PIN E23  A', 'PIN D23  A', 'Invalid signal pin for M5LV-512/256-10AC: D23'),
    ('balls', 'PIN E23  A', 'PIN C24  A', 'Invalid signal pin for M5LV-512/256-10AC: C24'),
    # Node numbers: 2 to the number of macrocells plus 1.
    ('features', 'NODE 18 N0', 'NODE 130 N0', 'P128: invalid node number for this device or macro: 130'),
    ('features', 'NODE 18 N0', 'NODE 1 N0', 'P128: invalid node number for this device or macro: 1'),
    ('balls', 'NODE 451 N0', 'NODE 514 N0', 'P128: invalid node number for this device or macro: 514'),
    # What a macrocell does not have.
    ('features', 'Q0.RSTF = C', 'Q0.RSTF = C\nQ0.SETF = EN', 'Q0: a MACH 5 macrocell has a set or a reset, not both'),
    ('features', 'NODE 18 N0', 'NODE 18 N0 PAIR Y0', 'PAIR is not supported on this device: N0'),
    ('features', 'PIN 97  Y0', 'PIN 97  Y0 PAIR N0', 'PAIR is not supported on this device: Y0'),
    ('features', 'L0.CLKF = EN', 'L0.CLKF = EN\nL0.RSTF = A', 'L0: a MACH 5 latch has no clock enable, set or reset'),
    # A clock enable belongs to a register on a clock pin, and it is one product term.
    ('features', 'L0.CLKF = EN', 'L0.CLKF = EN\nL0.CE = A', 'L0: a MACH 5 latch has no clock enable, set or reset'),
    ('features', 'N0 = B * C', 'N0 = B * C\nN0.CE = A', 'N0: clock, clock enable, set or reset without a register'),
    ('features', 'R0.CLKF = A * B', 'R0.CLKF = A * B\nR0.CE = C',
     'R0: a register on a product-term clock has no clock enable; its clock is not one signal without a '
     'complement mark'),
    ('features', 'Q0.CLKF = CLK', 'Q0.CLKF = A\nQ0.CE = B',
     'Q0: a register on a product-term clock has no clock enable; its clock A is on pin 93, which is not a clock '
     'pin'),
    ('features', 'Q0.CLKF = CLK', 'Q0.CLKF = N0\nQ0.CE = B',
     'Q0: a register on a product-term clock has no clock enable; its clock N0 is not an input'),
    ('features', 'Q0.CLKF = CLK', 'Q0.CLKF = CLK\n/Q0.CE = A * B', 'Q0.CE has more than one product term'),
    # Places that the fit refuses: two signals on a macrocell, logic on a clock pin.
    ('features', 'NODE 19 R0', 'NODE 18 R0', 'N0 and R0 are placed on one macrocell'),
    ('features', 'NODE 18 N0', 'NODE 10 N0', 'Y0 and N0 are placed on one macrocell'),
    ('features', 'PIN 97  Y0', 'PIN 63  Y0', 'Y0 has logic and cannot be on a clock pin'),
]
# Changes that a source takes: the last node of the die, a ball in small letters, an input on a clock pin,
# the supply, ground and unconnected pins declared for what they are, a set that is never true, and
# clock enables: one signal, the complement of one, always true and never true.
ACCEPTED = [
    ('features', 'Q0.RSTF = C', 'Q0.RSTF = C\nQ0.SETF = GND'),
    ('features', 'Q0.CLKF = CLK', 'Q0.CLKF = CLK\nQ0.CE = EN'),
    ('features', 'Q0.CLKF = CLK', 'Q0.CLKF = CLK\n/Q0.CE = EN'),
    ('features', 'Q0.CLKF = CLK', 'Q0.CLKF = CLK\nQ0.CE = VCC'),
    ('features', 'Q0.CLKF = CLK', 'Q0.CLKF = CLK\nQ0.CE = GND'),
    ('balls', 'NODE 451 N0', 'NODE 513 N0'),
    ('balls', 'PIN E23  A', 'PIN e23  A'),
    ('features', 'PIN 93  A', 'PIN 63  A'),
    ('features', 'PIN 13  CLK', 'PIN 13  CLK\nPIN 14 VCC\nPIN 1 GND\nPIN 3 NC'),
]

failures = []


def run(directory, *arguments):
    return subprocess.run([str(machxl), *arguments], cwd=directory, capture_output=True, timeout=120)


def records(data):
    """The part of a JEDEC file that does not name the design."""
    return data[data.index(b'NOTE DEVICE'):data.index(b'\x03')]


def pla_names(text):
    """The output labels of a PLA and its PIN and NODE records."""
    lines = [line.strip() for line in text.splitlines()]
    start = next(at for at, line in enumerate(lines) if line.startswith('.ob '))
    end = next(at for at in range(start + 1, len(lines)) if lines[at].startswith('.'))
    return set(' '.join(lines[start:end]).split()[1:]) | {line for line in lines if line.startswith('#AMD')}


def changed(directory, name, old, new):
    """The file of the source `name` with `old` replaced by `new`."""
    text = (sources / f'{name}.pds').read_text()
    assert text.count(old) == 1, (name, old)
    path = directory / f'{name}.pds'
    path.write_text(text.replace(old, new))
    return path.name


def fit(directory, name, *options):
    """The PLA and the JEDEC file of a source in `directory`, or None with a failure recorded."""
    pla = run(directory, '--emit-pla', f'{name}.pds', *options)
    jedec = run(directory, '--emit-jedec', f'{name}.pds', *options, *OPTIONS.get(name, []))
    if pla.returncode or jedec.returncode:
        failures.append(f'{name}: {(pla.stderr + jedec.stderr).decode().strip()}')
        return None
    return pla.stdout, jedec.stdout


with tempfile.TemporaryDirectory() as temporary:
    work = Path(temporary)
    fitted, plas = 0, {}
    for name, part, labels in DESIGNS:
        directory = work / name
        directory.mkdir()
        for source in sources.glob(f'{name}.*'):
            (directory / source.name).write_bytes(source.read_bytes())
        result = fit(directory, name)
        if not result:
            continue
        (directory / f'{name}.pla').write_bytes(result[0])
        (directory / f'{name}.jed').write_bytes(result[1])
        plas[name] = directory / f'{name}.pla'
        missing = [label for label in labels if label not in pla_names(result[0].decode())]
        differences = compare(load(plas[name]), load(directory / f'{name}.jed'))
        if f'NOTE DEVICE AMD {part} *'.encode() not in result[1]:
            failures.append(f'{name}: the JEDEC file does not name {part}')
        elif missing:
            failures.append(f'{name}: the PLA has no {", ".join(missing)}')
        elif differences:
            failures.extend(f'{name}: {difference}' for difference in differences)
        else:
            fitted += 1

    # Active-low declarations against the same design written for the levels of the pins. With every
    # sum asked for uncomplemented the two PLAs can be compared signal by signal.
    directory = work / 'low'
    (directory / 'low_pins.pds').write_bytes((sources / 'low_pins.pds').read_bytes())
    (directory / 'high.mxl').write_bytes(b'[M_POLAR]=High, active high\r\n')
    high = {name: run(directory, '--emit-pla', f'{name}.pds', '--settings', 'high.mxl') for name in ('low', 'low_pins')}
    if any(result.returncode for result in high.values()):
        failures.append(f'low and low_pins: {b"".join(result.stderr for result in high.values()).decode().strip()}')
    else:
        for name, result in high.items():
            (directory / f'{name}.high.pla').write_bytes(result.stdout)
        failures.extend(f'low and low_pins: {difference}'
                        for difference in compare(load(directory / 'low.high.pla'),
                                                  load(directory / 'low_pins.high.pla')))

    # Places that the fitter chooses are the same in a second run, and the saved placement states them.
    for name in OPEN:
        directory = work / name
        first = run(directory, '--emit-jedec', f'{name}.pds', '--save-placement', 'saved.plc')
        second = run(directory, '--emit-jedec', f'{name}.pds')
        stated = run(directory, '--emit-jedec', f'{name}.pds', '--placement', 'saved.plc')
        if first.returncode or second.returncode or stated.returncode:
            failures.append(f'{name}: {(first.stderr + second.stderr + stated.stderr).decode().strip()}')
        elif first.stdout != second.stdout:
            failures.append(f'{name}: a second run writes another file')
        elif first.stdout != stated.stdout:
            failures.append(f'{name}: its saved placement gives another file')

    # A saved placement states every choice and gives the same file again.
    directory = work / 'features'
    first = run(directory, '--emit-jedec', 'features.pds', '--save-placement', 'saved.plc')
    again = run(directory, '--emit-jedec', 'features.pds', '--placement', 'saved.plc')
    saved = (directory / 'saved.plc').read_text() if (directory / 'saved.plc').exists() else ''
    kinds = {line.split()[0] for line in saved.splitlines() if line and line[0] != ';'}
    if first.returncode or again.returncode:
        failures.append(f'saved placement: {(first.stderr + again.stderr).decode().strip()}')
    elif records(first.stdout) != records(again.stdout):
        failures.append('saved placement: it does not give the same file again')
    elif not {'Cluster', 'Term', 'Control', 'PinClock', 'Clock', 'Input'} <= kinds:
        failures.append(f'saved placement: it has only the records {" ".join(sorted(kinds))}')
    refused = run(directory, '--emit-pla', 'features.pds', '--save-placement', 'saved.plc')
    if not refused.returncode or b'--save-placement requires --emit-jedec' not in refused.stderr:
        failures.append('--save-placement was taken with --emit-pla')

    # The pull-up setting of a project changes the file of an M5A part, not its logic.
    directory = work / 'low'
    (directory / 'low.mxl').write_bytes(b'[PULL_UP]=Y\r\n')
    plain = run(directory, '--emit-jedec', 'low.pds')
    pulled = run(directory, '--emit-jedec', 'low.pds', '--settings', 'low.mxl')
    if plain.returncode or pulled.returncode:
        failures.append(f'pull-up: {(plain.stderr + pulled.stderr).decode().strip()}')
    else:
        (directory / 'pulled.jed').write_bytes(pulled.stdout)
        if records(plain.stdout) == records(pulled.stdout):
            failures.append('pull-up: the setting does not change the file')
        failures.extend(f'pull-up: {difference}'
                        for difference in compare(load(plas['low']), load(directory / 'pulled.jed')))

    # The fitter report is written, and the JEDEC file stays as it is.
    directory = work / 'features'
    plain = run(directory, '--emit-jedec', 'features.pds')
    reported = run(directory, '--emit-jedec', 'features.pds', '--fitter-reports', 'reports')
    report = directory / 'reports' / 'features.RPT'
    if plain.returncode or reported.returncode or not report.exists():
        failures.append(f'--fitter-reports: no report: {reported.stderr.decode().strip()}')
    elif "Project 'features' was Fitted Successfully" not in report.read_text():
        failures.append('--fitter-reports: the report does not name the design as fitted')
    elif records(plain.stdout) != records(reported.stdout):
        failures.append('--fitter-reports: the option changes the JEDEC file')

    mistakes = work / 'mistakes'
    mistakes.mkdir()
    refusals = 0
    for name, old, new, message in MISTAKES:
        source = changed(mistakes, name, old, new)
        result = run(mistakes, '--emit-jedec', source)
        said = result.stderr.decode().strip()
        if result.returncode and not result.stdout and said == f'{source}: {message}':
            refusals += 1
        else:
            failures.append(f'{name} with {new!r}: expected {message!r}, got {said!r}')
    accepted = 0
    for name, old, new in ACCEPTED:
        result = run(mistakes, '--emit-jedec', changed(mistakes, name, old, new))
        if result.returncode:
            failures.append(f'{name} with {new!r}: {result.stderr.decode().strip()}')
        else:
            accepted += 1

for failure in failures:
    print(failure, file=sys.stderr)
print(f'sources fitted with equal logic {fitted}/{len(DESIGNS)}, mistakes refused {refusals}/{len(MISTAKES)}, '
      f'other declarations accepted {accepted}/{len(ACCEPTED)}')
sys.exit(1 if failures else 0)
