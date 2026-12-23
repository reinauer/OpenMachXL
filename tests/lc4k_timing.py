#!/usr/bin/env python3
"""Check the path delays that machfitr reports for ispMACH 4000 fits.

lc4k_timing.py MACHFITR

A small design (a combinatorial output, a register with a reset of its own
and a counter with a reset that two registers share) is fitted to a part
of every speed grade of every series. Its paths are those of the
external switching characteristics each grade specifies: the propagation delay
on the 5-PT fast path and through a macrocell, the setup and hold time of a
register against a block clock, clock to output, reset to output and the
clock frequency of a counter. The specified values are rounded to 0.1 ns.
The constraints force the combinatorial output onto the fast path where
the part has one (not the ZE parts, [Fast Bypass] FORCED); fitted again
with the fast path turned off ([Fast Bypass] NONE) it goes through its
macrocell. The clock to output
time is the one of a register that drives the I/O cell of its own number
directly (the ZE parts have no such path); the propagation delay through a
macrocell and the reset to output time count the output routing pool. For
an output whose path differs, tORP of the grade is added or taken off.

The script also checks how the speed grade is chosen (the part number,
-str tPD, the constraint file), the adders of I/O standards and slew rates,
the list form of the slew rate constraints, the longest path that
machfitr writes to $FUSECRAFT_FIT_SUMMARY (and not to $LINCUPL_FIT_SUMMARY),
outputs that the constraints force onto the fast path, and timing-driven
fitting (-str timing_driven), also of a wide sum whose latest term must
skip the tEXP of its SuperWIDE chain, timing targets ([Timing
Constraints], -str tpd_target and the like), and the paths into the oscillator of a ZE part, which the report
lists apart from the others.
"""
from decimal import Decimal, ROUND_HALF_UP
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

fitter = Path(sys.argv[1]).resolve()

# Per part: tPD on the 5-PT fast path (None: the part has none), tPD
# through a macrocell, tS, tH, tCO, tR, fMAX and tORP of its grade.
SPECIFIED = [
    ('LC4032V-25T44C', '2.5', '3.2', '1.8', '0.0', '2.2', '3.5', 400, '0.05'),
    ('LC4128V-27T100C', '2.7', '3.5', '1.8', '0.0', '2.7', '4.0', 333, '0.05'),
    ('LC4256V-3T100C', '3.0', '3.8', '2.0', '0.0', '2.7', '4.4', 322, '0.05'),
    ('LC4384V-35T176C', '3.5', '4.2', '2.0', '0.0', '2.7', '4.5', 322, '0.05'),
    ('LC4064V-5T100C', '5.0', '5.5', '3.0', '0.0', '3.4', '6.3', 227, '0.05'),
    ('LC4032V-75T44C', '7.5', '8.0', '4.5', '0.0', '4.5', '9.0', 168, '0.05'),
    ('LC4064V-10T100I', '10.0', '10.5', '5.5', '0.0', '6.0', '10.5', 125, '0.05'),
    ('LC4064C-5T100C', '5.0', '5.5', '3.0', '0.0', '3.4', '6.3', 227, '0.05'),
    ('LC4256B-75T100C', '7.5', '8.0', '4.5', '0.0', '4.5', '9.0', 168, '0.05'),
    ('LA4032V-75TN44E', '7.5', '8.0', '4.5', '0.0', '4.5', '9.0', 168, '0.05'),
    ('LC4032ZC-35T48C', '3.5', '4.4', '2.2', '0.0', '3.0', '5.0', 267, '0.40'),
    ('LC4064ZC-37T100C', '3.7', '4.7', '2.5', '0.0', '3.2', '6.0', 250, '0.40'),
    ('LC4128ZC-42T100C', '4.2', '5.7', '2.7', '0.0', '3.5', '7.3', 220, '0.40'),
    ('LC4256ZC-45T100C', '4.5', '5.8', '2.9', '0.0', '3.8', '7.5', 200, '0.40'),
    ('LC4064ZC-5T100C', '5.0', '6.0', '3.0', '0.0', '4.2', '7.5', 200, '0.40'),
    ('LC4128ZC-75T100C', '7.5', '8.0', '4.5', '0.0', '4.5', '9.0', 168, '0.40'),
    ('LA4064ZC-75TN100E', '7.5', '8.0', '4.5', '0.0', '4.5', '9.0', 168, '0.40'),
    # The ZE parts have no fast path and route every output through the
    # pool.
    ('LC4032ZE-4TN48C', None, '4.4', '2.2', '0.0', '3.0', '5.0', 260, '0.30'),
    ('LC4064ZE-4TN100C', None, '4.7', '2.5', '0.0', '3.2', '6.0', 241, '0.30'),
    ('LC4128ZE-5TN100C', None, '5.8', '2.9', '0.0', '3.8', '7.5', 200, '0.30'),
    ('LC4256ZE-7TN100C', None, '7.5', '4.5', '0.0', '4.5', '9.0', 172, '0.30'),
]

FAST_PATH = '[Fast Bypass]\nFORCED = y;\n'
NO_FAST_PATH = '[Fast Bypass]\nNONE = y;\n'

# y = a * b; q := d with reset r1; c := /c and e := c, both with reset r2.
DESIGN = """#$ MODULE timing
#$ PINS 10 a b d clk r1 r2 y q c e
.type f
.i 8
.o 10
.ilb a b d clk r1 r2 c.Q q.Q
.ob y q.D q.C q.AR c.D c.C c.AR e.D e.C e.AR
.phase 1111111111
.p 10
11------ 1000000000
--1----- 0100000000
---1---- 0010000000
----1--- 0001000000
------0- 0000100000
---1---- 0000010000
-----1-- 0000001000
------1- 0000000100
---1---- 0000000010
-----1-- 0000000001
.end
"""

failures = []


def fail(message):
    failures.append(message)
    print('FAIL', message)


def fit(work, options, lci=None, env=None, design=DESIGN):
    work.mkdir(parents=True, exist_ok=True)
    (work / 'design.tt4').write_text(design)
    if lci is not None:
        (work / 'design.lci').write_text(lci)
        options = [*options, '-lci', 'design.lci']
    result = subprocess.run([str(fitter), 'design.tt4', *options, '--fitter-reports', '.'], cwd=work,
                            capture_output=True, text=True, timeout=600, env=env)
    report = (work / 'design.rpt').read_text() if not result.returncode else ''
    return result, report


def table(report, title):
    """The rows of a table of the path delay section, by their second column."""
    lines = report.split('** Path Delays **')[1].split('\n' + title + '\n')[1].split('\n\n')[0].splitlines()
    return {line.split()[1]: line.split() for line in lines[1:]}


def ns(text):
    return Decimal(text)


def rounded(value):
    return value.quantize(Decimal('0.1'), rounding=ROUND_HALF_UP)


def check_specified(root):
    # q samples d, a pin the design leaves free: the fitter would give it
    # the input register of d, whose setup time is not the specified one.
    # -t keeps the registers in their macrocells.
    for part, tpd_fast, tpd, ts, th, tco, tr, fmax, torp in SPECIFIED:
        result, report = fit(root / part, ['-dev', part, '-t'], None if tpd_fast is None else FAST_PATH)
        if result.returncode:
            fail(f'{part}: {result.stderr.strip()}')
            continue
        grade = re.search(r'-(\d+)', part).group(1)
        if f'speed grade -{grade} ' not in report:
            fail(f'{part}: not timed at grade -{grade}')
        outputs, registers = table(report, 'Outputs'), table(report, 'Registers')
        orp = ns(torp)

        def routed(row):
            return row[4] == 'ORP'
        # On the fast path.
        y = outputs['y']
        if tpd_fast is None and y[4] == '5-PT':
            fail(f'{part}: y on a fast path the part does not have')
        elif tpd_fast is not None and (y[4] != '5-PT' or rounded(ns(y[5])) != ns(tpd_fast)):
            fail(f'{part}: tPD {y[5]} ({y[4]}), specified {tpd_fast} on the fast path')
        # Through a macrocell and the output routing.
        if tpd_fast is not None:
            again, slow = fit(root / part / 'macrocell', ['-dev', part, '-t'], NO_FAST_PATH)
            if again.returncode:
                fail(f'{part} without the fast path: {again.stderr.strip()}')
                continue
            y = table(slow, 'Outputs')['y']
        got = ns(y[5]) + (0 if routed(y) else orp)
        if y[4] == '5-PT' or rounded(got) != ns(tpd):
            fail(f'{part}: tPD {y[5]} ({y[4]}), specified {tpd} through the macrocell')
        # Clock to output: a register at its own I/O cell, on the ZE parts
        # through the pool.
        for name in ('q', 'c', 'e'):
            row = outputs[name]
            got = ns(row[7]) - (orp if routed(row) and 'ZE' not in part else 0)
            if rounded(got) != ns(tco):
                fail(f'{part}: tCO of {name} {row[7]} ({row[4]}), specified {tco}')
        # Reset to output: the reset of q has a term of its own.
        q = outputs['q']
        got = ns(q[9]) + (0 if routed(q) else orp)
        if q[10] != 'r1' or rounded(got) != ns(tr):
            fail(f'{part}: tR of q {q[9]} from {q[10]} ({q[4]}), specified {tr}')
        reg = registers['q']
        if reg[3] != 'clk' or reg[4] != 'block':
            fail(f'{part}: q has the clock {reg[3]} ({reg[4]})')
        if rounded(ns(reg[5])) != ns(ts) or rounded(ns(reg[6])) != ns(th):
            fail(f'{part}: tSU, tH of q {reg[5]}, {reg[6]}, specified {ts}, {th}')
        clock = re.search(r'^clk \(block, 3 registers\): register to register (\S+) ns \(c to [ce]\), '
                          r'fMAX (\S+) MHz$', report, re.M)
        if not clock or abs(Decimal(clock.group(2)) - fmax) > 1:
            fail(f'{part}: fMAX {clock.group(2) if clock else "-"}, specified {fmax}')
    print(f'{len(SPECIFIED)} parts checked against the specified values')


def check_grades(root):
    # The grade of the part number, of -str tPD and of the constraints.
    cases = [
        ('label', ['-dev', 'LC4064ZE-7TN100C'], None, 'speed grade -7 '),
        ('option', ['-dev', 'LC4064ZE-7TN100C', '-str', 'tPD', '5'], None, 'speed grade -5 '),
        ('option 7.5', ['-dev', 'LC4064V-T100', '-str', 'tPD', '7.5'], None, 'speed grade -75 '),
        ('fastest', ['-dev', 'LC4256V-T100'], None, 'speed grade -3 '),
        ('constraints', [], '[Device]\nPartNumber = LC4064V-T100;\nSpeed = -10;\n', 'speed grade -10 '),
    ]
    for name, options, lci, want in cases:
        result, report = fit(root / 'grade' / name.replace(' ', '_'), options, lci)
        if result.returncode or want not in report:
            fail(f'grade from the {name}: {result.stderr.strip() or re.search(r"speed grade.*", report).group(0)}')
    result, _ = fit(root / 'grade' / 'unknown', ['-dev', 'LC4128ZE-TN100', '-str', 'tPD', '4'])
    if not result.returncode or 'no speed grade -4' not in result.stderr or '-5 -7' not in result.stderr:
        fail(f'LC4128ZE -4: {result.stderr.strip()}')
    result, report = fit(root / 'grade' / 'off', ['-dev', 'LC4064ZE-7TN100C', '-str', 'timing_report', 'OFF'])
    if result.returncode or 'Path Delays' in report:
        fail('-str timing_report OFF')
    result, report = fit(root / 'grade' / 'all', ['-dev', 'LC4064ZE-7TN100C', '-str', 'timing_report', 'ALL'])
    if result.returncode or not re.search(r'^tPD +\S+ +a -> y$', report, re.M):
        fail('-str timing_report ALL lists no paths')
    # FUSECRAFT_FIT_SUMMARY: the longest path, for FuseCraft's choice
    # between two fits. LINCUPL_FIT_SUMMARY, its name before 3.0, is not
    # read any more.
    base_env = {k: v for k, v in os.environ.items()
                if k not in ('FUSECRAFT_FIT_SUMMARY', 'LINCUPL_FIT_SUMMARY')}
    summary = root / 'grade' / 'FUSECRAFT_FIT_SUMMARY.txt'
    result, report = fit(root / 'grade' / 'FUSECRAFT_FIT_SUMMARY', ['-dev', 'LC4064V-10T100I'],
                         env={**base_env, 'FUSECRAFT_FIT_SUMMARY': str(summary)})
    worst = max(Decimal(x) for x in re.findall(r'^t(?:PD|CO|SU) +(\S+) ns', report, re.M))
    period = re.search(r'\(period (\S+) ns\)', report)
    worst = max(worst, Decimal(period.group(1))) if period else worst
    if result.returncode or not summary.exists() or summary.read_text() != f'delay {worst:.3f}\n':
        fail(f'FUSECRAFT_FIT_SUMMARY: {summary.read_text() if summary.exists() else "no file"}, worst {worst}')
    legacy = root / 'grade' / 'LINCUPL_FIT_SUMMARY.txt'
    result, _ = fit(root / 'grade' / 'LINCUPL_FIT_SUMMARY', ['-dev', 'LC4064V-10T100I'],
                    env={**base_env, 'LINCUPL_FIT_SUMMARY': str(legacy)})
    if result.returncode or legacy.exists():
        fail('LINCUPL_FIT_SUMMARY is still read')
    print('speed grades checked')


def check_adders(root):
    # LVCMOS 3.3 V at a and y: 0.6 ns at the input, 0.2 ns at the output;
    # y and q slow by a list over two lines: 1.0 ns more each.
    base, plain = fit(root / 'io' / 'plain', ['-dev', 'LC4064V-75T100C'])
    lci = ('[IO Types]\na = LVCMOS33, PIN, -, -;\ny = LVCMOS33, PIN, -, -;\n'
           '[Slewrate]\nSLOW = y,\n\tq;\nFAST = c;\n')
    result, adders = fit(root / 'io' / 'adders', ['-dev', 'LC4064V-75T100C'], lci)
    if base.returncode or result.returncode:
        fail(f'I/O adders: {base.stderr.strip()} {result.stderr.strip()}')
        return
    p, a = table(plain, 'Outputs'), table(adders, 'Outputs')
    pairs = [('tPD of y', p['y'][5], a['y'][5], '1.80', a['y'][4] == p['y'][4]),
             ('tCO of q', p['q'][7], a['q'][7], '1.00', a['q'][4] == p['q'][4]),
             ('tCO of c', p['c'][7], a['c'][7], '0.00', a['c'][4] == p['c'][4])]
    for what, before, after, delta, same in pairs:
        if same and ns(after) - ns(before) != ns(delta):
            fail(f'I/O adders: {what} {before} -> {after}, expected +{delta}')
    if a['y'][3] != 'slow' or a['q'][3] != 'slow' or a['c'][3] != 'fast':
        fail('slew rate list not applied')
    print('I/O adders checked')


def check_fast_path(root):
    # y = a * b at pin 9 of the LC4064 TQFP100 (I/O cell A13): forced onto
    # the fast path, it takes the macrocell A13 and the sum of its cluster.
    lci = '[Location Assignments]\ny = pin, 9, -, -, -;\n[Fast Bypass]\nFORCED = y;\n'
    result, report = fit(root / 'fast' / 'forced', ['-dev', 'LC4064V-5T100C'], lci)
    if result.returncode or table(report, 'Outputs')['y'][4] != '5-PT':
        fail(f'[Fast Bypass] FORCED: {result.stderr.strip()}')
    result, report = fit(root / 'fast' / 'none', ['-dev', 'LC4064V-5T100C'], NO_FAST_PATH)
    if result.returncode or table(report, 'Outputs')['y'][4] == '5-PT':
        fail(f'[Fast Bypass] NONE: {result.stderr.strip()}')
    # A register, and a part without the fast path, cannot take it.
    for name, part, lci, why in (('register', 'LC4064V-5T100C', '[Fast Bypass]\nFORCED = q;\n', 'not combinatorial'),
                                 ('ZE', 'LC4064ZE-5TN100C', '[Fast Bypass]\nFORCED = y;\n', 'has none')):
        result, _ = fit(root / 'fast' / name, ['-dev', part], lci)
        if not result.returncode or 'cannot take the 5-PT fast path' not in result.stderr or why not in result.stderr:
            fail(f'[Fast Bypass] FORCED on a {name}: {result.stderr.strip() or "fitted"}')
    print('fast path constraints checked')


def check_timing_driven(root):
    # On the LC4256 the fit for density puts y where its output takes the
    # routing pool; the fit for speed puts it on the fast path, with the
    # same resources (-t: no input registers, as above).
    part = 'LC4256V-3T100C'
    off, density = fit(root / 'driven' / 'off', ['-dev', part, '-t', '-str', 'timing_driven', 'OFF'])
    on, speed = fit(root / 'driven' / 'on', ['-dev', part, '-t'])
    if off.returncode or on.returncode:
        fail(f'timing-driven fitting: {off.stderr.strip()} {on.stderr.strip()}')
        return
    def resources(report):
        return re.findall(r'^(?:Macrocells|Logic terms|Control terms|GLB inputs) .*$', report, re.M)
    worst = [re.search(r'^tPD +(\S+) ns', r, re.M).group(1) for r in (density, speed)]
    y = [table(r, 'Outputs')['y'][4] for r in (density, speed)]
    if ('Placement         for density' not in density or 'Placement         for speed' not in speed
            or y != ['ORP', '5-PT'] or ns(worst[1]) >= ns(worst[0]) or resources(density) != resources(speed)):
        fail(f'timing-driven fitting: y {y}, tPD {worst}')
    print(f'timing-driven fitting checked: tPD {worst[0]} -> {worst[1]} ns')


def wide_design():
    """y: 23 terms over i0-i4, then n2 * i0, where n2 = n1 * c and n1 = a * b
    are nodes: the last term settles two macrocells later than the others."""
    labels = ['i0', 'i1', 'i2', 'i3', 'i4', 'a', 'b', 'c', 'n1', 'n2']
    def row(literals, column):
        return ''.join(literals.get(k, '-') for k in labels) + ' ' + ''.join('1' if c == column else '0' for c in range(3))
    sums = [f'{k:05b}' for k in range(32) if bin(k).count('1') % 2 == 0][:15]
    sums += [f'{k:04b}' for k in range(16) if bin(k).count('1') % 2 == 1]
    rows = [row({'a': '1', 'b': '1'}, 0), row({'n1': '1', 'c': '1'}, 1)]
    rows += [row(dict(zip(labels, bits)), 2) for bits in sums] + [row({'n2': '1', 'i0': '1'}, 2)]
    return '\n'.join(['#$ MODULE wide', '#$ PINS 9 i0 i1 i2 i3 i4 a b c y', '#$ NODES 2 n1 n2', '.type f',
                      '.i 10', '.o 3', '.ilb ' + ' '.join(labels), '.ob n1 n2 y', '.phase 111', f'.p {len(rows)}',
                      *rows, '.end']) + '\n'


def check_superwide(root):
    # y has 24 terms, more than the four clusters around its macrocell
    # give: a SuperWIDE chain feeds it. Its last term, from the nodes,
    # settles last; for speed it takes the own allocator of y and the
    # earlier terms take the helper, which saves tEXP on the longest path.
    part = 'LC4064V-5T100C'
    off, density = fit(root / 'wide' / 'off', ['-dev', part, '-str', 'timing_driven', 'OFF'], design=wide_design())
    on, speed = fit(root / 'wide' / 'on', ['-dev', part], design=wide_design())
    if off.returncode or on.returncode:
        fail(f'SuperWIDE chain for speed: {off.stderr.strip()} {on.stderr.strip()}')
        return
    worst = [re.search(r'^tPD +(\S+) ns', r, re.M).group(1) for r in (density, speed)]
    steps = [re.search(r'^SuperWIDE steps +(\d+)', r, re.M).group(1) for r in (density, speed)]
    if steps != ['1', '1'] or ns(worst[0]) - ns(worst[1]) < ns('0.33') or 'Placement         for speed' not in speed:
        fail(f'SuperWIDE chain for speed: tPD {worst}, steps {steps}')
    print(f'SuperWIDE chain for speed checked: tPD {worst[0]} -> {worst[1]} ns')


def check_targets(root):
    # The targets of the constraint file and of -str options, met, missed
    # and without a path; a target missed is a warning, the fit is made.
    part = 'LC4064V-5T100C'
    lci = ('[Timing Constraints]\nlayer = OFF;\ntPD_0 = 2, a, y;\ntCO_0 = 20.0 ns, clk;\n'
           'fMAX_1 = 100, clk, clk;\ntSU_0 = 9, *, nosuch;\n')
    result, report = fit(root / 'targets' / 'lci', ['-dev', part, '-str', 'tco_target', '1'], lci)
    if result.returncode:
        fail(f'timing targets: {result.stderr.strip()}')
        return
    rows = {line.split()[0]: line.split() for line in
            report.split('\nTiming targets\n')[1].split('\n\n')[0].splitlines()[1:-1]}
    outputs = table(report, 'Outputs')
    want = {'tPD_0': ('tPD', 'a', 'y', '2.00', outputs['y'][5], 'missed'),
            'tCO_0': ('tCO', 'clk', '*', '20.00', None, 'met'),
            'fMAX_1': ('fMAX', 'clk', 'clk', '10.00', None, 'met'),
            'tSU_0': ('tSU', '*', 'nosuch', '9.00', '-', 'no'),
            'tco_target': ('tCO', '*', '*', '1.00', None, 'missed')}
    for name, (kind, start, end, limit, actual, state) in want.items():
        row = rows.get(name)
        if (not row or row[1:5] != [kind, start, end, limit] or (actual and row[5] != actual) or row[7] != state
                or (row[5] != '-' and ns(row[6]) != ns(limit) - ns(row[5]))):
            fail(f'timing target {name}: {row}')
    warned = re.findall(r'warning: timing target (\S+):', result.stderr)
    if sorted(warned) != ['tPD_0', 'tco_target'] or not (root / 'targets' / 'lci' / 'design.jed').exists():
        fail(f'timing target warnings: {result.stderr.strip()}')
    for option, value, why in (('fmax_target', 'fast', 'is no frequency in MHz'), ('tpd_target', '-1', 'is no time in ns')):
        result, _ = fit(root / 'targets' / option, ['-dev', part, '-str', option, value])
        if not result.returncode or why not in result.stderr:
            fail(f'-str {option} {value}: {result.stderr.strip() or "fitted"}')
    result, _ = fit(root / 'targets' / 'malformed', ['-dev', part], '[Timing Constraints]\ntPD_0 = 5, a, y, z;\n')
    if not result.returncode or 'malformed timing target' not in result.stderr:
        fail(f'malformed timing target: {result.stderr.strip() or "fitted"}')
    print('timing targets checked')


OSCILLATOR = """#$ MODULE osc
#$ PINS 4 stop run clk q
#$ NODES 3 osc dis res
.type f
.i 5
.o 5
.ilb stop run clk osc q.Q
.ob dis.D dis.C res q.T q.C
.phase 11111
.p 5
1---- 10000
--1-- 01000
-0--- 00100
----- 00010
---1- 00001
.end
"""


def check_oscillator(root):
    # The register dis on the clock pin clk drives DYNOSCDIS, res = /run
    # drives TIMERRES; q toggles on OSCOUT. The paths into the oscillator
    # take tOSCEN and tOSCOD (9.0 ns) to OSCOUT and tTMRRSTO (5.0 ns, 7.0 ns
    # at -7) to TIMEROUT: from clk tGCLK_IN, tCOi and those 9.0 ns; from run
    # tIN, tROUTE, tMCELL, tPDi and tTMRRSTO. They are longer than every
    # path of the outputs and registers, but count toward no worst path
    # and no timing target.
    lci = ('[OSCTIMER Assignments]\nOSCTIMER = dis, res, osc, -, 128;\n\n'
           '[Timing Constraints]\ntPD_0 = 1, *, *;\ntCO_0 = 1, clk, *;\n')
    cases = [('LC4064ZE-4TN100C', '9.00', '11.00', '5.00', '8.50'),
             ('LC4064ZE-7TN100C', '9.00', '11.90', '7.00', '12.90')]
    for part, osc_delay, osc_tco, timer_delay, timer_tpd in cases:
        summary = root / 'oscillator' / f'{part}.txt'
        result, report = fit(root / 'oscillator' / part, ['-dev', part], lci,
                             env={**os.environ, 'FUSECRAFT_FIT_SUMMARY': str(summary)}, design=OSCILLATOR)
        if result.returncode:
            fail(f'oscillator inputs on {part}: {result.stderr.strip()}')
            continue
        rows = {line.split()[0]: line.split() for line in
                report.split('\nOscillator inputs\n')[1].split('\n\n')[0].splitlines()[1:]}
        want = {'DYNOSCDIS': ['dis', 'OSCOUT', osc_delay, '-', '-', osc_tco, 'clk'],
                'TIMERRES': ['res', 'TIMEROUT', timer_delay, timer_tpd, 'run', '-', '-']}
        for name, values in want.items():
            if rows.get(name, [None, None])[2:] != values:
                fail(f'oscillator inputs on {part}: {name} {rows.get(name)}, expected {values}')
        worst = max(Decimal(x) for x in re.findall(r'^t(?:PD|CO|SU) +([\d.]+) ns', report, re.M))
        targets = re.findall(r'^(tPD_0|tCO_0) .* no such path$', report, re.M)
        if worst >= Decimal(osc_tco) or summary.read_text() != f'delay {worst:.3f}\n' or len(targets) != 2:
            fail(f'oscillator inputs on {part} count as paths: worst {worst}, {summary.read_text().strip()}, '
                 f'targets without a path {targets}')
    print('oscillator inputs checked')


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    check_specified(root)
    check_grades(root)
    check_adders(root)
    check_fast_path(root)
    check_timing_driven(root)
    check_superwide(root)
    check_targets(root)
    check_oscillator(root)

if failures:
    print(f'{len(failures)} failures')
    sys.exit(1)
print('all checks passed')
