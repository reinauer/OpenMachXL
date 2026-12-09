#!/usr/bin/env python3
"""The placement report and the timing report of MACH 5 fits.

`machfitr NAME.pla OPTION... --fitter-reports DIR` writes DIR/NAME.PRD and
DIR/NAME.TAL beside the fitter report, and so does `machxl --emit-jedec
NAME.pds --fitter-reports DIR` for a source that names a MACH 5 part.

The test compares both reports of a few small cases of
tests/mach5-reference/manifest.json with stored texts,
tests/mach5-reports/NAME.PRD and NAME.TAL, line for line from the first
ruled line on; the lines above it name the program and the date. This
program wrote the stored texts: `mach5_place_report.py MACHFITR MACHXL
--update` writes them again.

Every case is then checked against its placement. The pins, the macrocells
of buried signals, the clusters, the clock lines and control terms, the
source and the line of every array input, and the lines of the block
interconnect and of the segment interconnect that the report shows are
exactly what the records of the placement state, and every route that the
report draws from an array input back to its source goes over lines that
the placement gives that signal. The timing report gives a route the level
that its way in the placement report has.

An automatic fit is checked in the same way twice: against the placement
that the fit saves, and against the placement that
tools/mach5_placement.py reads back from the JEDEC file of the fit. The
reports of a source are checked against the placement that `machxl` saves
and against the pins that the source states.
A fit that is refused writes neither report and removes those of an
earlier fit.
"""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
fitter = Path(sys.argv[1]).resolve()
machxl = Path(sys.argv[2]).resolve()
update = '--update' in sys.argv[3:]
corpus = ROOT / 'tests/mach5-reference'
stored = ROOT / 'tests/mach5-reports'
manifest = json.loads((corpus / 'manifest.json').read_text())
STORED = ('cks4', 'pwr5', 'lle2', 'ptc3')
BAR, DASH = '=' * 75, '-' * 75
failures = []


def check(condition, message):
    if not condition:
        failures.append(message)
        print('FAIL', message)


def body(text):
    """A placement report from its first ruled line on."""
    return text[text.index(BAR):]


def tables(text):
    """The rows of every table of a placement report, by its title."""
    lines = text.split('\n')
    found, n = {}, 0
    while n + 2 < len(lines):
        if lines[n] == BAR and lines[n + 2] == BAR:
            title = ' '.join(lines[n + 1].split())
            rows = found.setdefault(title, [])
            n += 3
            while n < len(lines) and lines[n] not in (BAR, DASH):
                rows.append(lines[n])
                n += 1
        else:
            n += 1
    return found


def block_number(name):
    return int(name[:-1]) * 4 + 'ABCD'.index(name[-1])


def reported(text):
    """What a placement report states, as sets of the records of a placement."""
    records = {kind: set() for kind in ('Pin', 'Node', 'Cluster', 'PinClock', 'Clock', 'Control', 'Input', 'Feed',
                                        'Drive', 'Listen')}
    routes = []  # (block, signal, the lines of its way)
    for title, rows in tables(text).items():
        block = re.match(r'< Block \[(\d[A-D])\] > (.*)', title)
        segment = re.match(r'< Segment \[(\d)\] >', title)
        if title.endswith('Device Pin Assignments >'):
            for row in rows:
                fields = [field.strip() for field in row.split('|')]
                if len(fields) == 6 and fields[1] in ('I_O', 'CkIn') and fields[3] != '-':
                    records['Pin'].add((fields[0], fields[3]))
        elif block and block.group(2).startswith('Macrocell'):
            cells = {}
            for row in rows:
                fields = [field.strip() for field in row.split('|')]
                if fields[0].isdigit() and fields[1]:
                    cells[int(fields[0])] = fields[1]
                    if fields[2] == 'NOD':
                        records['Node'].add((16 * block_number(block.group(1)) + int(fields[0]) + 2, fields[1]))
            for row in rows:
                fields = [field.strip() for field in row.split('|')]
                to = re.match(r'4 to \[\s*(\d+)\]', fields[-1])
                if fields[0].isdigit() and to:
                    records['Cluster'].add((block.group(1), int(fields[0]), cells[int(to.group(1))]))
        elif block and block.group(2).startswith('Clock Lines'):
            for row in rows:
                line = re.match(r' Clock Lines? (\d)[^:]*: (\S+) ', row)
                fields = [field.strip() for field in row.split('|')]
                if line:
                    records['PinClock'].add((block.group(1), int(line.group(1)), line.group(2)))
                elif fields[0].isdigit():
                    name, clock, enable, set_reset, enabled = fields[1], *fields[3:7]
                    if clock.startswith('Line'):
                        records['Clock'].add((block.group(1), int(clock.split()[1]), name))
                    elif clock != '-':
                        records['Control'].add((block.group(1), clock, name, 'C'))
                    if enable != '-':
                        records['Control'].add((block.group(1), enable, name, 'CE'))
                    if set_reset != '-':
                        records['Control'].add((block.group(1), set_reset, name, 'SR'))
                    if enabled != '-':
                        records['Control'].add((block.group(1), enabled, name, 'OE'))
        elif block and block.group(2).startswith('Logic Array'):
            for row in rows:
                used = re.match(r'Mux(\d\d)\|\s*(\S+)\s+(Mcell|Pad|IO Pin|Clk Pin)\s+\S+ \| (.*)', row)
                if not used:
                    continue
                way = used.group(4).split(' <= ')
                line = 'Local' if way[0] == 'Local' else int(way[0].split()[1])
                records['Input'].add((block.group(1), int(used.group(1)), used.group(2), line))
                routes.append((block.group(1), used.group(2), way))
        elif segment:
            for row in rows:
                used = re.match(r'Ln(\d+)\|\s*(\S+)\s+(Mcell|Pad|IO Pin|Clk Pin|Long)\s+(\S+) \|', row)
                if not used:
                    continue
                where = (int(segment.group(1)), int(used.group(1)), used.group(2))
                if used.group(3) == 'Long':
                    records['Listen'].add((*where, int(used.group(4))))
                else:
                    records['Feed'].add((*where, {'Mcell': 'Cell', 'Pad': 'Pad', 'IO Pin': 'Pad', 'Clk Pin': 'Clock'}[used.group(3)]))
        elif title == 'Segment Interconnect Lines':
            for row in rows:
                used = re.match(r'Lg(\d+)\|\s*(\S+)\s+Seg (\d) Ln (\d+) \|', row)
                if used:
                    records['Drive'].add((int(used.group(1)), used.group(2), int(used.group(3)), int(used.group(4))))
    return records, routes


def stated(placement):
    """The records of a placement, in the form of `reported`."""
    records = {kind: set() for kind in ('Pin', 'Node', 'Cluster', 'PinClock', 'Clock', 'Control', 'Input', 'Feed',
                                        'Drive', 'Listen')}
    for line in placement.split('\n'):
        words = line.split(';')[0].split()
        if not words or words[0] not in records:
            continue
        kind, words = words[0], words[1:]
        if kind == 'Pin':
            records[kind].add((words[0], words[1]))
        elif kind == 'Node':
            records[kind].add((int(words[0]), words[1]))
        elif kind in ('Cluster', 'PinClock', 'Clock'):
            records[kind].add((words[0], int(words[1]), words[2]))
        elif kind == 'Control':
            name, function = words[2].rsplit('.', 1)
            records[kind].add((words[0], words[1], name, 'SR' if function in ('RE', 'PR') else function))
        elif kind == 'Input':
            records[kind].add((words[0], int(words[1]), words[2], 'Local' if words[3] == 'Local' else int(words[3])))
        elif kind == 'Feed':
            records[kind].add((int(words[0]), int(words[1]), words[2], words[3]))
        elif kind == 'Drive':
            records[kind].add((int(words[0]), words[1], int(words[2]), int(words[3])))
        elif kind == 'Listen':
            records[kind].add((int(words[0]), int(words[1]), words[2], int(words[3])))
    return records


def levels(way):
    return 1 if way[0] == 'Local' else 3 if len(way) > 1 else 2


def consistent(label, placement_report, timing_report, placement, pins=None):
    """Checks the two reports of a fit against the records of its placement.

    `pins` are the pins that the design states itself; the placement then has no places.
    """
    got, routes = reported(placement_report)
    expected = stated(placement)
    if pins is not None:
        expected['Pin'], expected['Node'] = pins, got['Node']
    for kind in expected:
        check(got[kind] == expected[kind],
              f'{label}: {kind} of the report and of the placement differ: '
              f'{sorted(got[kind] ^ expected[kind], key=str)[:4]}')
    # A route goes over lines that the placement gives the signal.
    for block, name, way in routes:
        segment = block_number(block) // 4
        if len(way) == 3:
            line, long, origin = int(way[0].split()[1]), int(way[1].split()[1]), way[2].split()
            check((segment, line, name, long) in expected['Listen'] and
                  (long, name, int(origin[1]), int(origin[3])) in expected['Drive'] and
                  any((int(origin[1]), int(origin[3]), name, source) in expected['Feed']
                      for source in ('Cell', 'Pad', 'Clock')),
                  f'{label}: the placement has no route {way} of {name} to block {block}')
        elif way[0] != 'Local':
            check(len(way) == 1 and any((segment, int(way[0].split()[1]), name, source) in expected['Feed']
                                        for source in ('Cell', 'Pad', 'Clock')),
                  f'{label}: the placement has no route {way} of {name} to block {block}')
    lines = timing_report.split('\n')
    start = lines.index('SIGNAL NAME       BLOCK  #levels') + 1
    timed = set()
    while lines[start].strip() and not lines[start].startswith('***'):
        name, block, count = lines[start].split()
        timed.add((name, block, int(count)))
        start += 1
    check(timed == {(name, block, levels(way)) for block, name, way in routes},
          f'{label}: the levels of the timing report are not those of the routes')
    check('TSU       TCO       TPD       TCR' in timing_report or 'recursive' in timing_report,
          f'{label}: the timing report has no delays')


def fit(work, name, pla, placement=None, options=()):
    """Fits a PLA in a new directory with --fitter-reports; returns the result and the directory."""
    work.mkdir()
    (work / f'{name}.pla').write_text(pla)
    if placement is not None:
        (work / f'{name}.plc').write_text(placement)
    result = subprocess.run([str(fitter), f'{name}.pla', *options, *(['+p', f'{name}.plc'] if placement else []),
                             '--fitter-reports', 'reports'], cwd=work, capture_output=True, text=True, timeout=300)
    return result


with tempfile.TemporaryDirectory() as temporary:
    temporary = Path(temporary)
    for number, case in enumerate(manifest['cases']):
        name, label = case['name'], f"{case['device']}/{case['name']}"
        pla = (corpus / case['device'] / f'{name}.pla').read_text()
        placement = (corpus / case['device'] / f'{name}.plc').read_text()
        work = temporary / f'given{number}'
        result = fit(work, name, pla, placement, case['options'])
        reports = [work / 'reports' / f'{name}{extension}' for extension in ('.PRD', '.TAL')]
        if result.returncode or not all(report.exists() for report in reports):
            check(False, f'{label}: no placement and timing report: {result.stderr.strip()}')
            continue
        texts = [report.read_text() for report in reports]
        consistent(label, *texts, placement)
        if name in STORED:
            for extension, text in zip(('.PRD', '.TAL'), texts):
                text = body(text) if extension == '.PRD' else text
                if update:
                    stored.mkdir(exist_ok=True)
                    (stored / f'{name}{extension}').write_text(text)
                else:
                    expected = (stored / f'{name}{extension}').read_text()
                    different = [(a, b) for a, b in zip(text.split('\n'), expected.split('\n')) if a != b]
                    check(text == expected, f'{label}: {name}{extension} is not the stored text: {different[:2]}')

    # Automatic fits: the reports against the placement that the fit
    # saves, and against the placement that its JEDEC file holds.
    for number, case in enumerate(manifest['cases'][:6]):
        name, label = case['name'], f"{case['device']}/{case['name']} placed by the fitter"
        work = temporary / f'free{number}'
        result = fit(work, name, (corpus / case['device'] / f'{name}.pla').read_text(), None,
                     [*case['options'], '--save-placement', 'saved.plc'])
        if result.returncode:
            check(False, f'{label}: {result.stderr.strip()}')
            continue
        texts = [(work / 'reports' / f'{name}{extension}').read_text() for extension in ('.PRD', '.TAL')]
        consistent(label, *texts, (work / 'saved.plc').read_text())
        (work / 'read').mkdir()
        read = subprocess.run([sys.executable, str(ROOT / 'tools/mach5_placement.py'), str(work / f'{name}.jed'),
                               '-o', str(work / 'read')], capture_output=True, text=True, timeout=300)
        if read.returncode:
            check(False, f'{label}: the JEDEC file cannot be read back: {read.stderr.strip()}')
            continue
        consistent(label + ', from the JEDEC file', *texts, (work / 'read' / f'{name}.plc').read_text())

    # A fit that is refused writes neither report and removes old ones.
    case = manifest['cases'][0]
    work = temporary / 'refused'
    wide = ('#AMD TITLE  wide\n#AMD DEVICE  M5-128/68-10YC\n#AMD PIN  34 ' +
            ' '.join(f'i{n}:0' for n in range(33)) + ' y:0\n.i 33\n.o 1\n.type f\n.ilb ' +
            ' '.join(f'i{n}' for n in range(33)) + '\n.ob y\n.p 1\n' + '1' * 33 + ' 1\n.e\n')
    result = fit(work, case['name'], (corpus / case['device'] / f"{case['name']}.pla").read_text(),
                 (corpus / case['device'] / f"{case['name']}.plc").read_text(), case['options'])
    check(result.returncode == 0 and (work / 'reports' / f"{case['name']}.PRD").exists(), 'refused: the first fit failed')
    (work / f"{case['name']}.pla").write_text(wide)
    result = subprocess.run([str(fitter), f"{case['name']}.pla", '--fitter-reports', 'reports'], cwd=work,
                            capture_output=True, text=True, timeout=300)
    left = sorted(path.name for path in (work / 'reports').iterdir())
    check(result.returncode != 0 and left == [f"{case['name']}.RPT"],
          f'refused: a refused fit leaves {left}: {result.stderr.strip()}')

    # A source: the reports of machxl against the placement that it saves.
    work = temporary / 'source'
    work.mkdir()
    (work / 'features.pds').write_text((ROOT / 'tests/mach5-sources/features.pds').read_text())
    result = subprocess.run([str(machxl), '--emit-jedec', 'features.pds', '--fitter-reports', 'reports',
                             '--save-placement', 'features.plc'], cwd=work, capture_output=True, text=True,
                            timeout=300)
    if result.returncode:
        check(False, f'source: {result.stderr.strip()}')
    else:
        pins = set(re.findall(r'^PIN\s+(\d+)\s+(\w+)', (work / 'features.pds').read_text(), re.M))
        consistent('source', (work / 'reports/features.PRD').read_text(), (work / 'reports/features.TAL').read_text(),
                   (work / 'features.plc').read_text(), pins)

if failures:
    sys.exit(f'{len(failures)} failures')
print('placement and timing reports: ok')
