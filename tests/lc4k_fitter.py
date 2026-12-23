#!/usr/bin/env python3
"""Fit generated ispMACH 4000 designs and check the fuse maps.

lc4k_fitter.py MACHFITR LC4K_CHECK

Random .tt4 designs (seeded, so every run fits the same designs) cover
combinational, D, T and latch storage, XOR halves, block and term clocks,
clock enables, resets and presets, output enables and wide sums. Each is
fitted free and then again with its pins and nodes moved by constraints;
lc4k_check decodes every fuse map and compares it with the design, and
checks that the map leaves what the design does not use as the device
does by default (-defaults: product terms nothing reads erased, on the
ZE parts the power guard off just for the pins the design reads). Every
fourth design is also fitted for density only (-str timing_driven OFF):
the timing-driven fit, the default, must not take more macrocells, terms
or GLB inputs, nor have a longer longest path; and for speed above all
(-str timing_driven SPEED), which may take more GLB inputs, but no more
macrocells or terms, and must not have a longer longest path than the
default fit. Designs of wide sums check that the default fit saves
SuperWIDE steps with the resources of the fit for density, and that
spreading for speed saves more, with SPEED and with a tPD target it
misses otherwise. A few
fitter PLAs that name an LC4000 part, and designs that cannot fit, check
the input path and the errors.
"""
import os
from pathlib import Path
import random
import re
import subprocess
import sys
import tempfile

fitter, checker = (Path(p).resolve() for p in sys.argv[1:3])
failures = []

PARTS = [
    # part, inputs, outputs, nodes
    ('LC4032V-75T44C', 6, 12, 6),
    ('LC4032ZE-5TN48C', 6, 14, 6),
    ('LC4064V-75T100C', 12, 26, 14),
    ('lc4064ze-tq100', 10, 24, 14),
    ('LC4064V-10T44I', 6, 12, 12),
    ('LC4128V-75T144C', 16, 40, 40),
    ('LC4128ZE-7TN100C', 12, 30, 30),
    ('lc4128v-tq128', 14, 36, 30),
    ('LC4256V-75T176C', 20, 80, 90),
    ('LC4256ZE-7TN144C', 16, 60, 60),
    ('LC4256V-5F256BC', 20, 100, 80),
    ('LC4384V-75T176C', 20, 90, 150),
    ('LC4512V-75F256C', 24, 130, 200),
    ('LC4512C-75T176C', 20, 90, 200),
]


class Design:
    def __init__(self, rng, inputs, outputs, nodes, wide):
        self.rng = rng
        self.inputs = [f'i{k}' for k in range(inputs)] + ['oe_n', 'clk', 'clk2', 'rst']
        self.outputs = [f'o{k}' for k in range(outputs)]
        self.nodes = [f'n{k}' for k in range(nodes)]
        self.logic = self.nodes + self.outputs
        self.kind = {}
        for name in self.logic:
            self.kind[name] = rng.choices(['comb', 'D', 'T', 'L', 'X', 'DX'], [30, 35, 10, 5, 10, 10])[0]
        # Outputs with an enable term: read through their pins.
        self.enabled = {o for o in self.outputs if rng.random() < 0.2}
        self.functions = []  # (label, cover, inverted)
        self.wide = wide

    def nets(self, name):
        """The nets a function of `name` may read: no combinational loops.

        Designs have locality: a signal reads the inputs and signals of
        its own group of about a dozen and a few of the next group.
        """
        index = self.logic.index(name) if name in self.logic else len(self.logic)
        group = index // 12
        local = random.Random(group * 7919 + len(self.logic))
        plain = self.inputs[:-4]
        nets = local.sample(plain, min(len(plain), 8)) + ['rst']
        for k, other in enumerate(self.logic):
            if k // 12 != group and not (k // 12 == group + 1 and local.random() < 0.3):
                continue
            if other in self.enabled:
                nets.append(other + '.PIN')
            elif self.kind[other] in ('comb', 'X'):
                if k < index:
                    nets.append(other)
            else:
                nets.append(other + '.Q')
        return nets

    def cover(self, name, terms, width):
        nets = self.nets(name)
        products = []
        for _ in range(terms):
            chosen = self.rng.sample(nets, min(len(nets), self.rng.randint(1, width)))
            products.append({net: self.rng.random() < 0.6 for net in chosen})
        return products

    def build(self):
        rng = self.rng
        for name in self.logic:
            kind = self.kind[name]
            terms = rng.choice([1, 1, 2, 3, 4, 5, 6, 8])
            if name in self.wide:
                terms = self.wide[name]
            storage = {'comb': '', 'X': '', 'D': '.D', 'DX': '.D', 'T': '.T', 'L': '.D'}[kind]
            inverted = kind in ('D', 'comb') and rng.random() < 0.2
            if kind in ('X', 'DX'):
                self.functions.append((f'{name}{storage}.X1', self.cover(name, max(1, terms - 1), 4), False))
                self.functions.append((f'{name}{storage}.X2', self.cover(name, 1, 3), False))
            else:
                self.functions.append((f'{name}{storage}', self.cover(name, terms, 5), inverted))
            if kind != 'comb' and kind != 'X':
                choice = rng.random()
                if choice < 0.6:
                    clock = [{'clk': True}]
                elif choice < 0.7:
                    clock = [{'clk': False}]
                elif choice < 0.8:
                    clock = [{'clk2': True}]
                else:
                    clock = self.cover(name, 1, 2)
                self.functions.append((f'{name}.LH' if kind == 'L' else f'{name}.C', clock, False))
                if kind != 'L' and rng.random() < 0.3:
                    self.functions.append((f'{name}.CE', self.cover(name, 1, 3), rng.random() < 0.3))
                choice = rng.random()
                if choice < 0.35:
                    self.functions.append((f'{name}.AR', [{'rst': True}], False))
                elif choice < 0.45:
                    self.functions.append((f'{name}.AP', [{'rst': True}], False))
                elif choice < 0.55:
                    self.functions.append((f'{name}.AR', self.cover(name, 1, 2), False))
                elif choice < 0.6:
                    self.functions.append((f'{name}.AR', [{'rst': True}], False))
                    self.functions.append((f'{name}.AP', self.cover(name, 1, 2), False))
            if name in self.enabled:
                # Enables shared by several outputs (a pin, active low, and
                # a term) and enables of their own.
                choice = rng.random()
                if choice < 0.3:
                    enable = [{'oe_n': False}]
                elif choice < 0.55:
                    enable = [{'i0': True, 'i1': False}]
                else:
                    enable = self.cover(name, 1, 3)
                self.functions.append((f'{name}.OE', enable, False))
        return self

    def tt4(self):
        inputs = sorted({net for _, cover, _ in self.functions for p in cover for net in p})
        pins = self.inputs + self.outputs
        lines = [f'#$ MODULE generated', '#$ PINS %d %s' % (len(pins), ' '.join(pins)),
                 '#$ NODES %d %s' % (len(self.nodes), ' '.join(self.nodes)), '.type f',
                 f'.i {len(inputs)}', f'.o {len(self.functions)}', '.ilb ' + ' '.join(inputs),
                 '.ob ' + ' '.join(label + ('-' if inv else '') for label, _, inv in self.functions),
                 '.phase ' + '1' * len(self.functions)]
        rows = []
        for column, (_, cover, _) in enumerate(self.functions):
            for product in cover:
                row = ''.join('-' if net not in product else '1' if product[net] else '0' for net in inputs)
                rows.append(row + ' ' + ''.join('1' if k == column else '0' for k in range(len(self.functions))))
        lines += [f'.p {len(rows)}', *rows, '.end']
        return '\n'.join(lines) + '\n'


def run(args, cwd, env=None):
    return subprocess.run([str(a) for a in args], cwd=cwd, capture_output=True, text=True, timeout=600, env=env)


def fit_summary(work, name, text, options):
    """The resources and the longest path of a fit, or None."""
    work.mkdir(parents=True)
    (work / name).write_text(text)
    env = dict(os.environ, FUSECRAFT_FIT_SUMMARY=str(work / 'summary.txt'))
    if run([fitter, name, *options, '--fitter-reports', '.'], work, env).returncode:
        return None
    report = (work / Path(name).with_suffix('.rpt')).read_text()
    number = lambda pattern: [int(n) for n in re.search(pattern, report, re.M).groups()]
    terms = number(r'^Logic terms +(\d+)') + number(r'^Control terms +(\d+) in macrocells, (\d+) shared')
    resources = number(r'^Macrocells +(\d+)') + [sum(terms)] + number(r'^GLB inputs +(\d+)')
    delay = (work / 'summary.txt').read_text().split()
    return resources, float(delay[1]) if delay else 0.0


def fit_and_check(work, name, text, options, check_options=()):
    work.mkdir(parents=True)
    source = work / name
    source.write_text(text)
    result = run([fitter, source.name, *options, '--fitter-reports', '.'], work)
    if result.returncode or not source.with_suffix('.jed').exists():
        return None, result.stderr.strip()
    check = run([checker, source.name, source.with_suffix('.jed').name, '-defaults', *check_options], work)
    if check.returncode:
        return None, 'lc4k_check: ' + (check.stderr or check.stdout).strip()
    return source.with_suffix('.jed').read_text(), ''


def assignments(jedec):
    pins = dict(re.findall(r'NOTE PINS (\S+) : (\S+) :', jedec))
    nodes = {name: (glb, int(cell)) for name, glb, cell in re.findall(r'NOTE NODES (\S+) : ([A-P]X?)_M(\d+)', jedec)}
    return pins, nodes


def glbs(report):
    """The GLB of every signal in a fit report."""
    return {name: re.sub(r'\d+$', '', cell) for name, cell in re.findall(r'^(\S+)\s+\S+\s+([A-P]X?\d+)\s', report, re.M)}


def wide_sums(seed, inputs, outputs):
    """A design of combinational outputs, each a sum of 4 to 40 random
    products of 4 to 7 of the input pins."""
    rng = random.Random(seed)
    rows = []
    for k in range(outputs):
        count, width = rng.randint(4, 40), rng.randint(4, 7)
        products = set()
        while len(products) < count:
            products.add(tuple((i, rng.random() < 0.5) for i in sorted(rng.sample(range(inputs), width))))
        for product in sorted(products):
            literals = dict(product)
            rows.append(''.join('-' if i not in literals else '1' if literals[i] else '0' for i in range(inputs)) +
                        ' ' + ''.join('1' if c == k else '0' for c in range(outputs)))
    names = [f'i{k}' for k in range(inputs)] + [f'o{k}' for k in range(outputs)]
    return '\n'.join(['#$ MODULE wide', f'#$ PINS {len(names)} ' + ' '.join(names), '.type f', f'.i {inputs}',
                      f'.o {outputs}', '.ilb ' + ' '.join(names[:inputs]), '.ob ' + ' '.join(names[inputs:]),
                      '.phase ' + '1' * outputs, f'.p {len(rows)}', *rows, '.e']) + '\n'


def pair(rng, names, glb_of):
    """Two of names to swap, from one GLB where two share one: moving
    logic between GLBs can make a full GLB read more signals than it has
    inputs, and the swap is to move places, not to make designs that
    cannot fit."""
    groups = {}
    for name in names:
        groups.setdefault(glb_of.get(name), []).append(name)
    shared = [g for g in sorted(groups, key=str) if len(groups[g]) >= 2]
    return rng.sample(groups[rng.choice(shared)] if shared else names, 2)


with tempfile.TemporaryDirectory() as directory:
    # LC4K_FITTER_KEEP=DIR keeps the designs and fuse maps.
    root = Path(os.environ.get('LC4K_FITTER_KEEP') or directory)
    rng = random.Random(4000)
    fitted = locked_fits = 0
    for index in range(56):
        part, inputs, outputs, nodes = PARTS[index % len(PARTS)]
        scale = rng.uniform(0.4, 1.0)
        outputs = max(2, int(outputs * scale))
        nodes = int(nodes * scale)
        design = Design(rng, inputs, outputs, nodes, {})
        # Some wide sums: steering and SuperWIDE.
        for name in rng.sample(design.logic, min(len(design.logic), rng.randint(0, 3))):
            design.wide[name] = rng.choice([7, 12, 18, 25, 40, 60])
        text = design.build().tt4()
        label = f'case {index} ({part}, {outputs} outputs, {nodes} nodes)'
        jedec, error = fit_and_check(root / str(index) / 'free', 'design.tt4', text, ['-dev', part])
        if jedec is None:
            # A dense design may not fit; the count below bounds how many.
            if 'does not fit' in error and 'lc4k_check' not in error:
                print(f'{label}: {error}')
            else:
                failures.append(f'{label}: {error}')
            continue
        fitted += 1
        if index % 4 == 0:
            speed = fit_summary(root / str(index) / 'speed', 'design.tt4', text, ['-dev', part])
            density = fit_summary(root / str(index) / 'density', 'design.tt4', text,
                                  ['-dev', part, '-str', 'timing_driven', 'OFF'])
            if not speed or not density or any(a > b for a, b in zip(*(fit[0] for fit in (speed, density)))) \
                    or speed[1] > density[1]:
                failures.append(f'{label}: the fit for speed {speed} against the fit for density {density}')
            # For speed above all: no more macrocells or terms than the fit
            # for density (GLB inputs may grow), no longer path than the
            # default fit.
            work = root / str(index) / 'speed-first'
            first = fit_summary(work, 'design.tt4', text, ['-dev', part, '-str', 'timing_driven', 'SPEED'])
            check = run([checker, 'design.tt4', 'design.jed'], work) if first else None
            if not first or not speed or not density or first[0][0] > density[0][0] or \
                    first[0][1] > density[0][1] or first[1] > speed[1]:
                failures.append(f'{label}: the fit for speed above all {first} against the default fit {speed} '
                                f'and the fit for density {density}')
            elif check.returncode:
                failures.append(f'{label}, for speed above all: lc4k_check: {(check.stderr or check.stdout).strip()}')
        # Fit again with pins and nodes swapped by constraints.
        pins, placed = assignments(jedec)
        glb_of = glbs((root / str(index) / 'free' / 'design.rpt').read_text())
        outputs_placed = [o for o in design.outputs if o in pins]
        swapped = dict(pins)
        if len(outputs_placed) >= 2:
            a, b = pair(rng, outputs_placed, glb_of)
            swapped[a], swapped[b] = pins[b], pins[a]
        lines = ['[Device]', f'PartNumber = {part};', '', '[Location Assignments]', 'layer = OFF;']
        lines += [f'{signal} = Pin, {pin}, -, -, -;' for signal, pin in swapped.items()]
        # Half of the cases also keep their nodes, two of them swapped.
        movable = [n for n in design.nodes if n in placed] if index % 2 else []
        if len(movable) >= 2:
            a, b = pair(rng, movable, glb_of)
            placed[a], placed[b] = placed[b], placed[a]
        lines += [f'{node} = Node, -, -, {glb}, {cell};' for node, (glb, cell) in placed.items() if node in movable]
        # Electrical settings: a slow output, an open drain output, input
        # thresholds.
        named = sorted(swapped)
        outs = [o for o in design.outputs if o in swapped]
        lines += ['', '[IO Types]', 'layer = OFF;']
        lines += [f'{n} = {rng.choice(["LVCMOS33", "LVCMOS18", "LVTTL"])}, PIN, -, -;' for n in named if n.startswith('i')]
        if outs:
            lines.append(f'{outs[0]} = LVCMOS33_OD, PIN, -, -;')
        # Defaults for the others; a constraint of a signal the design does
        # not have is ignored.
        lines += ['', '[Slewrate]', 'layer = OFF;', 'Default = SLOW;'] + [f'{o} = FAST;' for o in outs[1:3]]
        lines += ['removed_signal = FAST;', '', '[Pullup]', 'Default = DOWN;']
        work = root / str(index) / 'locked'
        work.mkdir(parents=True)
        (work / 'pins.lci').write_text('\n'.join(lines) + '\n')
        source = work / 'design.tt4'
        source.write_text(text)
        result = run([fitter, source.name, '-lci', 'pins.lci'], work)
        if result.returncode:
            # Moving a pin can make a design too large for the GLB; the
            # fitter must then say so without writing a map.
            if source.with_suffix('.jed').exists():
                failures.append(f'{label} with constraints: failed but wrote a fuse map')
            elif 'does not fit' not in result.stderr:
                failures.append(f'{label} with constraints: {result.stderr.strip()}')
            else:
                print(f'{label} with constraints: {result.stderr.strip()}')
            continue
        locked_fits += 1
        check = run([checker, source.name, 'design.jed', '-lci', 'pins.lci', '-defaults'], work)
        if check.returncode:
            failures.append(f'{label} with constraints: lc4k_check: {(check.stderr or check.stdout).strip()}')
            continue
        locked, _ = assignments(source.with_suffix('.jed').read_text())
        if locked != swapped:
            failures.append(f'{label} with constraints: the fit moved locked pins')
    print(f'{fitted} generated designs fitted and checked, {locked_fits} of them again with constraints')
    if fitted < 44 or locked_fits < fitted * 3 // 4:
        failures.append(f'only {fitted} of 56 generated designs fitted, {locked_fits} with constraints')

    # Wide sums that share GLBs: packed into as few GLBs as the inputs
    # allow, some take two SuperWIDE steps in the fit for density. The
    # default fit, with the allocation that keeps the placement whose sums
    # settle first, takes one at most, with the same macrocells, terms and
    # GLB inputs.
    for seed, inputs, outputs, part in ((7, 20, 20, 'LC4128V-75T144C'),):
        text = wide_sums(seed, inputs, outputs)
        work = root / 'settle' / f'{seed}-{part}'
        density = fit_summary(work / 'density', 'wide.tt4', text, ['-dev', part, '-str', 'timing_driven', 'OFF'])
        fit = fit_summary(work / 'default', 'wide.tt4', text, ['-dev', part])
        check = run([checker, 'wide.tt4', 'wide.jed', '-defaults'], work / 'default') if fit else None
        if not fit or not density or check.returncode:
            failures.append(f'wide sums {seed} on {part}: ' +
                            ((check.stderr or check.stdout).strip() if check else 'no fit'))
        elif fit[0] != density[0] or fit[1] > density[1] - 0.3:
            failures.append(f'wide sums {seed} on {part}: the default fit {fit} against the fit for density {density}')
        else:
            print(f'wide sums {seed} on {part}: tPD {density[1]} ns for density, {fit[1]} ns by default, '
                  f'both with {fit[0][2]} GLB inputs')

    # Spread over more GLBs (-str timing_driven SPEED, or a tPD target that
    # the fits within the resources of the fit for density miss) each sum
    # takes one SuperWIDE step at most, with more GLB inputs; a target that
    # is met leaves the fit as it is.
    text = wide_sums(2, 24, 20)
    part = 'LC4256V-75T176C'
    fits = {}
    for label, options in (('default', []), ('SPEED', ['-str', 'timing_driven', 'SPEED']),
                           ('target met', ['-str', 'tpd_target', '9.5']),
                           ('target missed', ['-str', 'tpd_target', '8.6'])):
        work = root / 'spread' / label.replace(' ', '_')
        fits[label] = fit_summary(work, 'wide.tt4', text, ['-dev', part, *options])
        check = run([checker, 'wide.tt4', 'wide.jed'], work) if fits[label] else None
        if not fits[label] or check.returncode:
            failures.append(f'wide sums, {label}: ' + ((check.stderr or check.stdout).strip() if check else 'no fit'))
            break
        fits[label] += ((work / 'wide.jed').read_text(),)
    else:
        (mc, terms, inputs), worst, jedec = fits['default']
        for label in ('SPEED', 'target missed'):
            (mc2, terms2, inputs2), worst2, _ = fits[label]
            if mc2 > mc or terms2 > terms or inputs2 <= inputs or worst2 > worst - 0.3:
                failures.append(f'wide sums, {label}: {fits[label][:2]} against the default fit {fits["default"][:2]}')
        if fits['target met'][2] != jedec:
            failures.append('wide sums: a tPD target that is met changed the fit')
        if not any(f.startswith('wide sums') for f in failures):
            print(f'wide sums: tPD {worst} ns with {inputs} GLB inputs; for speed above all '
                  f'{fits["SPEED"][1]} ns with {fits["SPEED"][0][2]}')

    # A fitter PLA naming an LC4000 part, with pins numbered by the PLA.
    pla = """#AMD TITLE  counter
#AMD DEVICE  LC4032V-75T44C
#AMD PIN   7 clk:43 en:0 rst:0 q0:0 q1:2 q2:0 oe:0
.i 7
.o 13
.type f
.ilb  clk en rst q0 q1 q2 oe
.ob   q0.REG q0.C q0.CE q0.RE q1.T q1.C q1.CE q1.RE q2.XORL_REG q2.XORR_REG q2.C q2.PR q2.OE
.phase 1111111111111
.p 12
---0--- 1000000000000
1------ 0100000000000
-1----- 0010000000000
--1---- 0001000000000
---1--- 0000100000000
1------ 0000010000000
-1----- 0000001000000
--1---- 0000000100000
---11-- 0000000010000
-----1- 0000000001000
1------ 0000000000100
--1---- 0000000000010
------1 0000000000001
.e
"""
    _, error = fit_and_check(root / 'pla', 'counter.pla', pla, [])
    if error:
        failures.append(f'fitter PLA: {error}')
    else:
        pins, _ = assignments((root / 'pla' / 'counter.jed').read_text())
        if pins.get('clk') != '43' or pins.get('q1') != '2':
            failures.append(f'fitter PLA: pins not kept: {pins}')
        else:
            print('fitter PLA for LC4032V-75T44C fitted and checked')

    # A numbered node, a register on an active-low pin (q2 on pin 15, its
    # reset and preset exchanged in a macrocell that powers up high) read
    # back by another register, and a register with only a preset, which
    # powers up low like every register.
    pla = """#AMD TITLE  polarity
#AMD DEVICE  LC4032V-75T44C
#AMD PIN   5 clk:43 a:2 b:3 q2-:15 p:0
#AMD NODE  1 n:2
.i 5
.o 8
.type f
.ilb  clk a b q2 n
.ob   q2.REG q2.C q2.RE p.REG p.C p.PR n.T n.C
.phase 11111111
.p 7
-11-- 10000000
---1- 10000000
1---- 01001001
-1--- 00100000
---11 00010000
-1-1- 00000100
-1--1 00000010
.e
"""
    _, error = fit_and_check(root / 'polarity', 'polarity.pla', pla, [])
    if error:
        failures.append(f'active-low PLA: {error}')
    else:
        pins, _ = assignments((root / 'polarity' / 'polarity.jed').read_text())
        if pins.get('q2') != '15':
            failures.append(f'active-low PLA: pins not kept: {pins}')
        else:
            print('fitter PLA with a numbered node and an active-low register fitted and checked')

    # A latch in a fitter PLA: ql.LH is the gate of the latch ql, whose
    # data is ql.D, next to a D register. The fit is checked once more
    # against the same design as a .tt4 file.
    rows = """.p 4
--11- 1000
-1--- 0100
----1 0010
1---- 0001
"""
    latch_pla = """#AMD TITLE  latch
#AMD DEVICE  LC4032V-75T44C
#AMD PIN   6 clk:43 g:2 a:3 b:4 ql:13 qd:14
.i 5
.o 4
.type f
.ilb  clk g a b ql
.ob   ql.D ql.LH qd.D qd.C
.phase 1111
""" + rows + '.e\n'
    latch_tt4 = """#$ MODULE latch
#$ PINS 6 clk g a b ql qd
.type f
.i 5
.o 4
.ilb clk g a b ql
.ob ql.D ql.LH qd.D qd.C
.phase 1111
""" + rows + '.e\n'
    work = root / 'latch-pla'
    _, error = fit_and_check(work, 'latch.pla', latch_pla, [])
    if not error:
        (work / 'latch.tt4').write_text(latch_tt4)
        check = run([checker, 'latch.tt4', 'latch.jed', '-defaults'], work)
        if check.returncode:
            error = 'lc4k_check of the .tt4 design: ' + (check.stderr or check.stdout).strip()
    if error:
        failures.append(f'latch PLA: {error}')
    else:
        kinds = dict(re.findall(r'^(q[ld])\s+\S+\s+\S+\s+(\S+)\s', (work / 'latch.rpt').read_text(), re.M))
        if kinds.get('ql') not in ('latch', 'L-in') or kinds.get('qd') not in ('D', 'D-in'):
            failures.append(f'latch PLA: storage {kinds}, expected a latch ql and a D register qd')
        else:
            print('fitter PLA with a latch fitted and checked')

    # Registers that share a clock term and a clock enable term, whose
    # inputs every GLB reads anyway: one GLB takes them all, so that its
    # shared clock term serves them, while the outputs that read them stay
    # at their pins in four GLBs.
    nodes = [f'n{k}' for k in range(10)]
    ins = ['gclk', 'a', 'b', 'c', 'e'] + [f'd{k}' for k in range(10)] + [f'x{k}' for k in range(12)]
    ilb = ins + [n + '.Q' for n in nodes]
    functions = []
    for k in range(12):
        functions += [(f'o{k}.D', {f'x{k}': 1, 'a': 1, 'b': 1, 'c': 0, 'e': 0, f'n{k % 10}.Q': 1}),
                      (f'o{k}.C', {'gclk': 0})]
    for k, node in enumerate(nodes):
        functions += [(f'{node}.D', {f'd{k}': 1, 'a': 0}), (f'{node}.C', {'a': 1, 'b': 1}),
                      (f'{node}.CE-', {'c': 1, 'e': 1})]
    rows = [''.join('-' if n not in p else str(p[n]) for n in ilb) + ' ' +
            ''.join('1' if i == j else '0' for i in range(len(functions))) for j, (_, p) in enumerate(functions)]
    outputs = [f'o{k}' for k in range(12)]
    text = '\n'.join([f'#$ PINS {len(ins) + 12} ' + ' '.join(ins + outputs), '#$ NODES 10 ' + ' '.join(nodes),
                      '.type f', f'.i {len(ilb)}', f'.o {len(functions)}', '.ilb ' + ' '.join(ilb),
                      '.ob ' + ' '.join(f for f, _ in functions), '.phase ' + '1' * len(functions),
                      f'.p {len(rows)}', *rows, '.end']) + '\n'
    # Pins of GLBs A-D of the LC4064V TQFP100.
    glb_pins = [['3', '4', '5', '6', '8', '9'], ['14', '15', '16', '17', '19', '20'],
                ['41', '42', '43', '44', '47', '48'], ['64', '65', '66', '67', '69', '70']]
    lines = ['[Device]', 'PartNumber = LC4064V-75T100C;', '', '[Location Assignments]', 'layer = OFF;',
             'gclk = Pin, 53, -, -, -;']
    for k in range(12):
        lines += [f'o{k} = Pin, {glb_pins[k % 4][k // 4 * 2]}, -, -, -;',
                  f'x{k} = Pin, {glb_pins[k % 4][k // 4 * 2 + 1]}, -, -, -;']
    work = root / 'controls'
    work.mkdir(parents=True)
    (work / 'pins.lci').write_text('\n'.join(lines) + '\n')
    (work / 'design.tt4').write_text(text)
    result = run([fitter, 'design.tt4', '-lci', 'pins.lci', '--fitter-reports', '.'], work)
    check = (run([checker, 'design.tt4', 'design.jed', '-lci', 'pins.lci', '-defaults'], work)
             if not result.returncode else result)
    if result.returncode or check.returncode:
        failures.append(f'shared controls: {(result.stderr or check.stderr or check.stdout).strip()}')
    else:
        report = (work / 'design.rpt').read_text()
        glb_of = glbs(report)
        held = {glb_of.get(n) for n in nodes}
        controls = re.search(r'Control terms\s+(\d+) in macrocells, (\d+) shared', report)
        if len(held) != 1 or int(controls.group(1)) + int(controls.group(2)) > 17:
            failures.append(f'shared controls: the registers are in GLBs {sorted(held, key=str)}, '
                            f'{controls.group(0)}')
        else:
            print(f'registers sharing controls in GLB {held.pop()}: {controls.group(0)}')

    # The oscillator and timer of a ZE part, as a cupl source declares them:
    # nodes OSCOUT and TIMEROUT read as clocks, DYNOSCDIS and TIMERRES
    # driven by logic, and the divider as a property.
    pla = """#$ PROPERTY LATTICE TIMER_DIV = 1024
#AMD TITLE  blink
#AMD DEVICE  lc4064ze-tq100
#AMD PIN   4 fast:5 led:3 run:4 stop:6
#AMD NODE  4 DYNOSCDIS:0 OSCOUT:0 TIMEROUT:0 TIMERRES:0
.i 5
.o 6
.type f
.ilb  OSCOUT TIMEROUT led run stop
.ob   DYNOSCDIS TIMERRES fast.T fast.C led.REG led.C
.phase 111111
.p 6
----1 100000
---0- 010000
----- 001000
1---- 000100
--0-- 000010
-1--- 000001
.e
"""
    _, error = fit_and_check(root / 'osc', 'blink.pla', pla, [])
    if error:
        failures.append(f'oscillator PLA: {error}')
    else:
        _, nodes = assignments((root / 'osc' / 'blink.jed').read_text())
        report = (root / 'osc' / 'blink.rpt').read_text()
        if nodes.get('DYNOSCDIS') != ('A', 15) or nodes.get('TIMERRES') != ('D', 15):
            failures.append(f'oscillator PLA: inputs not in the oscillator macrocells: {nodes}')
        elif not re.search(r'^TIMER_DIV +1024$', report, re.M) or 'TIMEROUT to led' not in report:
            failures.append('oscillator PLA: the report lacks the timer')
        else:
            print('fitter PLA with the oscillator and timer of the LC4064ZE fitted and checked')

    # A .tt4 design names the signals of the oscillator in the .lci: here
    # the timer with the largest divider, which rst holds in reset.
    tt4 = """#$ MODULE tick
#$ PINS 2 rst q
#$ NODES 2 tmr tmr_reset
.type f
.i 3
.o 3
.ilb tmr rst q.Q
.ob q.D q.C tmr_reset
.phase 111
.p 3
--0 100
1-- 010
-1- 001
.end
"""
    lci = """[Device]
PartNumber = LC4256ZE-5TN144C;

[Location Assignments]
layer = OFF;
rst = Pin, 130, -, -, -;

[OSCTIMER Assignments]
OSCTIMER = -, tmr_reset, -, tmr, 1048576;
"""
    work = root / 'osc-tt4'
    work.mkdir(parents=True)
    (work / 'tick.lci').write_text(lci)
    _, error = fit_and_check(work / 'fit', 'tick.tt4', tt4, ['-lci', work / 'tick.lci'], ['-lci', work / 'tick.lci'])
    if error:
        failures.append(f'oscillator .tt4: {error}')
    else:
        report = (work / 'fit' / 'tick.rpt').read_text()
        if not re.search(r'^TIMEROUT +F15 +tmr$', report, re.M) or not re.search(
                r'^TIMERRES +F15 +tmr_reset$', report, re.M):
            failures.append('oscillator .tt4: the timer is not in F15')
        else:
            print('.tt4 design with the timer of the LC4256ZE fitted and checked')

    # The device defaults: y is an output only, z an output read back at
    # its pin, a, b, clk and oe inputs; t toggles (t.T = 1) and k loads 1,
    # constant data that an erased term 0 gives through the XOR gate. On
    # the ZE parts the power guard holds every pin but those the design
    # reads, which lc4k_check models; terms nothing reads stay erased.
    defaults = """#$ MODULE defaults
#$ PINS 9 a b clk oe y z t w k
.type f
.i 5
.o 9
.ilb a b clk oe z.PIN
.ob y z z.OE t.T t.C w.D w.C k.D k.C
.phase 111111111
.p 10
11--- 100000000
1---- 010000000
-0--- 010000000
---1- 001000000
----- 000100000
--1-- 000010000
----1 000001000
--1-- 000000100
----- 000000010
--1-- 000000001
.end
"""
    for part in ('LC4032ZE-5TN48C', 'LC4064ZE-7TN100C', 'LC4256ZE-5TN144C', 'LC4064V-75T100C'):
        _, error = fit_and_check(root / 'defaults' / part, 'design.tt4', defaults, ['-dev', part])
        if error:
            failures.append(f'device defaults on {part}: {error}')
        else:
            print(f'device defaults on {part} checked')

    # Input registers: a D register on a block clock whose data is a fixed
    # input pin takes the pad of the pin, in the macrocell of its I/O cell
    # (na from b, one of nd1 and nd2 from e). qc reads its pin inverted,
    # qf has its pin in the other GLB; qa cannot reach its pin from the
    # macrocell of a. -t keeps every register on its product terms; -sh
    # gives the input registers zero hold time.
    inreg = """#AMD TITLE  inreg
#AMD DEVICE  LC4032V-75T44C
#AMD PIN   11 clk:39 a:2 b:3 c:4 e:7 f:8 qa:13 qb:14 qc:15 qe:16 qf:18
#AMD NODE  3 na:0 nd1:0 nd2:0
.i 9
.o 14
.type f
.ilb  clk a b c e f na nd1 nd2
.ob   qa.REG qa.C na.REG na.C qb qc.REG qc.C nd1.REG nd1.C nd2.REG nd2.C qe qf.REG qf.C
.phase 11111111111111
.p 14
-1------- 10000000000000
1-------- 01000000000000
--1------ 00100000000000
1-------- 00010000000000
---1--1-- 00001000000000
---0----- 00000100000000
1-------- 00000010000000
----1---- 00000001000000
1-------- 00000000100000
----1---- 00000000010000
1-------- 00000000001000
-------11 00000000000100
-----1--- 00000000000010
-1------- 00000000000001
.e
"""
    for options, expected in (([], {'na': 'A6', 'nd': 'A8'}), (['-t'], {}), (['-sh'], {'na': 'A6', 'nd': 'A8'})):
        label = 'input registers' + (' with ' + ' '.join(options) if options else '')
        work = root / ('inreg' + ''.join(options))
        _, error = fit_and_check(work, 'inreg.pla', inreg, options)
        if error:
            failures.append(f'{label}: {error}')
            continue
        report = (work / 'inreg.rpt').read_text()
        # nd1 or nd2: the same register.
        found = {re.sub(r'^nd\d$', 'nd', name): cell
                 for name, cell in re.findall(r'^(\S+)\s+-\s+(\S+)\s+D-in\s', report, re.M)}
        if found != expected:
            failures.append(f'{label}: input registers {found}, expected {expected}')
        elif options == ['-sh'] and not re.search(r'^A6 +na +D-in +clk +block +\S+ +0\.00 ', report, re.M):
            failures.append(f'{label}: the hold time of na is not 0')
        else:
            print(f'{label}: fitted and checked, input registers {found or "none"}')

    # Input registers on pins the design leaves free: qa and qb sample a
    # and b, which the fitter places on I/O cells whose macrocells take
    # the registers; the fit takes fewer terms and GLB inputs than one
    # without input registers (-t). s also clocks the latch ql, so it keeps
    # the pin the fitter gives it and qs its product term.
    free_inreg = """#$ MODULE freein
#$ PINS 6 a b s clk y z
#$ NODES 4 qa qb qs ql
.type f
.i 8
.o 11
.ilb a b s clk qa.Q qb.Q qs.Q ql.Q
.ob qa.D qa.C qb.D qb.C qs.D qs.C ql.D ql.LH y z.D z.C
.phase 11111111111
.p 12
1------- 10000000000
---1---- 01010100001
-1------ 00100000000
--1----- 00001000000
1------- 00000010000
--1----- 00000001000
----11-- 00000000100
------1- 00000000100
-------1 00000000100
----1--- 00000000010
-----1-- 00000000010
---1---- 00000000000
.e
"""
    stats = {}
    for options in ([], ['-t']):
        label = 'input registers on free pins' + (' with -t' if options else '')
        work = root / ('freein' + ''.join(options))
        _, error = fit_and_check(work, 'freein.tt4', free_inreg, ['-dev', 'LC4064V-75T100C', *options])
        if error:
            failures.append(f'{label}: {error}')
            continue
        report = (work / 'freein.rpt').read_text()
        found = sorted(re.findall(r'^(\S+)\s+-\s+\S+\s+D-in\s', report, re.M))
        stats[bool(options)] = [int(re.search(pattern, report, re.M).group(1))
                                for pattern in (r'^Logic terms +(\d+)', r'^GLB inputs +(\d+)')]
        if found != ([] if options else ['qa', 'qb']):
            failures.append(f'{label}: input registers {found}')
        else:
            print(f'{label}: fitted and checked, input registers {found or "none"}, terms and GLB inputs '
                  f'{stats[bool(options)]}')
    if len(stats) == 2 and not all(a < b for a, b in zip(stats[False], stats[True])):
        failures.append(f'input registers on free pins: terms and GLB inputs {stats[False]}, with -t {stats[True]}')

    # Input registers of every kind: a T register, a latch, a register
    # with a clock enable, one with a product term clock and one with a
    # reset of its own take the pads of their fixed pins (a to f, the I/O
    # cells A5 to A9) in the macrocells of those I/O cells.
    kinds = """#$ MODULE kinds
#$ PINS 12 clk a b c d f e qt ql qe qp qr
.type f
.i 7
.o 12
.ilb clk a b c d f e
.ob qt.T qt.C ql.D ql.LH qe.D qe.C qe.CE qp.D qp.C qr.D qr.C qr.AR
.phase 111111111111
.p 8
-1----- 100000000000
1------ 010101000010
--1---- 001000000000
---1--- 000010000000
------1 000000100001
----1-- 000000010000
1-----1 000000001000
-----1- 000000000100
.e
"""
    kinds_lci = """[Device]
PartNumber = LC4032V-75T44C;

[Location Assignments]
clk = pin, 39, -, -, -;
a = pin, 2, -, -, -;
b = pin, 3, -, -, -;
c = pin, 4, -, -, -;
d = pin, 7, -, -, -;
f = pin, 8, -, -, -;
"""
    work = root / 'inreg-kinds'
    work.mkdir(parents=True)
    (work / 'kinds.lci').write_text(kinds_lci)
    _, error = fit_and_check(work / 'fit', 'kinds.tt4', kinds, ['-lci', work / 'kinds.lci'],
                             ['-lci', work / 'kinds.lci'])
    if error:
        failures.append(f'input registers of every kind: {error}')
    else:
        report = (work / 'fit' / 'kinds.rpt').read_text()
        found = {name: (cell, kind)
                 for name, cell, kind in re.findall(r'^(q\w)\s+\S+\s+(\S+)\s+([DTL]-in)\s', report, re.M)}
        expected = {'qt': ('A5', 'T-in'), 'ql': ('A6', 'L-in'), 'qe': ('A7', 'D-in'), 'qp': ('A8', 'D-in'),
                    'qr': ('A9', 'D-in')}
        if found != expected:
            failures.append(f'input registers of every kind: {found}, expected {expected}')
        else:
            print('input registers of every kind: fitted and checked')

    # I/O banks: the outputs of a bank share its supply. Two outputs of
    # LVCMOS 3.3 V and two of LVCMOS 2.5 V take the two banks of the
    # LC4032 (GLB A has the I/O cells of bank 0, GLB B those of bank 1);
    # an open-drain output and inputs of any standard go anywhere.
    banks = """#$ MODULE banks
#$ PINS 7 x y a b c d e
.type f
.i 2
.o 5
.ilb x y
.ob a b c d e
.phase 11111
.p 3
11 10101
1- 01010
-1 00001
.e
"""
    banks_lci = """[Device]
PartNumber = LC4032V-75T44C;

[IO Types]
a = LVCMOS33, pin, -, -;
b = LVTTL, pin, -, -;
c = LVCMOS25, pin, -, -;
d = LVCMOS25, pin, -, -;
e = LVCMOS33_OD, pin, -, -;
x = LVCMOS18, pin, -, -;
"""
    work = root / 'banks'
    work.mkdir(parents=True)
    (work / 'banks.lci').write_text(banks_lci)
    _, error = fit_and_check(work / 'fit', 'banks.tt4', banks, ['-lci', work / 'banks.lci'],
                             ['-lci', work / 'banks.lci'])
    if error:
        failures.append(f'I/O banks: {error}')
    else:
        report = (work / 'fit' / 'banks.rpt').read_text()
        glb = {name: cell[0] for name, cell in re.findall(r'^([a-e])\s+\d+\s+([AB]\d+)\s', report, re.M)}
        if len(glb) != 5 or glb['a'] != glb['b'] or glb['c'] != glb['d'] or glb['a'] == glb['c']:
            failures.append(f'I/O banks: outputs in GLBs {glb}')
        else:
            print(f'I/O banks: 3.3 V outputs in GLB {glb["a"]}, 2.5 V outputs in GLB {glb["c"]}')
    # The same with a and c fixed to pins of one bank, and with a third
    # supply (LVCMOS 1.8 V, the default, for b).
    one_bank = banks_lci + """
[Location Assignments]
a = pin, 2, -, -, -;
c = pin, 3, -, -, -;
"""
    three = banks_lci.replace('b = LVTTL, pin, -, -;\n', '')
    for label, lci, expected in (('outputs of two supplies in one bank', one_bank, 'needs an I/O supply of'),
                                 ('three supplies for two banks', three, '3 I/O supplies')):
        work = root / 'banks-reject' / label.replace(' ', '_')
        work.mkdir(parents=True)
        (work / 'banks.tt4').write_text(banks)
        (work / 'banks.lci').write_text(lci)
        result = run([fitter, 'banks.tt4', '-lci', 'banks.lci'], work)
        if result.returncode == 0 or (work / 'banks.jed').exists():
            failures.append(f'{label}: fitted')
        elif expected not in result.stderr:
            failures.append(f'{label}: expected "{expected}" in: {result.stderr.strip()}')
        else:
            print(f'{label}: rejected ({result.stderr.strip()})')

    # Designs that cannot fit: no map, an error.
    too_many = Design(random.Random(1), 4, 40, 0, {}).build().tt4()
    rejects = [
        ('too many outputs', too_many, ['-dev', 'LC4032V-75T44C'], 'macrocells', 'design.tt4'),
        ('unknown package', too_many, ['-dev', 'LC4032V-75T999C'], 'package', 'design.tt4'),
        ('oscillator of a part without one', pla.replace('lc4064ze-tq100', 'LC4064V-75T100C'), [], 'no oscillator',
         'design.pla'),
        ('oscillator output with logic', pla.replace('.ob   DYNOSCDIS', '.ob   OSCOUT'), [], 'OSCOUT',
         'design.pla'),
    ]
    for label, text, options, expected, name in rejects:
        work = root / 'reject' / label.replace(' ', '_')
        work.mkdir(parents=True)
        (work / name).write_text(text)
        result = run([fitter, name, *options], work)
        if result.returncode == 0 or (work / 'design.jed').exists():
            failures.append(f'{label}: fitted')
        elif expected.lower() not in result.stderr.lower():
            failures.append(f'{label}: expected "{expected}" in: {result.stderr.strip()}')
        else:
            print(f'{label}: rejected ({result.stderr.strip()})')

if failures:
    print('\n'.join(failures), file=sys.stderr)
    sys.exit(1)
