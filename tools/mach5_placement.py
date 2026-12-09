#!/usr/bin/env python3
"""Write the logic and the placement that a MACH 5 JEDEC file holds.

usage: mach5_placement.py FILE.JED... [-o DIRECTORY]

For NAME.JED the script writes NAME.pla and NAME.plc, beside the JEDEC file
or into DIRECTORY. The JEDEC file must name its part in a `NOTE DEVICE AMD`
note and its signals in `NOTE PINS` and `NOTE NODES` notes, as the files of
DesignDirect's fitter do. The device tables are the ones the native code is
built from (src/device_mach5_*.inc).

NAME.pla is the logic as the fuses hold it, in the PLA form that `machfitr`
reads: every macrocell that the file uses with its product terms in the
order of their rows, its register or latch, clock, clock enable, set or
reset, output enable and polarity. It is the fitted logic, not the source:
terms that the fitter's optimizer merged or split stay as they were fitted,
and a signal that the fitter made has the fitter's name.

NAME.plc states every choice of the fit, one record a line; `machfitr
NAME.pla +p NAME.plc` writes the JEDEC file again from the two files. The
README describes the records. Records whose first word begins with `Fill`
describe what the fitter left in resources that no logic uses.

Where the native fitter fills unused resources by the rules of DesignDirect's
fitter, the placement has no record. The script applies the same rules and
warns of every fuse that the file holds otherwise; `machfitr` then writes
that fuse as the rules give it, not as the file has it.

The script refuses a file that holds something the records cannot state.
"""
import argparse
import functools
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from generate_mach5_tables import ball_names
from jedec import parse

BLOCK_FUSES = 5069
MACROCELL_WORDS, BLOCK_WORD = 4864, 5056
CONTROLS = ('OE0', 'OE1', 'RI0', 'RI1', 'RI2', 'CK0', 'CK1', 'CK2', 'CK3')
FIRST_CONTROL_ROW, FIRST_CLUSTER_ROW = 3, 12
LOCAL, NONE = 7, 3      # level-1 select of the local feedback; select of no line
UNSTEERED = 7           # steering field of a cluster that nothing steered
# Power level of each code of the two power fuses of a block. M5 parts on the dies with fewer than
# five segments exchange the two middle codes.
POWER = ('Low', 'MedLow', 'MedHigh', 'High')
EXCHANGED = ('Low', 'MedHigh', 'MedLow', 'High')


class Untranslatable(ValueError):
    """The file holds something that the PLA and the placement cannot state."""


@functools.lru_cache(maxsize=None)
def table(name):
    """A generated table of the native code as nested lists."""
    text = re.sub(r'//[^\n]*', '', (ROOT / 'src' / name).read_text())
    text = re.sub(r'Mach5Family::(\w+)', r'"\1"', text)
    text = re.sub(r"'(\w)'", r'"\1"', text).replace('{', '[').replace('}', ']')
    return json.loads('[' + re.sub(r',(\s*\])', r'\1', text + ']'))


def block_name(block):
    return f'{block // 4}{"ABCD"[block % 4]}'


def steering_clusters(cell):
    """First and last cluster that a macrocell of a block can take."""
    first = cell - (3 if cell % 8 < 4 else 4)
    return max(first, 0), min(first + 7, 15)


class Device:
    """The tables of an ordering part number such as M5-128/68-10YC."""

    def __init__(self, part):
        match = re.fullmatch(r'(M5(?:A|LV)?-\d+/\d+)-\d+([A-Z])[CI]', part)
        row = match and next((row for row in table('device_mach5_parts.inc')
                              if row[1] == match[1] and row[2] == match[2]), None)
        if not row:
            raise Untranslatable(f'{part} is not a MACH 5 part number')
        self.part, self.family, self.name = part, row[0], row[4]
        package = next(p for p in table('device_mach5_packages.inc') if p[0] == self.name)
        level1, level2, dies = table('device_mach5_tables.inc')
        die = next(d for d in dies if d[0] == package[1])
        self.segments, self.lines = die[1], die[2]
        self.blocks = 4 * self.segments
        self.clock_segments = die[3]
        self.clock_lines = [die[4][3 * k:3 * k + 3] for k in range(4)]
        self.level1 = [[level1[7 * (32 * b + i):7 * (32 * b + i) + 7] for i in range(32)] for b in range(4)]
        self.level2 = [[level2[3 * (32 * b + e):3 * (32 * b + e) + 3] for e in range(32)] for b in range(4)]
        self.level3 = [[die[5][3 * (self.lines * s + g):3 * (self.lines * s + g) + 3] for g in range(self.lines)]
                       for s in range(self.segments)]
        names = ball_names(package[2]) if package[3] else [str(n + 1) for n in range(package[2])]
        # Pin name of each pad [16 * block + pad], None where the package has none.
        self.pad_pins = [names[pin - 1] if pin else None for pin in package[4]]
        self.pads = {pin: divmod(index, 16) for index, pin in enumerate(self.pad_pins) if pin}
        self.clock_pins = [names[pin - 1] for pin in package[5]]
        self.fuses = self.blocks * BLOCK_FUSES + 8 + 3 * self.segments * self.lines
        self.electrical = 18 * self.blocks + (2 if self.family == 'M5A' else 1)


class Row:
    """One row of the AND array: the literals of the 32 array inputs."""

    def __init__(self, bits):
        self.true = [i for i in range(32) if not bits[2 * i]]
        self.false = [i for i in range(32) if not bits[2 * i + 1]]
        self.blank = not self.true and not self.false
        # Both literals of an input make the term constant 0.
        self.both = sorted(set(self.true) & set(self.false))
        self.zero = bool(self.both)
        self.inputs = [] if self.zero else sorted(self.true + self.false)


class Image:
    """The fields of the fuses of a JEDEC file."""

    def __init__(self, device, fuses, electrical):
        if len(fuses) != device.fuses or len(electrical) != device.electrical:
            raise Untranslatable(f'{device.part} has {device.fuses} fuses and {device.electrical} electrical fuses, '
                                 f'the file {len(fuses)} and {len(electrical)}')
        number = lambda bits: sum(bit << n for n, bit in enumerate(bits))
        self.blocks = []
        for b in range(device.blocks):
            f = fuses[b * BLOCK_FUSES:(b + 1) * BLOCK_FUSES]
            block = type('Block', (), {})()
            block.level1 = [f[2 * i] | f[2 * i + 1] << 1 | f[64 + 2 * i] << 2 for i in range(32)]
            if not all(f[64 + 2 * i + 1] for i in range(32)):
                raise Untranslatable(f'block {block_name(b)}: a fuse beside the level-1 selects is programmed')
            block.level2 = [number(f[128 + 2 * e:130 + 2 * e]) for e in range(32)]
            block.rows = [Row(f[64 * r:64 * r + 64]) for r in range(76)]
            block.cells = []
            for m in range(16):
                w = f[MACROCELL_WORDS + 12 * m:MACROCELL_WORDS + 12 * m + 12]
                cell = type('Cell', (), {})()
                cell.xor_term, cell.polarity, cell.steer = w[0], w[1], number(w[2:5])
                cell.clock, cell.output_enable = number(w[5:7]), number(w[7:9])
                cell.set_reset, cell.preset = number(w[9:11]), w[11]
                block.cells.append(cell)
            w = f[BLOCK_WORD:]
            if w[0] != 1 or w[1] != 1:
                raise Untranslatable(f'block {block_name(b)}: an input-mux fuse of the block word is programmed')
            block.pin_clocks = [3 - number(w[2 + 2 * k:4 + 2 * k]) for k in range(3)]
            block.clock0_enable, block.clock0_polarity, block.clock23_mode = w[8], w[9], w[10]
            block.ri_polarity = {1: w[11], 2: w[12]}
            self.blocks.append(block)
        base = device.blocks * BLOCK_FUSES
        self.clock_selects = [number(fuses[base + 2 * k:base + 2 * k + 2]) for k in range(4)]
        lines, unit = device.lines, device.lines // 4
        self.level3, self.listens = [], []
        for s in range(device.segments):
            at = lambda g: base + 8 + 2 * lines * s + 2 * unit * (g // unit) + g % unit
            self.level3.append([fuses[at(g)] | fuses[at(g) + unit] << 1 for g in range(lines)])
            start = base + 8 + 2 * lines * device.segments + lines * s
            self.listens.append(list(fuses[start:start + lines]))
        self.power, self.fast = [], []
        levels = EXCHANGED if device.family == 'M5' and device.segments < 5 else POWER
        for b in range(device.blocks):
            e = electrical[18 * (device.blocks - 1 - b):18 * (device.blocks - b)]
            self.power.append(levels[e[0] | e[1] << 1])
            self.fast.append([e[2 + 15 - m] for m in range(16)])
        self.turbo = electrical[18 * device.blocks]
        self.pull_up = electrical[18 * device.blocks + 1] if device.family == 'M5A' else None


class Translation:
    """The PLA and the placement of one JEDEC file."""

    def __init__(self, data, title):
        jedec = parse(data)
        if not jedec.device or not jedec.device.startswith('M5'):
            raise Untranslatable('the file names no MACH 5 part in a NOTE DEVICE AMD note')
        self.title = title
        self.device = device = Device(jedec.device)
        self.image = image = Image(device, jedec.fuses, jedec.electrical_fuses)
        self.fuses, self.electrical_fuses = jedec.fuses, jedec.electrical_fuses
        self.records = {}               # kind -> lines, in the order they are found
        self.differences = []           # fuses that the fitter's rules for unused resources set otherwise
        self.functions = []             # (output label, [{signal: '0' or '1'}])
        self.read_names(data)

        # The macrocells in use: a word that is not blank or a term in a cluster.
        self.clusters = {}              # (block, cell) -> its clusters
        owner = {}                      # (block, cluster) -> cell
        for b, block in enumerate(image.blocks):
            for m in range(16):
                first, last = steering_clusters(m)
                mine = [c for c in range(first, last + 1) if block.cells[c].steer == m % 8]
                cell = block.cells[m]
                blank = (cell.xor_term, cell.polarity, cell.clock, cell.output_enable, cell.set_reset,
                         cell.preset) == (1, 1, 3, 3, 3, 1)
                if not blank or any(not block.rows[FIRST_CLUSTER_ROW + 4 * c + k].blank
                                    for c in mine for k in range(4) if k or block.cells[c].xor_term):
                    self.clusters[b, m] = mine
                    owner.update(((b, c), m) for c in mine)
        self.cell_signal = {}
        for b, m in self.clusters:
            name = self.nodes.get((b, m)) or self.pad_signal.get((b, m))
            if not name:
                raise Untranslatable(f'macrocell {m} of block {block_name(b)} is in use, but no note names it')
            self.cell_signal[b, m] = name
        for (b, m), name in self.nodes.items():
            if (b, m) not in self.clusters:
                raise Untranslatable(f'node {name} is on a macrocell that the fuses do not use')

        self.sources = {}               # (block, input) -> signal
        self.line_signal = {}           # (segment, line) -> signal
        self.pads_read = set()          # (block, pad) of the pads that logic reads a macrocell through
        self.used_feeds, self.used_long = set(), set()
        claimed = set()                 # (block, row) that a function or a term stands in
        self.claimed = claimed
        derived = {}                    # (block, cell) -> the word that the records give
        block_words = {}

        for (b, m), mine in sorted(self.clusters.items()):
            block, cell, signal = image.blocks[b], image.blocks[b].cells[m], self.cell_signal[b, m]
            kind = 'REG' if cell.set_reset != 3 else 'G' if not cell.preset else ''
            mark = '-' if cell.polarity else ''
            terms = []
            for c in mine:
                # Term 0 of a cluster is the XOR input of macrocell c instead when its fuse says so.
                rows = [FIRST_CLUSTER_ROW + 4 * c + k for k in range(4) if k or block.cells[c].xor_term]
                claimed.update((b, row) for row in rows)
                if all(block.rows[row].zero for row in rows):
                    # No term: the cluster adds nothing to the sum. Steering it here is fill.
                    if block.cells[c].steer != UNSTEERED:
                        self.add('FillCluster', block_name(b), c, m)
                    continue
                self.add('Cluster', block_name(b), c, signal)
                for row in rows:
                    if not block.rows[row].zero:
                        self.add('Term', block_name(b), f'{c}.{(row - FIRST_CLUSTER_ROW) % 4}', signal, len(terms))
                        terms.append(self.term(b, row))
            if cell.xor_term:
                self.functions.append((signal + ('.' + kind if kind else '') + mark, terms))
            else:
                suffix = '_' + kind if kind else ''
                self.function(b, FIRST_CLUSTER_ROW + 4 * m, f'{signal}.XORL{suffix}{mark}')
                self.functions.append((f'{signal}.XORR{suffix}{mark}', terms))
            word = {'xor_term': cell.xor_term, 'polarity': cell.polarity, 'clock': 3, 'set_reset': 3,
                    'preset': 0 if kind == 'G' else 1}
            words = block_words.setdefault(b, self.no_users())
            if kind == 'REG':
                word['clock'] = cell.clock
                self.clock(b, signal, cell.clock, words)
                self.set_reset(b, signal, cell, word, words)
            elif kind == 'G':
                # The latch enable is the control term RI2.
                inverted = not block.ri_polarity[2]
                self.function(b, self.control_row('RI2'), f'{signal}.C{"-" if inverted else ""}')
                self.add('Control', block_name(b), 'RI2', f'{signal}.C')
                words['ri'][2].add(inverted)
                if cell.clock != 3:
                    self.add('FillLatchClock', signal, cell.clock)
                    word['clock'] = cell.clock
            if cell.output_enable in (1, 2):
                name = CONTROLS[cell.output_enable - 1]
                self.function(b, self.control_row(name), f'{signal}.OE')
                self.add('Control', block_name(b), name, f'{signal}.OE')
            word['output_enable'] = cell.output_enable
            derived[b, m] = word

        # Routing fuses outside the routes that logic reads.
        self.fill_routing()
        # The output enable of a macrocell without an enable term: a pin's macrocell drives the pin, a
        # node drives nothing unless logic reads its pad.
        for (b, m), word in derived.items():
            cell = image.blocks[b].cells[m]
            if cell.output_enable in (0, 3):
                drives = (b, m) not in self.nodes or (b, m) in self.pads_read
                if cell.output_enable != (0 if drives else 3):
                    raise Untranslatable(f'{self.cell_signal[b, m]}: the output enable is '
                                         f'{"on" if cell.output_enable == 0 else "off"}')
            for field, value in word.items():
                if getattr(cell, field) != value:
                    raise Untranslatable(f'{self.cell_signal[b, m]}: {field} is {getattr(cell, field)}, '
                                         f'the records give {value}')
        self.fill_blocks(owner, block_words)
        self.electrical()

    # ---- names ----------------------------------------------------------
    def read_names(self, data):
        device = self.device
        self.pins, self.nodes = [], {}  # (signal, pin name) in file order; (block, cell) -> signal
        self.pad_signal, self.clock_signal = {}, {}
        names = set()
        for note in re.findall(rb'NOTE (?:PINS|NODES) [^*]*\*', data):
            pin = re.fullmatch(rb'NOTE PINS +(\S+) : (\S+)\*', note)
            node = re.fullmatch(rb'NOTE NODES +(\S+) : S(\d+)B([a-d])M(\d+) *\*', note)
            if not pin and not node:
                raise Untranslatable(f'unknown note {note.decode("latin-1")}')
            name = (pin or node)[1].decode('ascii')
            if name in names or not re.fullmatch(r'[^\s.:;%#]*[^\s.:;%#-]', name):
                raise Untranslatable(f'signal name {name} is used twice or cannot be written in a PLA')
            names.add(name)
            if node:
                place = 4 * int(node[2]) + b'abcd'.index(node[3]), int(node[4])
                if place[0] >= device.blocks or place[1] >= 16 or place in self.nodes:
                    raise Untranslatable(f'node {name} has no macrocell of its own')
                self.nodes[place] = name
                continue
            where = pin[2].decode('ascii')
            self.pins.append((name, where))
            if where in device.pads and device.pads[where] not in self.pad_signal:
                self.pad_signal[device.pads[where]] = name
            elif where in device.clock_pins and device.clock_pins.index(where) not in self.clock_signal:
                self.clock_signal[device.clock_pins.index(where)] = name
            else:
                raise Untranslatable(f'pin {where} of signal {name} carries no signal or has one already')

    # ---- records and functions ------------------------------------------
    def add(self, kind, *fields):
        lines = self.records.setdefault(kind, [])
        line = ' '.join([kind, *map(str, fields)])
        if line not in lines:
            lines.append(line)

    def expect(self, what, addresses, wanted, electrical=False):
        """Fuses of a resource that no logic uses: what DesignDirect's fitter writes there."""
        held = self.electrical_fuses if electrical else self.fuses
        for address, bit in zip(addresses, wanted):
            if held[address] != bit:
                self.differences.append(f'{"electrical fuse" if electrical else "fuse"} {address} ({what}) is '
                                        f'{held[address]}, the fitter writes {bit}')

    @staticmethod
    def no_users():
        """What the registers and latches of a block ask of its block word."""
        return {'clock0': set(), 'term3': False, 'ri': {1: set(), 2: set()}, 'pin_clocks': {}}

    @staticmethod
    def control_row(name):
        return FIRST_CONTROL_ROW + CONTROLS.index(name)

    def term(self, b, row):
        """A row of block b as the literals of the signals its array inputs carry."""
        literals = {}
        content = self.image.blocks[b].rows[row]
        for value, inputs in (('1', content.true), ('0', content.false)):
            for i in inputs:
                signal = self.source(b, i)
                if signal in literals:
                    raise Untranslatable(f'block {block_name(b)}: a term reads {signal} through two array inputs')
                literals[signal] = value
        return literals

    def function(self, b, row, label):
        """An output function that is the single term of a row; no term if the row is constant 0."""
        self.claimed.add((b, row))
        content = self.image.blocks[b].rows[row]
        self.functions.append((label, [] if content.zero else [self.term(b, row)]))

    def clock(self, b, signal, line, words):
        """The clock of a register on a clock line of its block."""
        block = self.image.blocks[b]
        if (line == 0 and not block.clock0_enable) or (line == 3 and not block.clock23_mode):
            # The line is the product term CK0 or CK3; CK0 can be complemented.
            name = f'CK{line}'
            inverted = line == 0 and not block.clock0_polarity
            self.function(b, self.control_row(name), f'{signal}.C{"-" if inverted else ""}')
            self.add('Control', block_name(b), name, f'{signal}.C')
            if line == 0:
                words['clock0'].add(('term', inverted))
            else:
                words['term3'] = True
            return
        # The line is a clock pin; a control term enables it.
        selector = min(line, 2)
        pin = self.clock_signal.get(block.pin_clocks[selector])
        if not pin:
            raise Untranslatable(f'{signal}: no signal on clock pin {block.pin_clocks[selector]}')
        rows = {name: block.rows[self.control_row(name)] for name in CONTROLS}
        if line == 0:
            rising, enable = bool(block.clock0_polarity), 'CK0'
            words['clock0'].add(('pin', rising))
        elif line == 1:
            # CK1 enables the rising edge and CK2 the falling edge.
            if rows['CK1'].zero == rows['CK2'].zero:
                raise Untranslatable(f'{signal}: clock line 1 with both edges or none')
            rising = rows['CK2'].zero
            enable = 'CK1' if rising else 'CK2'
        else:
            rising, enable = line == 2, 'CK3' if block.clock23_mode else None
        self.functions.append((f'{signal}.C', [{pin: '1' if rising else '0'}]))
        if enable and not rows[enable].blank:
            self.function(b, self.control_row(enable), f'{signal}.CE')
            self.add('Control', block_name(b), enable, f'{signal}.CE')
        self.add('Clock', block_name(b), line, signal)
        self.add('PinClock', block_name(b), selector, pin)
        words['pin_clocks'][selector] = block.pin_clocks[selector]

    def set_reset(self, b, signal, cell, word, words):
        block = self.image.blocks[b]
        name = f'RI{cell.set_reset}'
        inverted = cell.set_reset > 0 and not block.ri_polarity[cell.set_reset]
        word['set_reset'], word['preset'] = cell.set_reset, cell.preset
        if block.rows[self.control_row(name)].zero and not inverted:
            # No set or reset: the register names a line that is constant 0.
            self.add('FillSetReset', signal, name, 'Preset' if cell.preset else 'Reset')
            return
        function = f'{signal}.{"PR" if cell.preset else "RE"}'
        self.function(b, self.control_row(name), function + ('-' if inverted else ''))
        self.add('Control', block_name(b), name, function)
        if cell.set_reset:
            words['ri'][cell.set_reset].add(inverted)

    # ---- routing --------------------------------------------------------
    def source(self, b, i):
        """The signal on array input i of block b; records its route."""
        if (b, i) in self.sources:
            return self.sources[b, i]
        select = self.image.blocks[b].level1[i]
        if select == LOCAL:
            signal = self.element_signal(b, i)
            self.add('Input', block_name(b), i, signal, 'Local')
        else:
            line = self.device.level1[b % 4][i][select]
            signal = self.line(b // 4, line, ())
            self.add('Input', block_name(b), i, signal, line)
        if any(block == b and other == signal for (block, _), other in self.sources.items()):
            raise Untranslatable(f'block {block_name(b)} reads {signal} through two array inputs')
        self.sources[b, i] = signal
        return signal

    def element_signal(self, b, e):
        """The signal of a source element of a block: a macrocell feedback or a pad."""
        if e < 16:
            signal = self.cell_signal.get((b, e))
        else:
            signal = self.pad_signal.get((b, e - 16))
            if not signal:
                # A pad without a pin signal carries what its macrocell drives.
                signal = self.cell_signal.get((b, e - 16))
                self.pads_read.add((b, e - 16))
        if not signal:
            raise Untranslatable(f'block {block_name(b)}: logic reads '
                                 f'{"macrocell" if e < 16 else "pad"} {e % 16}, which has no signal')
        return signal

    def line(self, segment, line, path):
        """The signal on a block-interconnect line of a segment; records what drives it."""
        if (segment, line) in self.line_signal:
            return self.line_signal[segment, line]
        if (segment, line) in path:
            raise Untranslatable(f'segment {segment} line {line} drives itself')
        device, image = self.device, self.image
        drivers = []
        for b in range(4 * segment, 4 * segment + 4):
            for e, select in enumerate(image.blocks[b].level2):
                if select != NONE and device.level2[b % 4][e][select] == line:
                    drivers.append(('element', b, e))
        for k, select in enumerate(image.clock_selects):
            if select != NONE and device.clock_segments[k] == segment and device.clock_lines[k][select] == line:
                drivers.append(('clock', k))
        for g in range(device.lines):
            select = image.level3[segment][g]
            if image.listens[segment][g] and select != NONE and device.level3[segment][g][select] == line:
                drivers.append(('long', g))
        if len(drivers) != 1:
            raise Untranslatable(f'segment {segment} line {line} has {len(drivers)} drivers')
        driver = drivers[0]
        if driver[0] == 'element':
            signal = self.element_signal(driver[1], driver[2])
            self.used_feeds.add(driver)
            self.add('Feed', segment, line, signal, 'Cell' if driver[2] < 16 else 'Pad')
        elif driver[0] == 'clock':
            signal = self.clock_signal.get(driver[1])
            if not signal:
                raise Untranslatable(f'logic reads clock pin {driver[1]}, which has no signal')
            self.used_feeds.add(driver)
            self.add('Feed', segment, line, signal, 'Clock')
        else:
            g = driver[1]
            origins = [s for s in range(device.segments)
                       if not image.listens[s][g] and image.level3[s][g] != NONE]
            if len(origins) != 1:
                raise Untranslatable(f'segment-interconnect line {g} has {len(origins)} drivers')
            origin = origins[0]
            from_line = device.level3[origin][g][image.level3[origin][g]]
            signal = self.line(origin, from_line, path + ((segment, line),))
            self.used_long.update(((origin, g), (segment, g)))
            self.add('Drive', g, signal, origin, from_line)
            self.add('Listen', segment, line, signal, g)
        self.line_signal[segment, line] = signal
        return signal

    def fill_routing(self):
        device, image = self.device, self.image
        for b, block in enumerate(image.blocks):
            for i, select in enumerate(block.level1):
                if (b, i) not in self.sources and select != LOCAL:
                    self.add('FillInput', block_name(b), i, device.level1[b % 4][i][select])
            for e, select in enumerate(block.level2):
                if select != NONE and ('element', b, e) not in self.used_feeds:
                    self.add('FillSource', block_name(b), 'Cell' if e < 16 else 'Pad', e % 16,
                             device.level2[b % 4][e][select])
        for k, select in enumerate(image.clock_selects):
            if select != NONE and ('clock', k) not in self.used_feeds:
                raise Untranslatable(f'clock pin {k} drives a line that no logic reads')
        for s in range(device.segments):
            for g in range(device.lines):
                if (image.level3[s][g] != NONE or not image.listens[s][g]) and (s, g) not in self.used_long:
                    raise Untranslatable(f'segment-interconnect line {g} is connected in segment {s}, '
                                         'but no logic reads it there')

    # ---- what remains of the blocks ---------------------------------------
    def fill_blocks(self, owner, block_words):
        image = self.image
        for b, block in enumerate(image.blocks):
            name = block_name(b)
            words = block_words.get(b, self.no_users())
            for c in range(16):
                if (b, c) not in owner and block.cells[c].steer != UNSTEERED:
                    # A cluster that is steered to a macrocell without logic.
                    target = [m for m in range(block.cells[c].steer, 16, 8)
                              if steering_clusters(m)[0] <= c <= steering_clusters(m)[1]]
                    if not target:
                        raise Untranslatable(f'block {name}: cluster {c} is steered to no macrocell')
                    self.add('FillCluster', name, c, target[0])
            for row in range(FIRST_CONTROL_ROW, 76):
                content = block.rows[row]
                where = CONTROLS[row - FIRST_CONTROL_ROW] if row < FIRST_CLUSTER_ROW else \
                    f'{(row - FIRST_CLUSTER_ROW) // 4}.{(row - FIRST_CLUSTER_ROW) % 4}'
                if content.zero:
                    if len(content.true) != len(content.both) or len(content.false) != len(content.both):
                        raise Untranslatable(f'block {name} row {where}: constant 0 with further literals')
                    self.add('FillRow', name, where, *content.both)
                elif not content.blank and (b, row) not in self.claimed:
                    raise Untranslatable(f'block {name} row {where} holds a term that nothing uses')
            # The block word, as the registers and latches of the block set it.
            # Line 0 is a clock pin unless a register takes the term CK0 as its clock; the polarity
            # fuse is 0 for the falling edge of the pin and for the complement of the term. Line 3
            # is the falling edge of the pin of line 2 unless a register takes the term CK3.
            kind, flag = next(iter(words['clock0']), ('pin', True))
            expected = (int(kind == 'pin'), int(flag if kind == 'pin' else not flag), int(not words['term3']),
                        int(True not in words['ri'][1]), int(True not in words['ri'][2]))
            actual = (block.clock0_enable, block.clock0_polarity, block.clock23_mode, block.ri_polarity[1],
                      block.ri_polarity[2])
            if expected != actual:
                raise Untranslatable(f'block {name}: the block word is {actual}, the registers give {expected}')
            for selector, pin in enumerate(block.pin_clocks):
                if selector not in words['pin_clocks'] and pin:
                    self.add('FillPinClock', name, selector, pin)

    def electrical(self):
        """Power and slew rate are choices where there is logic: High and fast unless a record says
        otherwise. A block without logic is at Low, its macrocells are slow, and the turbo fuse is set
        unless every block is at Low."""
        image, blocks = self.image, self.device.blocks
        used = {b for b, _ in self.clusters}
        for b in range(blocks):
            first = 18 * (blocks - 1 - b)
            if b not in used:
                self.expect(f'power of block {block_name(b)}', (first, first + 1), (0, 0), electrical=True)
            elif image.power[b] != 'High':
                self.add('Power', block_name(b), image.power[b])
            for m in range(16):
                if (b, m) not in self.cell_signal:
                    self.expect(f'slew rate of macrocell {m} of block {block_name(b)}', (first + 2 + 15 - m,), (0,),
                                electrical=True)
                elif not image.fast[b][m]:
                    self.add('Slew', self.cell_signal[b, m], 'Slow')
        turbo = any(image.power[b] != 'Low' for b in used)
        self.expect('turbo', (18 * blocks,), (int(turbo),), electrical=True)

    # ---- text -------------------------------------------------------------
    def pla(self):
        device = self.device
        nodes = [name for _, name in sorted(self.nodes.items())]
        inputs = []
        for _, terms in self.functions:
            for term in terms:
                inputs += [signal for signal in term if signal not in inputs]
        order = {name: n for n, name in enumerate([name for name, _ in self.pins] + nodes)}
        inputs.sort(key=order.__getitem__)
        column = {name: n for n, name in enumerate(inputs)}
        # One row a term; a row that another function wrote already gains an output.
        rows, index = [], {}
        for output, (_, terms) in enumerate(self.functions):
            for term in terms:
                pattern = ['-'] * len(inputs)
                for signal, value in term.items():
                    pattern[column[signal]] = value
                pattern = ''.join(pattern)
                if len(terms) == 1 and pattern in index and output not in index[pattern][1]:
                    index[pattern][1].add(output)
                else:
                    rows.append((pattern, {output}))
                    index.setdefault(pattern, rows[-1])
        def wrapped(word, names):
            lines, line = [], word
            for name in names:
                if len(line) + len(name) + 1 > 78 and line.strip() != word.strip():
                    lines.append(line)
                    line = ' ' * len(word)
                line += ' ' + name
            return lines + [line]
        text = [f'#AMD TITLE  {self.title}', f'#AMD DEVICE  {device.part}',
                f'#AMD PIN  {len(self.pins)} ' + ' '.join(f'{name}:0' for name, _ in self.pins)]
        if nodes:
            text.append(f'#AMD NODE  {len(nodes)} ' + ' '.join(f'{name}:0' for name in nodes))
        text += [f'.i {len(inputs)}', f'.o {len(self.functions)}', '.type f']
        text += wrapped('.ilb ', inputs) + wrapped('.ob  ', [label for label, _ in self.functions])
        text.append(f'.p {len(rows)}')
        for pattern, outputs in rows:
            text.append(pattern + ' ' + ''.join('1' if n in outputs else '0' for n in range(len(self.functions))))
        return '\n'.join(text + ['.e', ''])

    def plc(self, source):
        device = self.device
        text = [f'; MACH 5 placement of {self.title}, regenerated from {source}',
                f'; DEVICE {device.part}']
        for name, where in self.pins:
            text.append(f'Pin {where} {name}')
        for (b, m), name in sorted(self.nodes.items()):
            text.append(f'Node {16 * b + m + 2} {name}')
        for kind in ('Power', 'Slew', 'PinClock', 'Clock', 'Control', 'Cluster', 'Term', 'Input', 'Feed', 'Drive',
                     'Listen'):
            text += self.records.pop(kind, [])
        text.append('; What the fitter left in resources that no logic uses')
        for kind in ('FillInput', 'FillSource', 'FillCluster', 'FillRow', 'FillSetReset', 'FillLatchClock',
                     'FillPinClock'):
            text += self.records.pop(kind, [])
        assert not self.records, self.records
        return '\n'.join(text + [''])


def main(argv=None):
    parser = argparse.ArgumentParser(description='Write the logic and the placement that a MACH 5 JEDEC file holds.')
    parser.add_argument('jedec', nargs='+', type=Path, metavar='FILE.JED')
    parser.add_argument('-o', '--output', type=Path, metavar='DIRECTORY',
                        help='where to write NAME.pla and NAME.plc; default: beside each JEDEC file')
    arguments = parser.parse_args(argv)
    status = 0
    for path in arguments.jedec:
        try:
            translation = Translation(path.read_bytes(), path.stem)
        except (Untranslatable, ValueError) as error:
            print(f'{path}: {error}', file=sys.stderr)
            status = 1
            continue
        directory = arguments.output or path.parent
        (directory / f'{path.stem}.pla').write_text(translation.pla())
        (directory / f'{path.stem}.plc').write_text(translation.plc(path.name))
        for difference in translation.differences:
            print(f'{path}: warning: {difference}', file=sys.stderr)
        if translation.differences:
            print(f'{path}: warning: machfitr writes these {len(translation.differences)} fuses as the fitter '
                  f'does, not as the file has them', file=sys.stderr)
    return status


if __name__ == '__main__':
    sys.exit(main())
