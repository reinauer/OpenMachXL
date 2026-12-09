#!/usr/bin/env python3
"""Write the logic and the placement that a MACH 5 JEDEC file holds.

usage: mach5_placement.py FILE.JED... [-o DIRECTORY] [--leave-out GROUP]... [--unrouted]

GROUP is clusters, controls, clocks, routes or places.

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
README describes the records.

The placement says nothing about resources that no logic uses: `machfitr`
fills them by the rules of DesignDirect's fitter. The script applies the same
rules and warns of every fuse that the file holds otherwise; `machfitr` then
writes that fuse as the rules give it, not as the file has it.

With --leave-out GROUP the placement has no record of a group and leaves
that choice to `machfitr`: `clusters` are the Cluster and Term records,
`controls` the Control records, `clocks` the PinClock and Clock records and
`routes` the Input, Feed, Drive and Listen records. The option can be given
once for each group; --unrouted is short for --leave-out routes. With all
four left out the placement states only where every signal sits. `machfitr`
makes its own choice for a group, so the JEDEC file of such a fit has the
logic of the first one, and its fuses only where the choices agree.

The fifth group, `places`, is the Pin and Node records: `machfitr` then
chooses the pin and the macrocell of every signal. The records of the other
four groups and the Power records name blocks, which follow from the
places, and `machfitr` refuses them in a placement that leaves a place
open. --leave-out places therefore leaves out all five groups and the Power
records; the placement keeps the Slew records, which name signals.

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
# The order in which the fitter offers the clusters without terms to the macrocells of a block.
STEERING_ORDER = (15, 7, 3, 14, 13, 6, 5, 11, 12, 4, 10, 9, 2, 1, 8, 0)
# Power level of each code of the two power fuses of a block. M5 parts on the dies with fewer than
# five segments exchange the two middle codes.
POWER = ('Low', 'MedLow', 'MedHigh', 'High')
EXCHANGED = ('Low', 'MedHigh', 'MedLow', 'High')
# The records that state the routes of the signals.
ROUTES = ('Input', 'Feed', 'Drive', 'Listen')
# The groups of records that a placement can leave to machfitr. Without the places the placement
# leaves out every group, and the Power records with them.
GROUPS = {'clusters': ('Cluster', 'Term'), 'controls': ('Control',), 'clocks': ('PinClock', 'Clock'), 'routes': ROUTES,
          'places': ('Pin', 'Node')}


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
        match = re.fullmatch(r'(M5(?:A|LV)?-\d+/\d+)-\d*([A-Z])[CI]', part)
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

    def level3_fuses(self, segment, g):
        """The two select fuses and the direction fuse of a segment-interconnect line in a segment."""
        base, unit = self.blocks * BLOCK_FUSES + 8, self.lines // 4
        low = base + 2 * self.lines * segment + 2 * unit * (g // unit) + g % unit
        return low, low + unit, base + 2 * self.lines * self.segments + self.lines * segment + g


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
            block.input_mux = (w[0], w[1])
            block.pin_clocks = [3 - number(w[2 + 2 * k:4 + 2 * k]) for k in range(3)]
            block.clock0_enable, block.clock0_polarity, block.clock23_mode = w[8], w[9], w[10]
            block.ri_polarity = {1: w[11], 2: w[12]}
            self.blocks.append(block)
        base = device.blocks * BLOCK_FUSES
        self.clock_selects = [number(fuses[base + 2 * k:base + 2 * k + 2]) for k in range(4)]
        self.level3, self.listens = [], []
        for s in range(device.segments):
            at = [device.level3_fuses(s, g) for g in range(device.lines)]
            self.level3.append([fuses[low] | fuses[high] << 1 for low, high, _ in at])
            self.listens.append([fuses[listen] for _, _, listen in at])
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

        # The macrocells in use: one that a note names, with a word that is not blank or a term in a
        # cluster. A macrocell without a name holds no logic; the fitter leaves its word erased.
        self.clusters = {}              # (block, cell) -> its clusters
        self.allocated = {}             # (block, cluster with a term) -> cell
        self.cell_signal = {}
        for b, block in enumerate(image.blocks):
            for m in range(16):
                first, last = steering_clusters(m)
                mine = [c for c in range(first, last + 1) if block.cells[c].steer == m % 8]
                cell = block.cells[m]
                blank = (cell.xor_term, cell.polarity, cell.clock, cell.output_enable, cell.set_reset,
                         cell.preset) == (1, 1, 3, 3, 3, 1)
                name = self.nodes.get((b, m)) or self.pad_signal.get((b, m))
                if name and (not blank or any(not block.rows[FIRST_CLUSTER_ROW + 4 * c + k].blank
                                              for c in mine for k in range(4) if k or block.cells[c].xor_term)):
                    self.clusters[b, m] = mine
                    self.cell_signal[b, m] = name
        for (b, m), name in self.nodes.items():
            if (b, m) not in self.clusters:
                raise Untranslatable(f'node {name} is on a macrocell that the fuses do not use')

        self.sources = {}               # (block, input) -> signal
        self.line_signal = {}           # (segment, line) -> signal
        self.pads_read = set()          # (block, pad) of the pads that logic reads a macrocell through
        self.used_feeds, self.used_long = set(), set()
        self.terms = set()              # (block, row) that hold a term of the logic
        self.lows = set()               # (block, row) of the functions without a term: constant 0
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
                if all(block.rows[row].zero for row in rows):
                    # No term: the cluster adds nothing to the sum. The fitter steered it here.
                    continue
                if len(rows) == 3 and (b, c) not in self.clusters:
                    raise Untranslatable(f'block {block_name(b)}: term 0 of cluster {c} is kept from the sum of '
                                         f'{signal}, but macrocell {c} holds no logic')
                self.add('Cluster', block_name(b), c, signal)
                self.allocated[b, c] = m
                for row in rows:
                    if not block.rows[row].zero:
                        self.add('Term', block_name(b), f'{c}.{(row - FIRST_CLUSTER_ROW) % 4}', signal, len(terms))
                        terms.append(self.term(b, row))
                        self.terms.add((b, row))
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
                self.clock(b, m, signal, cell.clock, words)
                self.set_reset(b, m, signal, cell, word, words)
            elif kind == 'G':
                # The latch enable is the control term RI2.
                inverted = not block.ri_polarity[2]
                self.function(b, self.control_row('RI2'), f'{signal}.C{"-" if inverted else ""}')
                self.add('Control', block_name(b), 'RI2', f'{signal}.C')
                words['ri'][2].add(inverted)
                words['held'].add(2)
                # The clock line that a latch names is no choice: see latch_lines().
                word['clock'] = cell.clock
                words['clocked'].append((m, 'latch', None, None))
            if cell.output_enable in (1, 2):
                name = CONTROLS[cell.output_enable - 1]
                self.function(b, self.control_row(name), f'{signal}.OE')
                self.add('Control', block_name(b), name, f'{signal}.OE')
            word['output_enable'] = cell.output_enable
            derived[b, m] = word

        # Routing fuses outside the routes that logic reads.
        self.park()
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
        self.fill_blocks(block_words)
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
        return {'term3': False, 'ri': {1: set(), 2: set()}, 'pin_clocks': {}, 'clocked': [], 'held': set(),
                'idle': []}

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
        content = self.image.blocks[b].rows[row]
        (self.lows if content.zero else self.terms).add((b, row))
        self.functions.append((label, [] if content.zero else [self.term(b, row)]))

    def clock(self, b, m, signal, line, words):
        """The clock of the register of macrocell m on a clock line of its block."""
        block = self.image.blocks[b]
        if (line == 0 and not block.clock0_enable) or (line == 3 and not block.clock23_mode):
            # The line is the product term CK0 or CK3; CK0 can be complemented.
            name = f'CK{line}'
            inverted = line == 0 and not block.clock0_polarity
            self.function(b, self.control_row(name), f'{signal}.C{"-" if inverted else ""}')
            self.add('Control', block_name(b), name, f'{signal}.C')
            words['term3'] |= line == 3
            words['clocked'].append((m, 'term', line, None))
            return
        # The line is a clock pin; a control term enables it.
        selector = min(line, 2)
        pin = self.clock_signal.get(block.pin_clocks[selector])
        if not pin:
            raise Untranslatable(f'{signal}: no signal on clock pin {block.pin_clocks[selector]}')
        rows = {name: block.rows[self.control_row(name)] for name in CONTROLS}
        if line == 0:
            rising, enable = bool(block.clock0_polarity), 'CK0'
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
        words['clocked'].append((m, 'pin', line, rising))

    def latch_lines(self, b, words):
        """The clock line that each latch of block b names, {macrocell: line}, and the selectors of
        the lines that only latches name.

        A latch has no clock: its enable is RI2. On the dies with fewer than five segments the fitter
        gives it a clock line all the same, as if it were a register on the rising edge of the first
        clock pin whose clock enable is constant 0. The fitter gives out the clock lines of a block to
        the registers on product-term clocks first, then to the registers on clock pins and to the
        latches in the order of their macrocells. A latch therefore sees the lines of the registers
        below it. It shares a line that rests on the first clock pin with its enable at constant 0;
        else it takes a free line: 2 unless line 3 is the term CK3, then 0, then 1."""
        rests, selectors = {}, set()
        if self.device.segments >= 5:
            return rests, selectors
        lines = {line: (kind, rising) for _, kind, line, rising in words['clocked'] if kind != 'latch'}
        terms = {line for line, (kind, _) in lines.items() if kind == 'term'}
        # Lines in use at this point of the fitter's order. Both edges of one clock pin are set up
        # before the macrocells are visited.
        used = set(terms)
        if 2 in lines and 3 in lines and 3 not in terms:
            used |= {2, 3}
        pins = dict(words['pin_clocks'])
        # The terms CK0 to CK3 that are constant 0: the unused edge of line 1, and the enables of the
        # lines that latches rest on.
        low = {2 if lines[1][1] else 1} if 1 in lines else set()
        rising0 = True
        for m, kind, line, rising in words['clocked']:
            if kind == 'pin':
                used |= {line, 2} if line == 3 else {line}
                if line == 0:
                    rising0 = rising
            if kind != 'latch':
                continue
            if 2 in used and 3 not in terms and pins.get(2) == 0 and 3 in low:
                line = 2
            elif 0 in used and 0 not in terms and pins.get(0) == 0 and rising0 and 0 in low:
                line = 0
            elif 1 in used and pins.get(1) == 0 and 1 in low:
                line = 1
            elif 2 not in used and 3 not in terms:
                line = 2
            elif 0 not in used:
                line = 0
            elif 1 not in used:
                line = 1
            else:
                raise Untranslatable(f'block {block_name(b)} has no clock line left for the latch of macrocell {m}')
            rests[m] = line
            if line not in used:
                used.add(line)
                selectors.add(line)
                pins[line] = 0
                low |= {0: {0}, 1: {1, 2}, 2: {3}}[line]
                if line == 0:
                    rising0 = True
        return rests, selectors

    def set_reset(self, b, m, signal, cell, word, words):
        block = self.image.blocks[b]
        name = f'RI{cell.set_reset}'
        inverted = cell.set_reset > 0 and not block.ri_polarity[cell.set_reset]
        word['set_reset'], word['preset'] = cell.set_reset, cell.preset
        if block.rows[self.control_row(name)].zero and not inverted:
            # No set or reset: the register names a term that is constant 0. Which one is no
            # choice: see fill_blocks().
            words['idle'].append(m)
            return
        function = f'{signal}.{"PR" if cell.preset else "RE"}'
        self.function(b, self.control_row(name), function + ('-' if inverted else ''))
        self.add('Control', block_name(b), name, function)
        words['held'].add(cell.set_reset)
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

    def park(self):
        """What the fitter does after routing with the array inputs that no term reads and the source
        elements that nothing reads.

        A source element is busy when it drives a line, when an array input reads it locally, or when
        it is the feedback of a macrocell that drives its pin. At this point of the fitter's order a
        node drives nothing, also one that logic reads through its pad. An array input whose own
        element is idle and has no pin behind it stays on that element: a macrocell feedback, or a pad
        that the package does not bond out. Every other input is parked on the first of its seven
        lines that carries no signal and that an idle element without a pin can drive. The first such
        element of the segment drives the line, and every input of the segment that is not settled
        yet and can read the line is parked on it too. An input that finds no line stays on its own
        element. Clock pins and segment-interconnect lines outside the routes stay unconnected."""
        device, image = self.device, self.image
        busy = {driver[1:] for driver in self.used_feeds if driver[0] == 'element'}
        busy |= {place for place in self.sources if image.blocks[place[0]].level1[place[1]] == LOCAL}
        busy |= {(b, m) for b, m in self.cell_signal
                 if (b, m) not in self.nodes or image.blocks[b].cells[m].output_enable in (1, 2)}
        places = [(b, i) for b in range(device.blocks) for i in range(32)]
        pin_behind = lambda b, e: e >= 16 and device.pad_pins[16 * b + e - 16] is not None
        settled = set(self.sources) | {place for place in places if place not in busy and not pin_behind(*place)}
        taken = set(self.line_signal)
        level1, level2 = {}, {}         # the selects of the parked inputs and of their drivers
        for b, i in places:
            segment = b // 4
            near = [place for place in places if place[0] // 4 == segment]
            for line in () if (b, i) in settled else device.level1[b % 4][i]:
                if (segment, line) in taken:
                    continue
                driver = next((place for place in near if place not in busy and not pin_behind(*place)
                               and line in device.level2[place[0] % 4][place[1]]), None)
                if not driver:
                    continue
                busy.add(driver)
                taken.add((segment, line))
                level2[driver] = device.level2[driver[0] % 4][driver[1]].index(line)
                for place in near:
                    if place not in settled and line in device.level1[place[0] % 4][place[1]]:
                        settled.add(place)
                        level1[place] = device.level1[place[0] % 4][place[1]].index(line)
                break
        self.settled = settled
        for b, i in places:
            first = b * BLOCK_FUSES + 2 * i
            where = f'array input {i} of block {block_name(b)}'
            self.expect(f'spare fuse of {where}', (first + 65,), (1,))
            if (b, i) not in self.sources:
                select = level1.get((b, i), LOCAL)
                self.expect(f'line of {where}, which no term reads', (first, first + 1, first + 64),
                            (select & 1, select >> 1 & 1, select >> 2))
            if ('element', b, i) not in self.used_feeds:
                select = level2.get((b, i), NONE)
                self.expect(f'line of {"macrocell" if i < 16 else "pad"} {i % 16} of block {block_name(b)}, '
                            'which nothing reads there', (first + 128, first + 129), (select & 1, select >> 1))
        base = device.blocks * BLOCK_FUSES
        for k in range(4):
            if ('clock', k) not in self.used_feeds:
                self.expect(f'line of clock pin {k}, which no logic reads', (base + 2 * k, base + 2 * k + 1), (1, 1))
        for segment in range(device.segments):
            for g in range(device.lines):
                if (segment, g) not in self.used_long:
                    self.expect(f'segment-interconnect line {g} in segment {segment}, which no logic reads there',
                                device.level3_fuses(segment, g), (1, 1, 1))

    # ---- what remains of the blocks ---------------------------------------
    def steering(self, b):
        """What the fitter does with the clusters of block b: the steering field of each, and whether
        its term 0 and its terms 1 to 3 are constant 0 where they hold no term.

        Term 0 of a cluster is the XOR input of the cluster's own macrocell if that macrocell uses
        it, else it goes with terms 1 to 3. A cluster of a function belongs to the function: its rows
        without a term are constant 0. For the other clusters the fitter goes through the macrocells
        without logic in a fixed order and gives each one every cluster in its reach that is still
        free; clusters 0 to 2 keep the erased field, which reaches no macrocell. The rows of these
        clusters stay blank. What is left then can go to macrocells with logic only. Macrocells 15, 7
        and 3 take it, in that order: clusters 3 to 15 with the erased field, which names macrocell 7
        or 15 there, and clusters 0 to 2 with the field of macrocell 3. Their rows are constant 0."""
        cells = self.image.blocks[b].cells
        # [macrocell][cluster]: terms 1 to 3 of the cluster can still go to the macrocell; term 0 can.
        rest_free = [[first <= c <= last for c in range(16)] for first, last in map(steering_clusters, range(16))]
        first_free = [list(row) for row in rest_free]

        def take(table, cell, c):
            for other in range(16):
                table[other][c] &= other == cell

        def is_open(cell, c):
            # The fitter takes a cluster as free for a macrocell when it is free for a neighbour too.
            return rest_free[cell][c] and any(rest_free[near][c] for near in (cell - 1, cell + 1) if 0 <= near < 16)

        exclusive = lambda cell: (b, cell) in self.clusters and not cells[cell].xor_term
        steer, first, rest = [UNSTEERED] * 16, [False] * 16, [False] * 16
        for cell in range(16):
            if exclusive(cell):
                take(first_free, cell, cell)
                first[cell] = True
        for c in range(16):
            if (b, c) in self.allocated:
                take(rest_free, self.allocated[b, c], c)
                rest[c] = True
                if exclusive(c):
                    take(first_free, c, c)
                else:
                    take(first_free, self.allocated[b, c], c)
                    first[c] = True
        for cell in STEERING_ORDER:
            for c in () if (b, cell) in self.clusters else range(16):
                if is_open(cell, c):
                    take(rest_free, cell, c)
                    steer[c] = UNSTEERED if c < 3 else cell % 8
                    if not first[c]:
                        take(first_free, cell, c)
        for cell in STEERING_ORDER[:3]:
            for c in range(16):
                if is_open(cell, c):
                    take(rest_free, cell, c)
                    if c < 3:
                        steer[c] = cell % 8
                    if not first[c]:
                        take(first_free, cell, c)
                    if not rest[c]:
                        rest[c] = True
                        first[c] |= steer[c] != 0
        # Term 0 of a cluster that is still its own macrocell's, without being that macrocell's XOR
        # term.
        for cell in range(16):
            first[cell] |= (b, cell) in self.clusters and first_free[cell][cell]
        return steer, first, rest

    def fill_blocks(self, block_words):
        image = self.image
        # The clock lines of the latches, and the clock pin of every pin-clock selector that no clock
        # line uses: the first clock pin that is neither the clock of a block nor read as a signal.
        # If there is none, the selectors take in turn the clock pins that are read as signals but
        # are no clock of a block, or all four in turn if there is none of those either.
        taken, resting = {}, set()      # (block, selector) -> clock pin; those that latches rest on
        lows = {}                       # block -> the control terms that are constant 0 without a function
        for b, words in block_words.items():
            rests, selectors = self.latch_lines(b, words)
            # The enable of a clock line that latches rest on is constant 0, and so is the term of
            # the edge of clock line 1 that no register uses.
            lows[b] = {name for line in selectors for name in (('CK0',), ('CK1', 'CK2'), ('CK3',))[line]}
            lows[b] |= {'CK2' if rising else 'CK1' for _, kind, line, rising in words['clocked']
                        if kind == 'pin' and line == 1}
            # A register without set and reset gets a reset that is constant 0, in the first of RI0
            # to RI2 that holds no other term.
            for m in words['idle']:
                line = min(set(range(3)) - words['held'], default=None)
                if line is None:
                    raise Untranslatable(f'block {block_name(b)} has no set/reset term left for the register '
                                         f'{self.cell_signal[b, m]}, which has neither set nor reset')
                first = b * BLOCK_FUSES + MACROCELL_WORDS + 12 * m + 9
                self.expect(f'set/reset term of the register {self.cell_signal[b, m]}, which has neither set nor '
                            'reset', (first, first + 1, first + 2), (line & 1, line >> 1, 0))
                lows[b].add(f'RI{line}')
            for m, line in rests.items():
                first = b * BLOCK_FUSES + MACROCELL_WORDS + 12 * m + 5
                self.expect(f'clock line of the latch {self.cell_signal[b, m]}', (first, first + 1),
                            (line & 1, line >> 1))
            taken.update(((b, selector), pin) for selector, pin in words['pin_clocks'].items())
            taken.update(((b, selector), 0) for selector in selectors)
            resting.update((b, selector) for selector in selectors)
        clocks = set(taken.values())
        read = {driver[1] for driver in self.used_feeds if driver[0] == 'clock'}
        spare = [k for k in range(4) if k not in clocks and k not in read]
        ring = [k for k in range(4) if k not in clocks and k in read] or [0, 1, 2, 3]
        turn = 0
        for b in range(self.device.blocks):
            for selector in range(3):
                if (b, selector) in resting:
                    pin = 0
                elif (b, selector) in taken:
                    continue            # read with the registers of its clock line
                else:
                    pin = spare[0] if spare else ring[turn % len(ring)]
                    turn += 1
                first, code = b * BLOCK_FUSES + BLOCK_WORD + 2 + 2 * selector, 3 - pin
                self.expect(f'pin-clock selector {selector} of block {block_name(b)}', (first, first + 1),
                            (code & 1, code >> 1))
        count = 0
        for b, block in enumerate(image.blocks):
            name = block_name(b)
            words = block_words.get(b, self.no_users())
            steer, zero_first, zero_rest = self.steering(b)
            for c in range(16):
                first = b * BLOCK_FUSES + MACROCELL_WORDS + 12 * c
                if (b, c) not in self.allocated:
                    self.expect(f'steering of cluster {c} of block {name}, which holds no term',
                                (first + 2, first + 3, first + 4), (steer[c] & 1, steer[c] >> 1 & 1, steer[c] >> 2))
                if (b, c) not in self.clusters:
                    self.expect(f'macrocell {c} of block {name}, which holds no logic',
                                (first, first + 1, *range(first + 5, first + 12)), (1,) * 9)
            # The rows without a term: blank, or constant 0 by both literals of two array inputs,
            # the two lowest ones of the block that are read, kept on their own element or parked.
            # Should a block have fewer than two of those, the fitter takes the next array input
            # of a count that runs over all such rows of the device.
            inputs = [i for i in range(32) if (b, i) in self.settled][:2]
            for row in range(FIRST_CONTROL_ROW, 76):
                if (b, row) in self.terms:
                    continue
                c, k = divmod(row - FIRST_CLUSTER_ROW, 4)
                if row < FIRST_CLUSTER_ROW:
                    where = CONTROLS[row - FIRST_CONTROL_ROW]
                    low = where in lows.get(b, ())
                else:
                    where = f'{c}.{k}'
                    low = zero_rest[c] if k else zero_first[c]
                bits = [1] * 64
                if low or (b, row) in self.lows:
                    for i in inputs + [None] * (2 - len(inputs)):
                        if i is None:
                            i, count = count % 32, count + 1
                        bits[2 * i] = bits[2 * i + 1] = 0
                first = b * BLOCK_FUSES + 64 * row
                self.expect(f'row {where} of block {name}, which holds no term', range(first, first + 64), bits)
            # The block word. The registers and latches of the block set the mode and the polarity
            # of clock line 0, whether line 3 is the term CK3, and the polarities of RI1 and RI2;
            # those fields were read with them. A field that none of them uses stays erased, and
            # so do the two input-mux fuses, which the records cannot state.
            word = b * BLOCK_FUSES + BLOCK_WORD
            if block.input_mux != (1, 1) and b in block_words:
                raise Untranslatable(f'block {name}: an input-mux fuse of the block word is programmed')
            self.expect(f'input muxes of block {name}', (word, word + 1), (1, 1))
            lines = {line for _, kind, line, _ in words['clocked'] if kind != 'latch'}
            if 0 not in lines:
                self.expect(f'clock line 0 of block {name}', (word + 8, word + 9), (1, 1))
            if not lines & {2, 3}:
                self.expect(f'clock lines 2 and 3 of block {name}', (word + 10,), (1,))
            elif not block.clock23_mode and not words['term3']:
                raise Untranslatable(f'block {name}: clock line 3 is the term CK3, but no register takes it')
            for line in (1, 2):
                if not words['ri'][line]:
                    self.expect(f'polarity of RI{line} of block {name}', (word + 10 + line,), (1,))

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

    def plc(self, source, leave_out=(), routes=True):
        """The placement, without the records of the groups that `leave_out` names; `routes=False` names 'routes'."""
        assert set(leave_out) <= set(GROUPS), leave_out
        placed = 'places' not in leave_out
        left = [kind for group in GROUPS if not placed or group in leave_out or (group == 'routes' and not routes)
                for kind in GROUPS[group]] + ([] if placed else ['Power'])
        device = self.device
        text = [f'; MACH 5 placement of {self.title}, regenerated from {source}',
                f'; DEVICE {device.part}']
        for name, where in self.pins if placed else ():
            text.append(f'Pin {where} {name}')
        for (b, m), name in sorted(self.nodes.items()) if placed else ():
            text.append(f'Node {16 * b + m + 2} {name}')
        kinds = ('Power', 'Slew', 'PinClock', 'Clock', 'Control', 'Cluster', 'Term', 'Input', 'Feed', 'Drive', 'Listen')
        assert set(self.records) <= set(kinds), self.records
        for kind in kinds:
            if kind not in left:
                text += self.records.get(kind, [])
        return '\n'.join(text + [''])


def main(argv=None):
    parser = argparse.ArgumentParser(description='Write the logic and the placement that a MACH 5 JEDEC file holds.')
    parser.add_argument('jedec', nargs='+', type=Path, metavar='FILE.JED')
    parser.add_argument('-o', '--output', type=Path, metavar='DIRECTORY',
                        help='where to write NAME.pla and NAME.plc; default: beside each JEDEC file')
    parser.add_argument('--leave-out', action='append', default=[], choices=sorted(GROUPS), metavar='GROUP',
                        help='leave a group of records out of NAME.plc: clusters (Cluster and Term), controls '
                             '(Control), clocks (PinClock and Clock), routes (Input, Feed, Drive and Listen) or '
                             'places (Pin and Node, and with them every other group and the Power records); '
                             'may be given more than once')
    parser.add_argument('--unrouted', action='store_true', help='the same as --leave-out routes')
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
        placement = translation.plc(path.name, arguments.leave_out, routes=not arguments.unrouted)
        (directory / f'{path.stem}.plc').write_text(placement)
        for difference in translation.differences:
            print(f'{path}: warning: {difference}', file=sys.stderr)
        if translation.differences:
            print(f'{path}: warning: machfitr writes these {len(translation.differences)} fuses as the fitter '
                  f'does, not as the file has them', file=sys.stderr)
    return status


if __name__ == '__main__':
    sys.exit(main())
