#!/usr/bin/env python3
"""Generate the device tables of the MACH 5 parts.

usage: generate_mach5_tables.py DAT_DIR CONFIG_DIR [--check TABLES.json]

DAT_DIR is the `dat` directory of a MACH 5 device database, which holds
`mach5/` and `mach5a/` device files. CONFIG_DIR is its `config` directory,
which holds the part lists m5.sds, m5a.sds and m5lv.sds. A part list
names the device file of each part number; a device file describes one die
in one package.
The switch matrices are read from the device files of a die, which must
agree, and the pin tables from each device file. Only the PHY file beside
a device file tells its JTAG pins from unconnected ones. The script writes
src/device_mach5_tables.inc, src/device_mach5_packages.inc and
src/device_mach5_parts.inc.

With --check the switch matrices are also compared with a JSON dump of the
same tables (keys G, level1, level2, clock, clock_segment and level3), and
the script fails if an entry differs.
"""
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
PART_LISTS = ('m5.sds', 'm5a.sds', 'm5lv.sds')
# Rows of the part lists that contradict the other speed grades of their
# part type and package letter. The first two name the TQFP package under
# the letter of the PQFP; the third names the device file of the PQFP part
# under the letter of the TQFP.
MISTAKEN = {'M5-128/68-20YI', 'M5-192/68-20YI', 'M5-192/68-7VC'}
# Device files that exchange a ground pin and a supply pin: (pin the file
# calls ground, pin it calls supply). mach128100.dev does so against its own
# PHY file, the other dies of the 100-pin PQFP and the data sheet.
EXCHANGED_SUPPLY = {'mach128100': (65, 67)}

SEGMENT_LINES = 128     # block-interconnect lines of a segment
# Steering options of the device files: the clusters a macrocell can take,
# relative to its own, and the option of each macrocell of a block.
# src/device_mach5.cpp states the same rule.
STEERING = ([-3, -2, -1, 0, 1, 2, 3, 4], [-4, -3, -2, -1, 0, 1, 2, 3])
STEERING_OPTION = [0, 0, 0, 0, 1, 1, 1, 1] * 2
# Rows of an array package, without the letters that ball names skip.
BALL_ROWS = 'A B C D E F G H J K L M N P R T U V W Y AA AB AC AD AE AF'.split()
BALL_RINGS = 4
JTAG_NAMES = ('TDI', 'TCK', 'TMS', 'TDO')


def numbers(line):
    """The numbers of a line, without its quoted remarks."""
    return [int(value) for value in re.sub(r'"[^"]*"', ' ', line).split()]


def ball_names(pins):
    """Ball names of an array package in pin order: the outer four rings of
    a square grid, column by column from the highest number down, rows from
    A up. src/device_mach5.cpp states the same rule."""
    size = next(n for n in range(2 * BALL_RINGS, len(BALL_ROWS) + 1) if n * n - (n - 2 * BALL_RINGS) ** 2 == pins)
    edge = lambda index: index < BALL_RINGS or index >= size - BALL_RINGS
    return [f'{BALL_ROWS[row]}{column}' for column in range(size, 0, -1) for row in range(size)
            if edge(row) or edge(column - 1)]


def parse(path):
    """One device file: the die's switch matrices and the package's pins."""
    lines = path.read_text(encoding='latin-1').replace('\r', '').split('\n')

    def find(title, start=0):
        return next(i for i in range(start, len(lines)) if title in lines[i])

    def table(start, count, width):
        """`count` rows of `width` numbers, each row led by its length."""
        rows = [numbers(line) for line in lines[start:start + count]]
        assert all(row[0] == width and len(row) == width + 1 for row in rows), (path, start)
        return [row[1:] for row in rows]

    pins, blocks = numbers(lines[find('Device Dimensions') + 1])
    # Array packages give no block count here; they list their balls.
    balls = [(m[1], m[2], int(m[3])) for line in lines[:find('Absolute to Block/relative IO pin table')]
             if (m := re.match(r'\s*([A-Z]+\d+)\s+(\S+)\s+"pin\s+(\d+)"', line))]
    assert (blocks == -1) == bool(balls), path

    segments = numbers(lines[find('<Number of segments>')])[0]
    assert all(numbers(lines[find(f'Seg [{s:2}] has')])[0] == 4 for s in range(segments)), path
    assert numbers(lines[find('<Number of segment lines>')])[0] == SEGMENT_LINES, path
    interconnect = numbers(lines[find('<Number of intersegment lines>')])[0]
    assert numbers(lines[find('Total number of blocks in this device')])[0] == 4 * segments, path
    assert blocks in (-1, 4 * segments), path
    blocks = 4 * segments

    # Sources 0-127 are the level-2 elements of the four blocks of a
    # segment, 128-131 the clock pins.
    start = find('Level 1 source to Level 2 segment information')
    assert numbers(lines[start + 1]) == [132], path
    sources = table(start + 2, 132, 3)
    level2, clock = sources[:128], sources[128:]
    level3 = []     # [segment][line]
    for segment in range(segments):
        start = find(f'Level 3 source to Segment {segment} Level 2 dest information')
        assert numbers(lines[start + 1]) == [segment, interconnect], path
        level3.append(table(start + 2, interconnect, 3))
    level1 = []     # [32 * block of the segment + mux]
    for position in range(4):
        start = find(f'MUX-SIG data type [{position:2}]')
        for mux in range(32):
            start = find(f'"Mux [{mux:3}]"', start)
            assert numbers(lines[start]) == [7], path
            level1.append(numbers(lines[start + 1]))
            assert len(level1[-1]) == 7, path
    assert f'MUX-SIG data type [{4:2}]' not in '\n'.join(lines), path
    for row in level1 + level2 + clock + [row for rows in level3 for row in rows]:
        assert all(0 <= line < SEGMENT_LINES for line in row) and len(set(row)) == len(row), path

    # The tables hold pin indices from 0; the remarks of the first one
    # count one too low.
    start = find('Block/relative IO pin to Absolute pin table') + 1
    relative = []   # [block][relative I/O pin] -> pin
    while len(relative) < blocks:
        if '<blk' in lines[start]:
            count, row = numbers(lines[start])[0], []
            while len(row) < count:
                start += 1
                row += numbers(lines[start])
            assert len(row) == count, path
            relative.append([value + 1 for value in row])
        start += 1
    start = find('Absolute to Block/relative IO pin table') + 1
    absolute = [numbers(line) for line in lines[start:find('===>', start)] if line.strip()]
    assert len(absolute) == pins, path
    for index, row in enumerate(absolute):
        if row[0] == 2:
            assert relative[row[1]][row[2]] == index + 1, (path, index)
        else:
            assert row == [0] and all(index + 1 not in block for block in relative), (path, index)

    # PIN_OMX: the pad, and with it the macrocell, of each relative I/O pin.
    start = find('PIN_OMX data: which nodes go to an IO pin')
    pads = [0] * (16 * blocks)      # [16 * block + pad] -> pin, 0 when not bonded out
    for block in range(blocks):
        start = find(f'"Block [{block}] ', start)
        assert numbers(lines[start]) == [block, len(relative[block])], (path, block)
        for index, pin in enumerate(relative[block]):
            count, pad = numbers(lines[start + 1 + index])
            assert count == 1 and 0 <= pad < 16 and not pads[16 * block + pad], (path, block, index)
            pads[16 * block + pad] = pin

    # Pin records: 1 ground, 2 supply, 3 I/O pin, 8 clock pin with its
    # level-1 source and the segment it enters, 9 JTAG or unconnected.
    start = find('Pin Connection Information') + 1
    records = [numbers(line) for line in lines[start:find('===>', start)] if line.strip()]
    assert len(records) == pins and all(record[0] in (1, 2, 3, 8, 9) for record in records), path
    kind = lambda wanted: [index + 1 for index, record in enumerate(records) if record[0] == wanted]
    assert sorted(kind(3)) == sorted(pin for pin in pads if pin), path
    clocks = {record[1] - 128: (index + 1, record[2]) for index, record in enumerate(records) if record[0] == 8}
    assert sorted(clocks) == [0, 1, 2, 3] and len(kind(8)) == 4, path
    clock_pins = [clocks[k][0] for k in range(4)]
    clock_segments = [clocks[k][1] for k in range(4)]
    assert all(segment < segments for segment in clock_segments), path

    # The cluster steering of every block must be the one that
    # src/device_mach5.cpp implements.
    start = 0
    for block in range(blocks):
        start = find('<steering types>', start) + 1
        assert numbers(lines[start])[4] == 2, (path, block)
        for option in range(2):
            start = find(f'Steering Option [{option:3}]', start)
            assert numbers(lines[start]) == [8] and numbers(lines[start + 1]) == STEERING[option], (path, block)
        start = find('Macrocell initializers', start) + 1
        assert [numbers(line)[0] for line in lines[start:start + 16]] == STEERING_OPTION, (path, block)

    jtag = None
    if balls:
        # The ball table names every ball's use; it must agree with the
        # tables above.
        assert [ball[2] for ball in balls] == list(range(1, pins + 1)), path
        assert [ball[0] for ball in balls] == ball_names(pins), path
        use = {pin: name for _, name, pin in balls}
        named = lambda *names: sorted(pin for pin in use if use[pin] in names)
        assert named('GND') == kind(1) and named('VCC') == kind(2), path
        assert named('NC', *JTAG_NAMES) == kind(9), path
        assert [named(f'CLK{k}') for k in range(4)] == [[pin] for pin in clock_pins], path
        for index, pin in enumerate(pads):
            if pin:
                block, pad = divmod(index, 16)
                assert use[pin] == f'{block // 4}{"ABCD"[block % 4]}{pad:02}', (path, pin)
        jtag = named(*JTAG_NAMES)
        assert len(jtag) == 4, path
    return dict(pins=pins, segments=segments, interconnect=interconnect, level1=level1, level2=level2, clock=clock,
                clock_segments=clock_segments, level3=level3, pads=pads, clock_pins=clock_pins, ground=kind(1),
                supply=kind(2), quiet=kind(9), jtag=jtag, array=bool(balls))


def listed_jtag_pins(path, supply_count):
    """The four JTAG pins that a PHY file lists: they follow its supply pins
    and precede eight flags, the clock pins and 26 more values."""
    values = [int(value) for value in path.read_text(encoding='latin-1').split()]
    clocks = values[-38:-26]
    assert clocks[1::3] == [0xffffffff] * 4 and clocks[2::3] == [0, 1, 2, 3], path
    end = len(values) - 46 - supply_count
    return sorted(values[end - 4:end])


def read_parts(config):
    """The part lists: (family, part type, package letter, package, device
    file directory, device file) of each part type and package letter."""
    parts, skipped = [], set()
    for name in PART_LISTS:
        text = (config / name).read_text(encoding='latin-1').replace('\r', '')
        directory = re.search(r'^DieName=(\S+)', text, re.M).group(1)
        family = re.search(r'^PkgName=(\S+)', text, re.M).group(1)
        rows, mistaken = {}, {}     # (part type, package letter) -> {(package, device file)}
        section = text[text.index('[Generic Devices]'):text.index('[Device Families]')]
        for number, fields in re.findall(r'^([^;\s=]+)=(\S+)$', section, re.M):    # ';' starts a remark
            file, _, part_type, _, package, _, _, _ = fields.split(',')
            m = re.fullmatch(re.escape(part_type) + r'-\d+([A-Z])[CI]', number)
            assert m and part_type.startswith(family + '-'), number
            skipped |= {number} & MISTAKEN
            (mistaken if number in MISTAKEN else rows).setdefault((part_type, m[1]), set()).add((package, file))
        for (part_type, letter), found in rows.items():
            # The speed grades of a part agree, and a mistaken row differs.
            (package, file), = found
            assert (package, file) not in mistaken.get((part_type, letter), ()), (part_type, letter)
            parts.append((family, part_type, letter, package, directory, file))
    assert skipped == MISTAKEN, MISTAKEN - skipped
    return parts


def die_order(part):
    """Part types by macrocells, I/O pins and package letter."""
    macrocells, ios = re.search(r'-(\d+)/(\d+)$', part[1]).groups()
    return int(macrocells), int(ios), part[2]


def wrap(values, indent, width=118):
    """A braced list of numbers on lines of at most `width` columns."""
    lines, line = [], indent + '{'
    for index, value in enumerate(values):
        item = f'{value}' + (',' if index + 1 < len(values) else '}')
        if len(line) + len(item) + 1 > width:
            lines.append(line.rstrip())
            line = indent + ' '
        line += item + ' '
    return '\n'.join(lines + [line.rstrip()])


def flat(rows):
    return [value for row in rows for value in row]


def check(dies, reference):
    """Compare the switch matrices with a JSON dump of the same tables."""
    compared = agreed = 0
    failed = False

    def compare(name, ours, theirs):
        nonlocal compared, agreed, failed
        ours, theirs = list(ours), list(theirs)
        equal = sum(a == b for a, b in zip(ours, theirs))
        compared += len(ours)
        agreed += equal
        failed |= equal != len(ours) or len(ours) != len(theirs)
        print(f'{name}: {len(ours)} entries compared, {equal} equal')

    first = next(iter(dies.values()))
    compare('level 1', flat(first['level1']), flat(reference['level1']))
    compare('level 2', flat(first['level2']), flat(reference['level2']))
    for segments, die in sorted(dies.items()):
        key = str(segments)
        # The dump has one clock table for two segments and one for more.
        compare(f'{segments} segments, clock lines', flat(die['clock']),
                flat(reference['clock']['2' if segments == 2 else '3']))
        compare(f'{segments} segments, clock segments', die['clock_segments'], reference['clock_segment'][key])
        compare(f'{segments} segments, segment-interconnect lines', [die['interconnect']], [reference['G'][key]])
        # The dump lists level 3 by line, then by segment.
        compare(f'{segments} segments, level 3', flat(flat(die['level3'])),
                [value for segment in range(segments) for line in reference['level3'][key] for value in line[segment]])
    failed |= sorted(reference['level3']) != sorted(str(segments) for segments in dies)
    print(f'total: {compared} entries compared, {agreed} equal')
    return not failed


def main():
    arguments = sys.argv[1:]
    reference = None
    if '--check' in arguments:
        index = arguments.index('--check')
        reference = json.loads(Path(arguments[index + 1]).read_text())
        del arguments[index:index + 2]
    if len(arguments) != 2:
        sys.exit(__doc__)
    data, config = Path(arguments[0]), Path(arguments[1])

    parts = sorted(read_parts(config), key=lambda part: (PART_LISTS.index(part[0].lower() + '.sds'), die_order(part)))
    # A device is a die in a package: one device file, which the part
    # lists of several families may name.
    devices, sources = {}, {}
    for _, _, _, _, directory, file in parts:
        path = data / directory / f'{file}.dev'
        if file in sources:
            assert sources[file].read_bytes() == path.read_bytes(), file
        else:
            sources[file] = path
            devices[file] = parse(path)
    names = sorted(devices, key=lambda file: (devices[file]['segments'], file))

    # JTAG pins. The device files give JTAG and unconnected pins the same
    # record, and only array packages name them. The PHY file of a device
    # lists its four JTAG pins. Two of these lists (phy_128101.dat and
    # phy_256105.dat) name a ground pin, so a package takes the list on
    # which its other PHY files agree; that one names only pins of the
    # shared record on every die.
    packages = {}
    for file in names:
        device = devices[file]
        listed = listed_jtag_pins(sources[file].with_name(f'phy_{file[4:]}.dat'), len(device['supply']))
        if set(listed) <= set(device['quiet']):
            packages.setdefault(file[-3:], set()).add(tuple(listed))
    for file in names:
        device = devices[file]
        (listed,) = packages[file[-3:]]
        assert set(listed) <= set(device['quiet']) and device['jtag'] in (None, list(listed)), file
        assert len(device['quiet']) > 4 or device['quiet'] == list(listed), file
        device['jtag'] = list(listed)

    # A package has the same pinout on every die: the same I/O, clock, JTAG,
    # ground and supply pins.
    for file, (ground, supply) in EXCHANGED_SUPPLY.items():
        device = devices[file]
        assert ground in device['ground'] and supply in device['supply'], file
        device['ground'] = sorted(set(device['ground']) - {ground} | {supply})
        device['supply'] = sorted(set(device['supply']) - {supply} | {ground})
    pinouts = {}
    for file in names:
        device = devices[file]
        pinout = (device['pins'], sorted(pin for pin in device['pads'] if pin), device['clock_pins'], device['jtag'],
                  device['ground'], device['supply'])
        assert pinouts.setdefault(file[-3:], pinout) == pinout, file

    # The device files of a die hold the same switch matrices. Levels 1
    # and 2 are the same on every die.
    dies = {}
    for file in names:
        device = devices[file]
        die = dies.setdefault(device['segments'], device)
        for key in ('interconnect', 'level1', 'level2', 'clock', 'clock_segments', 'level3'):
            assert device[key] == die[key], (file, key)
        macrocells = int(re.fullmatch(r'mach(\d+)\d{3}', file).group(1))
        assert macrocells == 64 * device['segments'], file
    first = next(iter(dies.values()))
    assert all(die['level1'] == first['level1'] and die['level2'] == first['level2'] for die in dies.values())
    if reference is not None and not check(dies, reference):
        sys.exit('the switch matrices differ from the dump')

    header = '// Generated by tools/generate_mach5_tables.py from the MACH 5 device files.'
    tables = [header,
              '// Level 1: the seven block-interconnect lines of each array-input mux,',
              '// [block of the segment][mux][select].',
              wrap(flat(first['level1']), ''), ',',
              '// Level 2: the three block-interconnect lines each source element can drive,',
              '// [block of the segment][element][select].',
              wrap(flat(first['level2']), ''), ',',
              '// Dies: macrocells, segments, segment-interconnect lines, the segment each clock pin enters,',
              '// the block-interconnect lines of that segment a clock pin can drive [clock][select], and',
              '// level 3: the block-interconnect lines of each segment-interconnect line [segment][line][select].',
              '{']
    for segments, die in sorted(dies.items()):
        tables += [f'{{{64 * segments}, {segments}, {die["interconnect"]}, {wrap(die["clock_segments"], "")}, '
                   f'{wrap(flat(die["clock"]), "")},',
                   wrap(flat(flat(die['level3'])), ' ') + '},']
    tables.append('},')

    layouts = [header,
               '// device, macrocells of the die, pins, array package, pins of the I/O pads [16 * block + pad]',
               '// (0: not bonded out), clock pins, JTAG pins, ground pins, supply pins']
    for file in names:
        device = devices[file]
        layouts += [f'{{"{file.upper()}", {64 * device["segments"]}, {device["pins"]}, {str(device["array"]).lower()},',
                    wrap(device['pads'], ' ') + ',',
                    f' {wrap(device["clock_pins"], "")}, {wrap(device["jtag"], "")},',
                    wrap(device['ground'], ' ') + ',',
                    wrap(device['supply'], ' ') + '},']

    listing = [header, '// family, part type, package letter, package, device']
    listing += [f'{{Mach5Family::{family}, "{part_type}", \'{letter}\', "{package}", "{file.upper()}"}},'
                for family, part_type, letter, package, _, file in parts]

    (ROOT / 'src/device_mach5_tables.inc').write_text('\n'.join(tables) + '\n')
    (ROOT / 'src/device_mach5_packages.inc').write_text('\n'.join(layouts) + '\n')
    (ROOT / 'src/device_mach5_parts.inc').write_text('\n'.join(listing) + '\n')


if __name__ == '__main__':
    main()
