#!/usr/bin/env python3
"""Generate the pin tables of the Lattice MACH 4 packages.

usage: generate_lattice_tables.py ISPLEVER_DAT_DIR

ISPLEVER_DAT_DIR is ispLEVER's `dat` directory, which holds `mach4/` and
`mach4a/` device files. Each package below shares the fuse map and wiring of
a die that src/device_family_tables.inc already describes; only its pin
tables are read here. Dies with their own fuse maps (DIES) also take their
switch matrices from the device files and their fuse addresses from
geometry(). The script writes src/device_lattice_tables.inc,
src/device_lattice_dies.inc and src/frontend_lattice_devices.inc.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
# device: (die, device file, MACH 4A pull-up bit)
PACKAGES = {
    'MACH436': ('MACH435', 'mach4/mach436', False),    # M4-128N/64, 84 PLCC
    'MACH446A': ('MACH446', 'mach4a/mach446a', True),  # M4A-128/64, 100 PQFP
    'MACH447': ('MACH446', 'mach4/mach447', False),    # M4-128/64, 100 TQFP
    'MACH447A': ('MACH446', 'mach4a/mach447a', True),
    'MACH448': ('MACH446', 'mach4/mach448', False),    # M4-128/64, 100 caBGA
    'MACH448A': ('MACH446', 'mach4a/mach448a', True),
    'MACH466': ('MACH465', 'mach4/mach466', False),    # M4-256/128, 208 PQFP
    'MACH466A': ('MACH465', 'mach4a/mach466a', True),
    'MACH467': ('MACH465', 'mach4a/mach467a', False),  # M4-256/128, 256 BGA
    'MACH467A': ('MACH465', 'mach4a/mach467a', True),
    'MACH470': ('MACH465', 'mach4/mach470', False),    # M4-256/128, 256 fpBGA
    'MACH470A': ('MACH465', 'mach4a/mach470a', True),
}
# MACH467 takes its pins from the corrected MACH 4A file: the earlier file
# exchanges the signal entries of balls C10 and D10 against its own pin
# records, the BSDL models and the data sheet.


# Dies with their own fuse maps: device: (die, rule die, device file,
# MACH 4A pull-up bit). The rule die is the original device whose fitter
# rules apply: the 64/32 die is built like MACH445, the 32/32 die (one
# macrocell per I/O cell, no input register) like MACH355.
DIES = {
    'MACH432': ('32/32', 'MACH355', 'mach4/mach432', False),    # M4-32/32, 44 PLCC
    'MACH432A': ('32/32', 'MACH355', 'mach4a/mach432a', True),
    'MACH433': ('32/32', 'MACH355', 'mach4/mach433', False),    # 44 TQFP
    'MACH433A': ('32/32', 'MACH355', 'mach4a/mach433a', True),
    'MACH434': ('32/32', 'MACH355', 'mach4/mach434', False),    # 48 TQFP
    'MACH434A': ('32/32', 'MACH355', 'mach4a/mach434a', True),
    'MACH463': ('64/32', 'MACH445', 'mach4/mach463', False),    # M4-64/32, 44 PLCC
    'MACH463A': ('64/32', 'MACH445', 'mach4a/mach463a', True),
    'MACH464': ('64/32', 'MACH445', 'mach4/mach464', False),    # 44 TQFP
    'MACH464A': ('64/32', 'MACH445', 'mach4a/mach464a', True),
    'MACH468': ('64/32', 'MACH445', 'mach4/mach468', False),    # 48 TQFP
    'MACH468A': ('64/32', 'MACH445', 'mach4a/mach468a', True),
    'MACH496': ('96/48', 'MACH445', 'mach4/mach496', False),    # M4-96/48, 100 TQFP
    'MACH496A': ('96/48', 'MACH445', 'mach4a/mach496a', True),
    'MACH4192': ('192/96', 'MACH465', 'mach4/mach4192', False),    # M4-192/96, 144 TQFP
    'MACH4192A': ('192/96', 'MACH465', 'mach4a/mach4192a', True),
    'MACH4193': ('192/96', 'MACH465', 'mach4/mach4193', False),    # 144 caBGA
    'MACH4193A': ('192/96', 'MACH465', 'mach4a/mach4193a', True),
    'MACH4384': ('384', 'MACH465', 'mach4/mach4384', False),    # M4A3-384/192, 256 BGA
    'MACH4384A': ('384', 'MACH465', 'mach4a/mach4384a', True),
    'MACH4388': ('384', 'MACH465', 'mach4/mach4388', False),    # M4A3-384/192, 256 fpBGA
    'MACH4388A': ('384', 'MACH465', 'mach4a/mach4388a', True),
    'MACH4517': ('512', 'MACH465', 'mach4/mach4517', False),    # M4A3-512/256, 388 fpBGA
    'MACH4517A': ('512', 'MACH465', 'mach4a/mach4517a', True),
    # Packages that leave I/O cells unbonded (pin 0 in the tables).
    'MACH4257': ('256', 'MACH355', 'mach4/mach4257', False),    # M4A3-256/160, 208 PQFP
    'MACH4257A': ('256', 'MACH355', 'mach4a/mach4257a', True),
    'MACH4258': ('256', 'MACH355', 'mach4/mach4258', False),    # M4A3-256/192, 256 fpBGA
    'MACH4258A': ('256', 'MACH355', 'mach4a/mach4258a', True),
    'MACH4385': ('384', 'MACH465', 'mach4/mach4385', False),    # M4A3-384/160, 208 PQFP
    'MACH4385A': ('384', 'MACH465', 'mach4a/mach4385a', True),
    'MACH4515': ('512', 'MACH465', 'mach4/mach4515', False),    # M4A3-512/160, 208 PQFP
    'MACH4515A': ('512', 'MACH465', 'mach4a/mach4515a', True),
    'MACH4516': ('512', 'MACH465', 'mach4/mach4516', False),    # M4A3-512/192, 256 fpBGA
    'MACH4516A': ('512', 'MACH465', 'mach4a/mach4516a', True),
    'MACH4518': ('512', 'MACH465', 'mach4/mach4518', False),    # M4A3-512/192, 256 BGA
    'MACH4518A': ('512', 'MACH465', 'mach4a/mach4518a', True),
}
# The 64/64 parts: their device files describe a logical device of four
# blocks of 16 macrocells, each built like a 32/32 block with 13 selects per
# CSM mux. The original fitter places a design on it and then fits the
# 128/64 die of the same package with the pins of that placement:
# device: (physical device, device file, MACH 4A pull-up bit).
LOGICAL = {
    'MACH46464': ('MACH447', 'mach4/mach46464', False),    # M4-64/64, 100 TQFP
    'MACH46464A': ('MACH447A', 'mach4a/mach46464a', True),
}


# Dies whose blocks pair up around a shared CSM: die: (blocks, CSM muxes,
# selects per mux, product rows per block, CSM column parity of each block).
PAIRED = {
    '192/96': (12, 34, 27, 90, (0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0)),
    '256': (16, 36, 42, 98, (0, 1, 1, 0) * 4),
    '384': (24, 36, 48, 90, (0, 1, 1, 0) * 6),
    '512': (32, 36, 64, 90, (0, 1, 1, 0) * 8),
}
# Blocks of a package that bond only some of their I/O cells: the die I/O
# cells that the device file's relative I/O pins 0, 1, ... are bonded to.
# The device files number the bonded pins from 0 up instead.
_A, _B, _C = (1, 4, 6, 7), (0, 2, 5, 7), (0, 2, 3, 5)
_E, _F = (4, 6, 12, 14), (0, 2, 6, 10)
HALF_BONDED = {
    '4257': {0: _E, 3: _E, 4: _F, 7: _E, 8: _E, 11: _E, 12: _F, 15: _E},
    '4258': {b: tuple(range(0, 16, 2)) for b in (0, 3, 4, 7, 8, 11, 12, 15)},
    '4385': {0: _A, 4: _B, 7: _C, 11: _A, 12: _A, 16: _B, 19: _C, 23: _A},
    '4515': {0: _A, 4: _B, 11: _C, 15: _A, 16: _A, 20: _B, 27: _C, 31: _A},
}


def bond(name, io_pins, ios):
    """Put the pins of half-bonded blocks on their die I/O cells."""
    table = HALF_BONDED.get(re.search(r'mach(\d+)', name.split('/')[-1]).group(1), {})
    result = list(io_pins)
    for b in range(len(io_pins) // ios):
        block = io_pins[b * ios:(b + 1) * ios]
        bonded = [p for p in block if p]
        if 0 < len(bonded) < ios:
            assert block[:len(bonded)] == bonded and len(table[b]) == len(bonded), (name, b)
            result[b * ios:(b + 1) * ios] = [0] * ios
            for k, pin in enumerate(bonded):
                result[b * ios + table[b][k]] = pin
        else:
            assert b not in table, (name, b)
    return result


# Dies with one macrocell per I/O cell: no input registers, no zero-hold
# bit. Only the 32/32 die has its slew bits from I/O cell 0 up.
ONE_TO_ONE = {'32/32', '64/64', '256'}
WIDTH = 80          # fuses per row; columns 66-79 are the x field


def block_name(block):
    """Block names: A to P, then AX to PX on the 384 and 512 dies."""
    return chr(65 + block % 16) + ('X' if block >= 16 else '')
CLOCK_BITS = (3, 7, 9, 11)  # x-field bits of block clock configuration 0..3


def geometry(die):
    """Fuse addresses of a die: per block the mux select fuses
    [mux][select], the product rows, the macrocell words and the clock
    bits, plus the JEDEC sections (note, start, rows, row width), the
    fuse count and the number of product rows per block."""
    blocks = []
    if die == '96/48':
        # Each block is 97 rows: 7 CSM rows (selects 0-6 in row j on the
        # even column, selects 7-13 in row 13 - j on the odd column; clock
        # bits in row 0), then the 64/32 product array.
        sections = []
        for b in range(6):
            base = 97 * WIDTH * b
            rows = [base + (7 + r) * WIDTH for r in range(90)]
            blocks.append(dict(
                mux=[[base + (s if s < 7 else 13 - s) * WIDTH + 2 * m + (s >= 7) for s in range(14)]
                     for m in range(33)],
                rows=rows,
                cells=[rows[11 * (c // 2) + 5 * (c % 2) + 5] + 66 for c in range(16)],
                clock=[base + 66 + bit for bit in CLOCK_BITS]))
            sections += [(f'Central Switch Matrix for BLOCK {chr(65 + b)}', base, 7, WIDTH),
                         (f'Non-CSM fuses for BLOCK {chr(65 + b)}', base + 7 * WIDTH, 90, WIDTH)]
        return blocks, sections, 6 * 97 * WIDTH, 90
    if die in PAIRED:
        # Pairs of blocks share a CSM of one row per select (select j of
        # mux m in row selects - 1 - j, column 2m + the block's parity),
        # followed by one body per block: 90 product rows, the four clock
        # bits and the 16 macrocell words. The block on the even column
        # owns the first body.
        count, muxes, selects, rows, parity = PAIRED[die]
        columns = 2 * muxes
        body = rows * columns + 4 + 16 * 14
        pair = selects * columns + 2 * body
        sections = []
        for q in range(count // 2):
            base = pair * q
            members = sorted((2 * q, 2 * q + 1), key=lambda b: parity[b])
            sections.append((f'Central Switch Matrix for BLOCKS {block_name(2 * q)} and {block_name(2 * q + 1)}',
                             base, selects, columns))
            for index, b in enumerate(members):
                start = base + selects * columns + index * body
                sections += [(f'Product Term Array for BLOCK {block_name(b)}', start, rows, columns),
                             (f'Clock configuration for BLOCK {block_name(b)}', start + rows * columns, 1, 4),
                             (f'Macrocells for BLOCK {block_name(b)}', start + rows * columns + 4, 16, 14)]
        for b in range(count):
            base = pair * (b // 2)
            start = base + selects * columns + parity[b] * body
            blocks.append(dict(
                mux=[[base + (selects - 1 - s) * columns + 2 * m + parity[b] for s in range(selects)]
                     for m in range(muxes)],
                rows=[start + r * columns for r in range(rows)],
                cells=[start + rows * columns + 4 + 14 * c for c in range(16)],
                clock=[start + rows * columns + k for k in range(4)]))
        return blocks, sorted(sections, key=lambda s: s[1]), count // 2 * pair, rows
    if die == '64/32':
        # Two halves of 189 rows. Rows 0-8 of a half hold the CSMs of two
        # blocks (even columns, clock bits in row 0; odd columns, clock bits
        # in row 8); rows 9-98 and 99-188 the product arrays of two blocks,
        # macrocell words in the x field of each cluster's last row.
        half = 189 * WIDTH
        # block: (CSM half, column parity, product half, second array)
        place = {0: (0, 0, 0, 0), 1: (1, 0, 0, 1), 2: (1, 1, 1, 0), 3: (0, 1, 1, 1)}
        for b in range(4):
            csm_half, parity, pt_half, second = place[b]
            rows = [pt_half * half + (9 + 90 * second + r) * WIDTH for r in range(90)]
            blocks.append(dict(
                mux=[[csm_half * half + s * WIDTH + 2 * m + parity for s in range(9)] for m in range(33)],
                rows=rows,
                cells=[rows[11 * (c // 2) + 5 * (c % 2) + 5] + 66 for c in range(16)],
                clock=[csm_half * half + 8 * parity * WIDTH + 66 + bit for bit in CLOCK_BITS]))
        sections = [('Interleaved Central Switch Matrices for BLOCKS A and D', 0, 9, WIDTH),
                    ('Non-CSM fuses for BLOCK A', 9 * WIDTH, 90, WIDTH),
                    ('Non-CSM fuses for BLOCK B', 99 * WIDTH, 90, WIDTH),
                    ('Interleaved Central Switch Matrices for BLOCKS B and C', half, 9, WIDTH),
                    ('Non-CSM fuses for BLOCK C', half + 9 * WIDTH, 90, WIDTH),
                    ('Non-CSM fuses for BLOCK D', half + 99 * WIDTH, 90, WIDTH)]
        return blocks, sections, 378 * WIDTH, 90
    if die == '64/64':
        # The logical device has no fuse map of its own: the fitter encodes
        # only the physical die. Two 32/32 halves with 13 CSM rows each give
        # its placement a consistent one.
        sections = []
        for b in range(4):
            half = 209 * WIDTH * (b // 2)
            rows = [half + (13 + 98 * (b % 2) + r) * WIDTH for r in range(98)]
            blocks.append(dict(
                mux=[[half + s * WIDTH + 2 * m + b % 2 for s in range(13)] for m in range(33)],
                rows=rows,
                cells=[rows[6 * c + 5] + 66 for c in range(16)],
                clock=[half + 12 * (b % 2) * WIDTH + 66 + bit for bit in CLOCK_BITS]))
        for h in range(2):
            first, second = block_name(2 * h), block_name(2 * h + 1)
            sections += [(f'Interleaved Central Switch Matrices for BLOCKS {first} and {second}', 209 * WIDTH * h, 13, WIDTH),
                         (f'Non-CSM fuses for BLOCK {first}', (209 * h + 13) * WIDTH, 98, WIDTH),
                         (f'Non-CSM fuses for BLOCK {second}', (209 * h + 111) * WIDTH, 98, WIDTH)]
        return blocks, sections, 418 * WIDTH, 98
    assert die == '32/32'
    # Rows 0-5: CSMs of both blocks (A even, B odd columns; clock bits in
    # rows 0 and 5). Rows 6-103 and 104-201: product arrays, 6 rows per
    # macrocell (output enable, then the cluster), macrocell word in the
    # x field of the cluster's last row, block reset and preset last.
    for b in range(2):
        rows = [(6 + 98 * b + r) * WIDTH for r in range(98)]
        blocks.append(dict(
            mux=[[s * WIDTH + 2 * m + b for s in range(6)] for m in range(33)],
            rows=rows,
            cells=[rows[6 * c + 5] + 66 for c in range(16)],
            clock=[5 * b * WIDTH + 66 + bit for bit in CLOCK_BITS]))
    sections = [('Interleaved Central Switch Matrices for BLOCKS A and B', 0, 6, WIDTH),
                ('Non-CSM fuses for BLOCK A', 6 * WIDTH, 98, WIDTH),
                ('Non-CSM fuses for BLOCK B', 104 * WIDTH, 98, WIDTH)]
    return blocks, sections, 202 * WIDTH, 98


def muxes(text):
    """The CSM input list of each mux, in select order."""
    lines = text[text.index('muxes followed by signals going through the mux'):].split('\n')[1:]
    lines = lines[:next(i for i, line in enumerate(lines) if '===>' in line)]
    if not any('"Mux [' in line for line in lines):
        # Logical device files give each list as its length, then the inputs.
        values = [int(value) for line in lines for value in line.split()]
        result = []
        while values:
            count, values = values[0], values[1:]
            result.append(values[:count])
            values = values[count:]
        return result
    result = []
    for line in lines:
        if '"Mux [' in line:
            result.append([])
        elif result and line.strip():
            result[-1].extend(int(value) for value in line.split())
    return result


def section(text, title):
    return re.search(r'===> ' + title + r'[^\n]*\n(.*?)\n[^\n]*===>', text, re.S).group(1)


def parse(path):
    text = path.read_text(encoding='latin-1').replace('\r', '')
    pins = int(re.search(r'Device Dimensions"\s*\n\s*(\d+)', text).group(1))
    io_pins, wanted = [], 0
    for line in section(text, 'Block/relative IO pin to Absolute pin table').split('\n'):
        if '<blk' in line:
            wanted = int(line.split()[0])
            continue
        for value in re.sub(r'"[^"]*"', '', line).split():
            if wanted:
                io_pins.append(int(value) + 1)
                wanted -= 1
    records = [list(map(int, fields)) for line in section(text, 'Pin Connection Information').split('\n')
               if (fields := re.sub(r'"[^"]*"', '', line).split())]
    assert len(records) == pins, path
    dedicated, sources, clocks, supply = [], [], [], []
    for index, record in enumerate(records):
        pin, kind = index + 1, record[0]
        if kind in (7, 8):
            dedicated.append(pin)
            sources.append(record[1])
        if kind in (6, 8):
            clocks.append(pin)
        if kind in (1, 2):
            supply.append(f"{'GND' if kind == 1 else 'VCC'}:{pin}")
    # The ball tables of array packages name CLK0..CLK3, the hardware clock
    # order. Other packages list the clock pins in pin order; see
    # package_clocks() for the ones whose hardware order differs.
    names = {int(m[3]): m[2] for m in re.finditer(r'^\s*([A-Z]+\d+)\s+(\S+)\s+"pin\s+(\d+)"', text, re.M)}
    balls = re.findall(r'^\s*([A-Z]+\d+)\s+(\S+)(?:\s+"([^"]*)")?\s*$', text[:text.index('===> Absolute')], re.M)
    if not names and len(balls) == pins:
        names = {index + 1: ball[2] or ball[1] for index, ball in enumerate(balls)}
    named = {int(m[1]): pin for pin, name in names.items() if (m := re.search(r'CLK(\d)', name))}
    if named:
        assert sorted(named.values()) == sorted(clocks), path
        clocks = [named[index] for index in range(len(named))]
    return pins, io_pins, dedicated, sources, clocks, supply


def die_clocks(die):
    """Clock pins of a die's original package, in hardware order."""
    tables = (ROOT / 'src/device_family_tables.inc').read_text()
    source = 'MACH445' if die == 'MACH446' else die
    record = tables[tables.index('{"' + source + '",'):]
    record = record[:record.index('\n{"', 1) if '\n{"' in record[1:] else None]
    lists = re.findall(r'\{([\d,]*)\}', record)
    # The record ends with the dedicated pins, their sources, the clock pins,
    # the PHY prefix, two counts and the constraint indices.
    return [int(value) for value in lists[-3].split(',')], [int(value) for value in lists[-5].split(',')]


def package_clocks(pins, clocks):
    """Clocks in the hardware order of an original package with the same pins.

    The 208-pin packages put their clock pins where MACH465 has them, but
    their hardware order 187, 74, 83, 178 is not pin order."""
    tables = (ROOT / 'src/device_family_tables.inc').read_text()
    for die, count in re.findall(r'^\{"(MACH\d+)",(\d+),', tables, re.M):
        original_clocks, _ = die_clocks(die)
        if int(count) == pins and sorted(original_clocks) == sorted(clocks):
            return original_clocks
    return clocks


def main():
    data = Path(sys.argv[1])
    layouts = ['// Generated by tools/generate_lattice_tables.py from ispLEVER device files.',
               '// device, die, pins, pull-up, I/O pins, dedicated pins, their sources, clock pins']
    frontend = ['// Generated by tools/generate_lattice_tables.py from ispLEVER device files.']
    for device, (die, name, pull_up) in PACKAGES.items():
        pins, io_pins, dedicated, sources, clocks, supply = parse(data / f'{name}.dev')
        original_clocks, original_dedicated = die_clocks(die)
        if sorted(clocks) == sorted(original_clocks) and dedicated == original_dedicated:
            clocks = original_clocks  # the die's own package
        def array(values):
            return '{' + ','.join(map(str, values)) + '}'
        layouts.append(f'{{"{device}","{die}",{pins},{str(pull_up).lower()},{array(io_pins)},{array(dedicated)},'
                       f'{array(sources)},{array(clocks)}}},')
        frontend.append(f'{{"{device}",{{{pins},"{" ".join(supply)}"}}}},')
    dies = ['// Generated by tools/generate_lattice_tables.py from ispLEVER device files and the dies\' fuse maps.',
            '// device, rule die, pins, blocks, mux inputs, rows, fuses, zero-hold bit, pull-up, I/O pins,',
            '// dedicated pins, their sources, clock pins, mux inputs, select fuses, row and word addresses,',
            '// clock bits, JEDEC sections']
    entries = [(device, (die, rule, name, pull_up), '') for device, (die, rule, name, pull_up) in DIES.items()]
    entries += [(device, ('64/64', 'MACH355', name, pull_up), physical)
                for device, (physical, name, pull_up) in LOGICAL.items()]
    for device, (die, rule, name, pull_up), physical in entries:
        path = data / f'{name}.dev'
        pins, io_pins, dedicated, sources, clocks, supply = parse(path)
        wiring = muxes(path.read_text(encoding='latin-1').replace('\r', ''))
        # The small dies have four block clocks but two clock pins: GCLK2 is
        # tied to the GCLK0 pin and GCLK3 to the GCLK1 pin.
        if len(clocks) == 2:
            clocks = clocks * 2
        clocks = package_clocks(pins, clocks)
        blocks, sections, fuses, rows = geometry(die)
        slots = len(wiring[0])
        assert len(wiring) == len(blocks[0]['mux']) and all(len(mux) == slots for mux in wiring), device
        assert len(io_pins) % len(blocks) == 0, device
        io_pins = bond(name, io_pins, len(io_pins) // len(blocks))
        owned = [a for blk in blocks for mux in blk['mux'] for a in mux]
        owned += [r + c for blk in blocks for r in blk['rows'] for c in range(2 * len(wiring))]
        owned += [w + bit for blk in blocks for w in blk['cells'] for bit in range(14)]
        owned += [a for blk in blocks for a in blk['clock']]
        assert len(owned) == len(set(owned)) and max(owned) < fuses, device
        # The JEDEC sections write every fuse once, in order.
        position = 0
        for _, start, count, width in sections:
            assert start == position, (device, start)
            position += count * width
        assert position == fuses, device
        def array(values):
            return '{' + ','.join(map(str, values)) + '}'
        flat = lambda key: [a for blk in blocks for item in blk[key] for a in (item if isinstance(item, list) else [item])]

        def runs(values):
            """Arithmetic runs {start, count, step} that spell out values."""
            result, i = [], 0
            while i < len(values):
                step = values[i + 1] - values[i] if i + 1 < len(values) else 1
                n = 1
                while i + n < len(values) and values[i + n] - values[i + n - 1] == step:
                    n += 1
                result.append(f'{{{values[i]},{n},{step}}}')
                i += n
            return '{' + ','.join(result) + '}'
        dies.append(f'{{"{device}","{rule}",{pins},{len(blocks)},{slots},{rows},{fuses},{str(die not in ONE_TO_ONE).lower()},{str(die == "32/32").lower()},{str(die == "256").lower()},'
                    f'{str(pull_up).lower()},{array(io_pins)},{array(dedicated)},{array(sources)},{array(clocks)},'
                    f'{array([s for mux in wiring for s in mux])},{runs(flat("mux"))},{runs(flat("rows"))},'
                    f'{runs(flat("cells"))},{runs(flat("clock"))},'
                    f'{{{",".join(f"{{{chr(34)}{n}{chr(34)},{s},{r},{w}}}" for n, s, r, w in sections)}}}'
                    + (f',"{physical}"' if physical else '') + '},')
        frontend.append(f'{{"{device}",{{{pins},"{" ".join(supply)}"}}}},')
    (ROOT / 'src/device_lattice_tables.inc').write_text('\n'.join(layouts) + '\n')
    (ROOT / 'src/device_lattice_dies.inc').write_text('\n'.join(dies) + '\n')
    (ROOT / 'src/frontend_lattice_devices.inc').write_text('\n'.join(frontend) + '\n')


if __name__ == '__main__':
    main()
