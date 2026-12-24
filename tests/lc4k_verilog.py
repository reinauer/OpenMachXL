#!/usr/bin/env python3
"""Simulate the Verilog netlists machfitr writes for ispMACH 4000 fits.

lc4k_verilog.py MACHFITR CELLS

CELLS is lc4k_cells.v. The script needs Icarus Verilog (iverilog and vvp);
without it the test is skipped.

- A small design fitted to an LC4064V-10: with its SDF file the netlist
  must show the delays the fit report gives for tPD, tCO and tR, and the
  tPD of its combinatorial output on the 5-PT fast path and through its
  macrocell.
- The oscillator and timer of an LC4064ZE: the registers they clock
  must toggle at their rates, with the delay the fit report gives from
  the oscillator, and stop with the oscillator.
- An input register: its setup and hold times in the netlist must be
  those of the fit report.
- Generated designs (combinatorial logic and nodes, D and T registers,
  latches, XOR halves, block and product term clocks, clock enables,
  resets and presets, output enables) fitted to several parts: the
  netlist, without and with its SDF file, must give the outputs of a
  model of the design written from its equations, after every change of
  the inputs. The inputs change in groups, so that product term clocks
  and asynchronous controls see no glitches: the data inputs together,
  each clock and control input alone.
"""
from pathlib import Path
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile

fitter, cells = (Path(p).resolve() for p in sys.argv[1:3])
iverilog, vvp = shutil.which('iverilog'), shutil.which('vvp')
if not iverilog or not vvp:
    print('iverilog or vvp not found: skipped')
    sys.exit(77)

failures = []


def fail(message):
    failures.append(message)
    print('FAIL', message)


def run(args, cwd):
    return subprocess.run([str(a) for a in args], cwd=cwd, capture_output=True, text=True, timeout=600)


def simulate(work, testbench, sources, defines=()):
    (work / 'tb.v').write_text(testbench)
    build = run([iverilog, '-g2012', '-gspecify', *[f'-D{d}' for d in defines], '-o', 'sim', 'tb.v', *sources, cells],
                work)
    if build.returncode:
        return None, build.stderr
    result = run([vvp, '-n', 'sim'], work)
    return result.stdout, result.stderr


DATA = [f'i{k}' for k in range(6)]
CONTROLS = ['clk', 'clk2', 'en', 'rst', 'rst2']


class Design:
    def __init__(self, rng, outputs, nodes):
        self.rng = rng
        self.outputs = [f'o{k}' for k in range(outputs)]
        self.nodes = [f'n{k}' for k in range(nodes)]
        self.logic = self.nodes + self.outputs
        self.kind = {n: rng.choices(['comb', 'D', 'T', 'L', 'X', 'DX'], [30, 30, 15, 8, 10, 7])[0]
                     for n in self.logic}
        self.functions = []  # (label, cover, inverted)

    def nets(self, name):
        """The nets a function of `name` may read: no loops without a
        register. A latch reads inputs and registers only."""
        index = self.logic.index(name)
        nets = list(DATA)
        for k, other in enumerate(self.logic):
            if self.kind[name] == 'L' and self.kind[other] in ('comb', 'X', 'L'):
                continue
            if self.kind[other] in ('comb', 'X'):
                if k < index:
                    nets.append(other)
            else:
                nets.append(other + '.Q')
        return nets

    def cover(self, nets, terms, width):
        return [{n: self.rng.random() < 0.6 for n in self.rng.sample(nets, min(len(nets), self.rng.randint(1, width)))}
                for _ in range(terms)]

    def build(self):
        rng = self.rng
        # Some wide sums: steering and SuperWIDE.
        wide = set(rng.sample(self.logic, rng.randint(0, 2)))
        for name in self.logic:
            kind = self.kind[name]
            nets = self.nets(name)
            terms = rng.choice([12, 20, 30, 45]) if name in wide else rng.randint(1, 6)
            storage = '' if kind in ('comb', 'X') else '.D' if kind in ('D', 'DX', 'L') else '.T'
            if kind in ('X', 'DX'):
                self.functions.append((f'{name}{storage}.X1', self.cover(nets, max(1, terms - 2), 3), False))
                self.functions.append((f'{name}{storage}.X2', self.cover(nets, 1, 3), False))
            else:
                self.functions.append((f'{name}{storage}', self.cover(nets, terms, 4),
                                       kind in ('comb', 'D') and rng.random() < 0.2))
            if kind not in ('comb', 'X'):
                clock = rng.choice([[{'clk': True}], [{'clk': True}], [{'clk': False}], [{'clk2': True}],
                                    [{'clk': True, 'en': True}], [{'clk2': True, 'en': False}]])
                self.functions.append((f'{name}.LH' if kind == 'L' else f'{name}.C', clock, False))
                if kind != 'L' and rng.random() < 0.3:
                    self.functions.append((f'{name}.CE', self.cover(DATA, 1, 2), rng.random() < 0.3))
                choice = rng.random()
                if choice < 0.3:
                    self.functions.append((f'{name}.AR', [{'rst': True}], False))
                elif choice < 0.45:
                    self.functions.append((f'{name}.AP', [{'rst2': True}], False))
                elif choice < 0.55:
                    self.functions.append((f'{name}.AR', [{'rst': True, 'rst2': False}], False))
            if name in self.outputs and rng.random() < 0.3:
                enable = rng.choice([[{'en': True}], [{'en': False}], [{'en': True, 'i0': True}],
                                     self.cover(DATA, 1, 2)])
                self.functions.append((f'{name}.OE', enable, False))
        return self

    def tt4(self):
        inputs = sorted({n for _, cover, _ in self.functions for p in cover for n in p})
        pins = DATA + CONTROLS + self.outputs
        rows = []
        for column, (_, cover, _) in enumerate(self.functions):
            for product in cover:
                row = ''.join('-' if n not in product else '1' if product[n] else '0' for n in inputs)
                rows.append(row + ' ' + ''.join('1' if k == column else '0' for k in range(len(self.functions))))
        lines = ['#$ MODULE generated', f'#$ PINS {len(pins)} ' + ' '.join(pins),
                 f'#$ NODES {len(self.nodes)} ' + ' '.join(self.nodes), '.type f', f'.i {len(inputs)}',
                 f'.o {len(self.functions)}', '.ilb ' + ' '.join(inputs),
                 '.ob ' + ' '.join(label + ('-' if inv else '') for label, _, inv in self.functions),
                 '.phase ' + '1' * len(self.functions), f'.p {len(rows)}', *rows, '.end']
        return '\n'.join(lines) + '\n'

    def model(self):
        """A Verilog model of the design from its equations."""
        enabled = {label[:-3] for label, _, _ in self.functions if label.endswith('.OE')}

        def net(n):
            # An output with an enable is read at its pin, which is pulled
            # up while nothing drives it.
            if n in enabled:
                return n + '_pin'
            return n.replace('.Q', '_q') if n.endswith('.Q') else n + '_v' if n in self.kind else n

        def expr(cover, inverted=False):
            terms = [' & '.join(('' if v else '~') + net(n) for n, v in p.items()) or "1'b1" for p in cover]
            body = ' | '.join(f'({t})' for t in terms) if terms else "1'b0"
            return f'~({body})' if inverted else f'({body})'
        f = {label: (cover, inv) for label, cover, inv in self.functions}
        ports = DATA + CONTROLS + self.outputs
        lines = ['module model (' + ', '.join(ports) + ');',
                 '    input ' + ', '.join(DATA + CONTROLS) + ';',
                 '    output ' + ', '.join(self.outputs) + ';']
        lines += [f"    wire {n}_pin = {n} === 1'bz ? 1'b1 : {n};" for n in sorted(enabled)]
        for name in self.logic:
            if self.kind[name] not in ('comb', 'X'):
                init = 1 if name + '.AP' in f and name + '.AR' not in f else 0
                lines.append(f"    reg {name}_q = 1'b{init};")
        for name in self.logic:
            kind = self.kind[name]
            if kind in ('comb', 'X'):
                value = (f'{expr(*f[name + ".X1"])} ^ {expr(*f[name + ".X2"])}' if kind == 'X' else expr(*f[name]))
                lines.append(f'    wire {name}_v = {value};')
                continue
            storage = '.T' if kind == 'T' else '.D'
            data = (f'{expr(*f[name + storage + ".X1"])} ^ {expr(*f[name + storage + ".X2"])}' if kind == 'DX'
                    else expr(*f[name + storage]))
            reset = expr(*f[name + '.AR']) if name + '.AR' in f else "1'b0"
            preset = expr(*f[name + '.AP']) if name + '.AP' in f else "1'b0"
            enable = expr(*f[name + '.CE']) if name + '.CE' in f else "1'b1"
            clock = expr(*f[name + ('.LH' if kind == 'L' else '.C')])
            lines += [f'    wire {name}_d = {data};', f'    wire {name}_c = {clock};',
                      f'    wire {name}_r = {reset};', f'    wire {name}_s = {preset};',
                      f'    wire {name}_e = {enable};']
            if kind == 'L':
                lines.append(f'    always @* if ({name}_r) {name}_q = 0; else if ({name}_s) {name}_q = 1; '
                             f'else if ({name}_c) {name}_q = {name}_d;')
            else:
                update = f'{name}_q ^ {name}_d' if kind == 'T' else f'{name}_d'
                lines.append(f'    always @(posedge {name}_c or posedge {name}_r or posedge {name}_s) '
                             f'if ({name}_r) {name}_q <= 0; else if ({name}_s) {name}_q <= 1; '
                             f'else if ({name}_e) {name}_q <= {update};')
            lines.append(f'    wire {name}_v = {name}_q;')
        for name in self.outputs:
            enable = expr(*f[name + '.OE']) if name + '.OE' in f else "1'b1"
            lines.append(f"    assign {name} = {enable} ? {name}_v : 1'bz;")
        lines.append('endmodule')
        return '\n'.join(lines) + '\n'


def testbench(design, ports, sdf, seed, steps):
    """A testbench for the netlist with these ports and the model."""
    ins, outs = DATA + CONTROLS, design.outputs
    connect = ', '.join(f'.{p}({p})' for p in ins)
    used = ', '.join(f'.{p}({p})' for p in ins if p in ports)
    lines = ['`timescale 1ns/1ps', 'module tb;', '    reg ' + ', '.join(f'{p} = 0' for p in ins) + ';',
             '    wire ' + ', '.join(f'{o}_n, {o}_m' for o in outs) + ';',
             f'    gen dut ({used}, ' + ', '.join(f'.{o}({o}_n)' for o in outs) + ');',
             f'    model golden ({connect}, ' + ', '.join(f'.{o}({o}_m)' for o in outs) + ');']
    if sdf:
        lines.append('    initial $sdf_annotate("gen.sdo", dut);')
    lines += ['    integer step, group, errors = 0, seed = %d;' % seed, '    task check; begin']
    for o in outs:
        lines.append(f'        if ({o}_n !== {o}_m) begin errors = errors + 1; '
                     f'$display("MISMATCH %0t {o} %b model %b", $time, {o}_n, {o}_m); end')
    lines += ['    end endtask', '    initial begin', '        #500 check;',
              f'        for (step = 0; step < {steps}; step = step + 1) begin',
              '            group = $unsigned($random(seed)) % 8;',
              '            case (group)',
              '                0, 1, 2: {' + ', '.join(DATA) + '} = $random(seed);',
              '                3, 4: clk = ~clk;', '                5: clk2 = ~clk2;', '                6: en = ~en;',
              '                7: if ($unsigned($random(seed)) % 2) rst = ~rst; else rst2 = ~rst2;',
              '            endcase', '            #500 check;', '        end',
              '        $display("DONE %0d", errors);', '        $finish;', '    end', 'endmodule']
    return '\n'.join(lines) + '\n'


DELAY_DESIGN = """#$ MODULE design
#$ PINS 10 a b d clk r1 g y q c z
.type f
.i 8
.o 9
.ilb a b d clk r1 c.Q q.Q g
.ob y q.D q.C q.AR c.D c.C c.AR z z.OE
.phase 111111111
.p 9
11------ 100000000
--1----- 010000000
---1---- 001000000
----1--- 000100000
-----0-- 000010000
---1---- 000001000
----1--- 000000100
1------- 000000010
-------1 000000001
.end
"""


def check_delays(root):
    """The delays of a small design against its report."""
    work = root / 'delays'
    work.mkdir()
    (work / 'design.tt4').write_text(DELAY_DESIGN)
    result = run([fitter, 'design.tt4', '-dev', 'LC4064V-10T100I', '--fitter-reports', '.', '-str', 'Verilog_sim',
                  'sdf'], work)
    if result.returncode or not (work / 'design.vo').exists() or not (work / 'design.sdo').exists():
        fail(f'delays: {result.stderr.strip()}')
        return
    report = (work / 'design.rpt').read_text()
    rows = {line.split()[1]: line.split() for line in report.split('\nOutputs\n')[1].split('\n\n')[0].splitlines()[1:]}
    out, err = simulate(work, """`timescale 1ns/1ps
module tb;
    reg a = 0, b = 1, d = 0, clk = 0, r1 = 0, g = 0;
    wire y, q, c, z;
    \\design  dut (.a(a), .b(b), .d(d), .clk(clk), .r1(r1), .g(g), .y(y), .q(q), .c(c), .z(z));
    initial $sdf_annotate("design.sdo", dut);
    realtime t0;
    initial begin
        #100 t0 = $realtime; a = 1; @(y) $display("tPD %0.2f", $realtime - t0);
        #100 d = 1; #100 t0 = $realtime; clk = 1; @(q) $display("tCO %0.2f", $realtime - t0);
        #100 clk = 0; #100 t0 = $realtime; r1 = 1; @(q) $display("tR %0.2f", $realtime - t0);
        #100 t0 = $realtime; g = 1; @(z) $display("tOE %0.2f", $realtime - t0);
        #100 t0 = $realtime; g = 0; @(z) $display("tOD %0.2f", $realtime - t0);
        #100 $finish;
    end
endmodule
""", ['design.vo'])
    got = dict(re.findall(r'^(t\w+) (\S+)$', out or '', re.M))
    want = {'tPD': rows['y'][5], 'tCO': rows['q'][7], 'tR': rows['q'][9], 'tOE': rows['z'][11],
            'tOD': rows['z'][12]}
    if got != want:
        fail(f'delays: simulated {got}, reported {want} {err if out is None else ""}')
    else:
        print('delays of the netlist: ' + ', '.join(f'{k} {v} ns' for k, v in want.items()))
    # The setup time of register q at its pins: d changing that long before
    # the clock edge meets it, 10 ps later violates it.
    registers = report.split('\nRegisters\n')[1].split('\n\n')[0].splitlines()[1:]
    cell, setup = next((line.split()[0], float(line.split()[5])) for line in registers if line.split()[1] == 'q')
    for margin, violations in ((setup, 0), (setup - 0.01, 1)):
        out, err = simulate(work, f"""`timescale 1ns/1ps
module tb;
    reg a = 0, b = 1, d = 0, clk = 0, r1 = 0, g = 0;
    wire y, q, c, z;
    \\design  dut (.a(a), .b(b), .d(d), .clk(clk), .r1(r1), .g(g), .y(y), .q(q), .c(c), .z(z));
    initial $sdf_annotate("design.sdo", dut);
    initial begin
        #100 d = 1;
        #{margin:.2f} clk = 1;
        #100 $finish;
    end
endmodule
""", ['design.vo'], ['FUSECRAFT_TIMING_CHECKS'])
        found = [v for v in re.findall(r'^FUSECRAFT_TIMING_VIOLATION\t\d+\t(\S+)\tsetup\td\t', out or '', re.M)
                 if f'.{cell}$reg.' in v]
        if out is None or len(found) != violations:
            fail(f'setup check with d {margin:.2f} ns before the clock: {len(found)} violations, '
                 f'expected {violations}\n{out or err}')
    print(f'setup check of q at {setup:.2f} ns')


def check_fast_path(root):
    """y = a * b on the 5-PT fast path and through its macrocell: the
    simulated tPD against the report."""
    for name, constraint, path in (('fast', 'FORCED', '5-PT'), ('macrocell', 'NONE', None)):
        work = root / f'fast-{name}'
        work.mkdir()
        (work / 'design.tt4').write_text(DELAY_DESIGN)
        (work / 'design.lci').write_text(f'[Fast Bypass]\n{constraint} = y;\n')
        result = run([fitter, 'design.tt4', '-dev', 'LC4064V-10T100I', '-lci', 'design.lci', '--fitter-reports', '.',
                      '-str', 'Verilog_sim', 'sdf'], work)
        if result.returncode:
            fail(f'fast path ({name}): {result.stderr.strip()}')
            continue
        report = (work / 'design.rpt').read_text()
        y = next(line.split() for line in report.split('\nOutputs\n')[1].splitlines() if line.split()[1:2] == ['y'])
        if (y[4] == '5-PT') != (path is not None):
            fail(f'fast path ({name}): y takes the path {y[4]}')
        out, err = simulate(work, """`timescale 1ns/1ps
module tb;
    reg a = 0, b = 1, d = 0, clk = 0, r1 = 0, g = 0;
    wire y, q, c, z;
    \\design  dut (.a(a), .b(b), .d(d), .clk(clk), .r1(r1), .g(g), .y(y), .q(q), .c(c), .z(z));
    initial $sdf_annotate("design.sdo", dut);
    realtime t0;
    initial begin
        #100 t0 = $realtime; a = 1; @(y) $display("tPD %0.2f", $realtime - t0);
        #100 t0 = $realtime; b = 0; @(y) $display("tPD %0.2f", $realtime - t0);
        #100 $finish;
    end
endmodule
""", ['design.vo'])
        got = re.findall(r'^tPD (\S+)$', out or '', re.M)
        if got != [y[5], y[5]]:
            fail(f'fast path ({name}): simulated tPD {got}, reported {y[5]} {err if out is None else ""}')
        else:
            print(f'tPD of y {"on the fast path" if path else "through its macrocell"}: {y[5]} ns')
def check_oscillator(root):
    """A register on OSCOUT and one on TIMEROUT, with TIMER_DIV 128."""
    work = root / 'oscillator'
    work.mkdir()
    (work / 'blink.pla').write_text("""#$ PROPERTY LATTICE TIMER_DIV = 128
#AMD TITLE  blink
#AMD DEVICE  LC4064ZE-4TN100C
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
""")
    result = run([fitter, 'blink.pla', '--fitter-reports', '.', '-str', 'Verilog_sim', 'sdf'], work)
    if result.returncode or not (work / 'blink.vo').exists():
        fail(f'oscillator: {result.stderr.strip()}')
        return
    report = (work / 'blink.rpt').read_text()
    rows = {line.split()[1]: line.split() for line in report.split('\nOutputs\n')[1].split('\n\n')[0].splitlines()[1:]}
    # The oscillator runs from the start: 403 rising edges of OSCOUT in
    # 80.6 us, 202 of fast. The timer, held in reset until run rises
    # after 3 cycles, counts from the fifth rising edge; TIMEROUT rises
    # after 64, 192 and 320 more, and led toggles each time. Then
    # nothing changes while the oscillator stops.
    out, err = simulate(work, """`timescale 1ns/1ps
module tb;
    reg run = 0, stop = 0;
    wire led, fast;
    blink dut (.run(run), .stop(stop), .led(led), .fast(fast));
    initial $sdf_annotate("blink.sdo", dut);
    integer edges = 0, toggles = 0;
    realtime t0 = 0;
    always @(posedge dut.OSCTIMER.osc) t0 = $realtime;
    always @(posedge fast) begin
        edges = edges + 1;
        if (edges == 10) $display("tCO %0.2f", $realtime - t0);
    end
    always @(led) if ($realtime > 1000) toggles = toggles + 1;
    initial begin
        #(200 * 3) run = 1;
        #(200 * 400) $display("running %0d %0d", edges, toggles);
        stop = 1;
        #(200 * 400) $display("stopped %0d %0d", edges, toggles);
        $finish;
    end
endmodule
""", ['blink.vo'])
    got = re.findall(r'^(\w+) (\S+)(?: (\S+))?$', out or '', re.M)
    want = [('tCO', rows['fast'][7], ''), ('running', '202', '3'), ('stopped', '202', '3')]
    if got != want:
        fail(f'oscillator: simulated {got}, expected {want} {err if out is None else ""}')
    else:
        print(f'oscillator and timer in the netlist: tCO of fast {rows["fast"][7]} ns from OSCOUT')


def check_input_register(root):
    """The setup and hold times of an input register against the report."""
    work = root / 'inreg'
    work.mkdir()
    (work / 'sample.pla').write_text("""#AMD TITLE  sample
#AMD DEVICE  LC4032V-75T44C
#AMD PIN   4 clk:39 b:3 c:4 qb:14
#AMD NODE  1 na:0
.i 4
.o 3
.type f
.ilb  clk b c na
.ob   na.REG na.C qb
.phase 111
.p 3
-1-- 100
1--- 010
--11 001
.e
""")
    result = run([fitter, 'sample.pla', '--fitter-reports', '.', '-str', 'Verilog_sim', 'sdf'], work)
    if result.returncode or not (work / 'sample.vo').exists():
        fail(f'input register: {result.stderr.strip()}')
        return
    report = (work / 'sample.rpt').read_text()
    registers = report.split('\nRegisters\n')[1].split('\n\n')[0].splitlines()[1:]
    row = next((line.split() for line in registers if line.split()[1] == 'na'), None)
    if not row or row[2] != 'D-in':
        fail(f'input register: na is not one: {row}')
        return
    cell, setup, hold = row[0], float(row[5]), float(row[6])
    # b changes `before` ns before the rising clock edge and back `after`
    # ns after it.
    for before, after, check, violations in ((setup, 50, 'setup', 0), (setup - 0.01, 50, 'setup', 1),
                                             (50, hold, 'hold', 0), (50, hold - 0.01, 'hold', 1)):
        out, err = simulate(work, f"""`timescale 1ns/1ps
module tb;
    reg b = 0, c = 1, clk = 0;
    wire qb;
    sample dut (.b(b), .c(c), .clk(clk), .qb(qb));
    initial $sdf_annotate("sample.sdo", dut);
    initial begin
        #100 b = 1;
        #{before:.2f} clk = 1;
        #{after:.2f} b = 0;
        #100 $finish;
    end
endmodule
""", ['sample.vo'], ['FUSECRAFT_TIMING_CHECKS'])
        found = [v for v in re.findall(rf'^FUSECRAFT_TIMING_VIOLATION\t\d+\t(\S+)\t{check}\td\t', out or '', re.M)
                 if f'.{cell}$reg' in v]
        if out is None or len(found) != violations:
            fail(f'input register {check} check at {before:.2f}/{after:.2f} ns: {len(found)} violations, '
                 f'expected {violations}\n{out or err}')
    print(f'input register {cell}: setup {setup:.2f} ns, hold {hold:.2f} ns')


def check_designs(root):
    rng = random.Random(4064)
    parts = ['LC4032V-75T44C', 'LC4064ZE-7TN100C', 'LC4128V-75T100C', 'LC4256ZC-75T100C']
    simulated = violations = 0
    for index in range(16):
        part = parts[index % len(parts)]
        design = Design(rng, rng.randint(3, 8), rng.randint(2, 8)).build()
        work = root / f'case{index}'
        work.mkdir()
        (work / 'gen.tt4').write_text(design.tt4())
        (work / 'model.v').write_text(design.model())
        result = run([fitter, 'gen.tt4', '-dev', part, '-str', 'timing_netlist', 'ON'], work)
        if result.returncode:
            fail(f'case {index} ({part}): {result.stderr.strip()}')
            continue
        ports = set(re.search(r'module gen \((.*?)\);', (work / 'gen.vo').read_text()).group(1).split(', '))
        for sdf in (False, True):
            # With the delays also the setup and hold checks, which report
            # without changing the state. A register with a product term
            # clock can see a real hold violation: its clock comes later
            # than the data from a register with the block clock of the
            # same pin.
            out, err = simulate(work, testbench(design, ports, sdf, index + 1, 400), ['gen.vo', 'model.v'],
                                ['FUSECRAFT_TIMING_CHECKS'] if sdf else [])
            done = re.search(r'^DONE (\d+)$', out or '', re.M)
            violations += len(re.findall(r'^FUSECRAFT_TIMING_VIOLATION\t', out or '', re.M))
            if not done or done.group(1) != '0':
                mismatches = '\n'.join((out or '').splitlines()[:5])
                errors = '\n'.join(l for l in err.splitlines() if 'not supported' not in l)
                fail(f'case {index} ({part}, {"SDF" if sdf else "no SDF"}): {mismatches or errors[:500]}')
                break
        else:
            simulated += 1
    print(f'{simulated} generated designs match their models without and with their SDF files '
          f'({violations} setup or hold violations reported)')


with tempfile.TemporaryDirectory() as directory:
    # LC4K_VERILOG_KEEP=DIR keeps the designs, netlists and testbenches.
    root = Path(os.environ.get('LC4K_VERILOG_KEEP') or directory)
    check_delays(root)
    check_fast_path(root)
    check_oscillator(root)
    check_input_register(root)
    check_designs(root)

if failures:
    print(f'{len(failures)} failures')
    sys.exit(1)
print('all checks passed')
