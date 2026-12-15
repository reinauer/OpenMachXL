#!/usr/bin/env python3
"""Fitter PLA inputs that read the pin or the macrocell of a signal.

machfitr_pla_reads.py MACHFITR LC4K_CHECK

x.PIN and x.IO read the pin of x, x.FB and x.REG the output of its
macrocell. They differ for an output with an output enable: while it is
disabled, its pin carries what drives it from outside.

- ispMACH 4000 (LC4032V, LC4256V): a combinatorial and a registered
  output with an output enable, also on an active-low pin, whose pin and
  macrocell logic reads apart, and outputs whose pin alone is read.
  lc4k_check takes the pin and the macrocell of an output for two signals,
  so a fit that reads the wrong one fails; the fit of the PLA with the two
  reads swapped must fail the check against the PLA.
- MACH 1 to 4: an output without an output enable shows its macrocell at
  its pin, so both reads are the bare name: the fit equals that of the PLA
  with one input of that name. (Outputs with an enable are cases of
  machfitr-pla-reference.)
- MACH 5: the routes that the fitter chooses read the node RN_x, which
  names the macrocell of x, from that macrocell and x from its pad, also
  for the own output that a T register with an output enable toggles
  from; both reads of an output without an enable are the bare name.
- Errors: the macrocell of an input pin, the pin of a node.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

fitter, checker = (Path(p).resolve() for p in sys.argv[1:3])
failures = []


def run(args, cwd):
    return subprocess.run([str(a) for a in args], cwd=cwd, capture_output=True, text=True, timeout=600)


def pla(device, pins, inputs, outputs, rows, nodes=''):
    """A fitter PLA: rows are (input pattern, output column)."""
    text = f'#AMD TITLE  reads\n#AMD DEVICE  {device}\n#AMD PIN  {len(pins.split())} {pins}\n'
    if nodes:
        text += f'#AMD NODE  {len(nodes.split())} {nodes}\n'
    text += f'.i {len(inputs.split())}\n.o {len(outputs.split())}\n.type f\n'
    text += f'.ilb  {inputs}\n.ob   {outputs}\n.p {len(rows)}\n'
    for pattern, column in rows:
        mask = ['0'] * len(outputs.split())
        mask[column] = '1'
        text += f'{pattern} {"".join(mask)}\n'
    return text + '.e\n'


def fit(work, name, text, *options):
    work.mkdir(parents=True, exist_ok=True)
    (work / f'{name}.pla').write_text(text)
    jed = work / f'{name}.jed'
    if jed.exists():
        jed.unlink()
    result = run([fitter, f'{name}.pla', *options], work)
    return result, jed


def fuses(jed):
    """The fuse lines of a JEDEC file, without its notes and checksums."""
    return [line for line in jed.read_text().split('*') if line.strip().startswith(('L', 'QF'))]


# An output with logic and an output enable whose pin r reads and whose
# macrocell s reads, as x.io and x.reg or as x.PIN and x.FB: a combinatorial
# one, a register and a register on an active-low pin. The second PLA reads
# them the other way round.
def lc4k_cases(device, clock, inputs, outputs):
    a, b, c = inputs
    t, r, s = outputs
    comb = (f'a:{a} b:{b} t:{t} r:{r} s:{s}', 'a b', 't', 'r s t t.OE',
            [('--1-', 0), ('---1', 1), ('1---', 2), ('-1--', 3)])
    reg = (f'clk:{clock} d:{a} en:{b} e{{low}}:{t} r:{r} s:{s}', 'clk d en', 'e', 'e.REG e.C e.OE r s',
           [('-1---', 0), ('1----', 1), ('--1--', 2), ('---1-', 3), ('----1', 4)])
    cases = []
    for label, (pins, given, name, ob, rows) in (('comb', comb), ('reg', reg), ('low', reg)):
        pins = pins.format(low='-' if label == 'low' else '')
        for io, fb in (('io', 'reg'), ('PIN', 'FB')):
            cases.append((f'{label}_{io.lower()}', pla(device, pins, f'{given} {name}.{io} {name}.{fb}', ob, rows),
                          pla(device, pins, f'{given} {name}.{fb} {name}.{io}', ob, rows)))
    # The pin alone: of a combinatorial and of a registered output.
    cases.append(('comb_pin_only', pla(device, f'a:{a} b:{b} t:{t} r:{r}', 'a b t.io', 'r t t.OE',
                                       [('--1', 0), ('1--', 1), ('-1-', 2)]), None))
    cases.append(('reg_pin_only', pla(device, f'clk:{clock} d:{a} en:{b} e:{t} r:{r}', 'clk d en e.io',
                                      'e.REG e.C e.OE r', [('-1--', 0), ('1---', 1), ('--1-', 2), ('---1', 3)]),
                  None))
    # The macrocell alone of a combinatorial output, whose bare name reads
    # its pin.
    cases.append(('comb_cell_only', pla(device, f'a:{a} b:{b} c:{c} t:{t} r:{r}', 'a b c t.reg', 'r t t.OE',
                                        [('--11', 0), ('1---', 1), ('-1--', 2)]), None))
    return cases


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)

    for device, clock, inputs, outputs in (('LC4032V-75T48C', 43, (45, 46, 47), (8, 9, 10)),
                                           ('LC4256V-75T100C', 89, (12, 23, 27), (3, 15, 30))):
        for label, text, swapped in lc4k_cases(device, clock, inputs, outputs):
            work = root / device / label
            result, jed = fit(work, 'design', text)
            if result.returncode or not jed.exists():
                failures.append(f'{device} {label}: {result.stderr.strip()}')
                continue
            check = run([checker, 'design.pla', 'design.jed', '-defaults'], work)
            if check.returncode:
                failures.append(f'{device} {label}: lc4k_check: {(check.stderr or check.stdout).strip()}')
                continue
            if swapped:
                result, other = fit(work, 'swapped', swapped)
                check = run([checker, 'design.pla', 'swapped.jed'], work)
                if result.returncode or check.returncode != 1:
                    failures.append(f'{device} {label}: the fit with the reads swapped passes the check')
                    continue
            print(f'{device} {label}: fitted and checked')

    # MACH 1 to 4: reads of an output without an output enable.
    for device in ('mach110', 'mach111', 'mach210', 'mach215', 'mach355', 'mach445', 'mach465'):
        cases = {
            'register': ('clk:0 d:0 e:0 r:0 s:0', 'e.REG e.C r s',
                         [('-1--', 0), ('1---', 1), ('---1', 2), ('--1-', 3)], 'clk d e.FB e.PIN',
                         [('-1-', 0), ('1--', 1), ('--1', 2), ('--1', 3)], 'clk d e'),
            'combinatorial': ('a:0 b:0 t:0 r:0 s:0', 'r s t',
                              [('--01', 0), ('1-1-', 1), ('1---', 2)], 'a b t.FB t.PIN',
                              [('1-1', 1), ('1--', 2)], 'a b t'),
        }
        for label, (pins, ob, rows, ilb, plain_rows, plain_ilb) in cases.items():
            work = root / device / label
            result, jed = fit(work, 'reads', pla(device, pins, ilb, ob, rows))
            # r = t.FB & !t.PIN is never true when both read the same.
            plain, other = fit(work, 'plain', pla(device, pins, plain_ilb, ob, plain_rows))
            if result.returncode or plain.returncode or not jed.exists() or not other.exists():
                failures.append(f'{device} {label}: {result.stderr.strip()} {plain.stderr.strip()}')
            elif fuses(jed) != fuses(other):
                failures.append(f'{device} {label}: the reads do not fit as the bare name')
            else:
                print(f'{device} {label} without an output enable: both reads fit as the bare name')

    # MACH 5: the sources of the routes.
    m5 = 'M5-128/68-10YC'
    cases = {
        'combinatorial': (pla(m5, 'a:0 b:0 t:0 r:0 s:0', 'a b t.FB t.PIN', 'r s t t.OE',
                              [('---1', 0), ('--1-', 1), ('1---', 2), ('-1--', 3)]), 't'),
        'register': (pla(m5, 'clk:0 d:0 e:0 en:0 r:0 s:0', 'clk d e.FB e.PIN en', 'e.REG e.C e.OE r s',
                         [('-1---', 0), ('1----', 1), ('----1', 2), ('---1-', 3), ('--1--', 4)]), 'e'),
        'macrocell only': (pla(m5, 'clk:0 d:0 e:0 en:0 s:0 c:0', 'clk d e.FB en c', 'e.REG e.C e.OE s',
                               [('-1---', 0), ('1----', 1), ('---1-', 2), ('--1-1', 3)]), 'e'),
        # A T register toggles from its own output, the macrocell.
        'toggle, macrocell only': (pla(m5, 'clk:0 d:0 e:0 en:0', 'clk d en', 'e.T e.C e.OE',
                                       [('-1-', 0), ('1--', 1), ('--1', 2)]), 'e'),
    }
    for label, (text, signal) in cases.items():
        work = root / 'mach5' / re.sub(r'\W+', '_', label)
        result, jed = fit(work, 'reads', text, '--save-placement', 'reads.plc')
        if result.returncode or not jed.exists():
            failures.append(f'MACH 5 {label}: {result.stderr.strip()}')
            continue
        records = [line.split() for line in (work / 'reads.plc').read_text().splitlines()]
        sources = {}
        for record in records:
            if len(record) == 5 and record[0] == 'Input' and record[4] == 'Local':
                sources.setdefault(record[3], set()).add('Cell' if int(record[2]) < 16 else 'Pad')
            elif len(record) == 5 and record[0] == 'Feed':
                sources.setdefault(record[3], set()).add(record[4])
        want = {f'RN_{signal}': {'Cell'}}
        if 'only' not in label:
            want[signal] = {'Pad'}
        elif signal in sources:
            failures.append(f'MACH 5 {label}: {signal} is read from {sources[signal]}')
        if any(sources.get(name) != kinds for name, kinds in want.items()):
            failures.append(f'MACH 5 {label}: read from {sources}, want {want}')
        else:
            print(f'MACH 5 {label}: every read comes from the source it names')
    rows = [('-1--', 0), ('1---', 1), ('---1', 2), ('--1-', 3)]
    result, jed = fit(root / 'mach5' / 'plain', 'reads', pla(m5, 'clk:0 d:0 e:0 r:0 s:0', 'clk d e.FB e.PIN',
                                                            'e.REG e.C r s', rows))
    plain, other = fit(root / 'mach5' / 'plain', 'plain', pla(m5, 'clk:0 d:0 e:0 r:0 s:0', 'clk d e',
                                                             'e.REG e.C r s',
                                                             [('-1-', 0), ('1--', 1), ('--1', 2), ('--1', 3)]))
    if result.returncode or plain.returncode or fuses(jed) != fuses(other):
        failures.append('MACH 5 without an output enable: the reads do not fit as the bare name')
    else:
        print('MACH 5 without an output enable: both reads fit as the bare name')

    # Reads that the design does not have.
    for device in ('mach445', 'LC4032V-75T48C'):
        rejects = {
            'the macrocell of an input': (pla(device, 'a:0 b:0 r:0', 'a.FB b', 'r', [('11', 0)]),
                                          'input a.FB reads the macrocell of a, which has no logic'),
            'the pin of a node': (pla(device, 'a:0 b:0 r:0', 'a n.PIN', 'r n', [('11', 0), ('1-', 1)], 'n:0'),
                                  'input n.PIN reads the pin of the node n'),
        }
        for label, (text, expected) in rejects.items():
            result, jed = fit(root / 'reject' / device / label.replace(' ', '_'), 'reads', text)
            if result.returncode == 0 or jed.exists():
                failures.append(f'{device} {label}: fitted')
            elif expected not in result.stderr:
                failures.append(f'{device} {label}: expected "{expected}", got {result.stderr.strip()}')
            else:
                print(f'{device} {label}: rejected')

if failures:
    print('\n'.join(failures), file=sys.stderr)
    sys.exit(1)
