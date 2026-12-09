#!/usr/bin/env python3
"""The fitter report of MACH 5 fits.

`machfitr NAME.pla OPTION... --fitter-reports DIR` writes DIR/NAME.RPT. The
test checks three things.

The sections of the report that describe the design and its fit are
compared with a stored text for every case of
tests/mach5-reference/manifest.json. The fixture fits from its complete
placement; tools/mach5_report_sections.py cuts the sections out of the
report, and tests/mach5-reference/DEVICE/NAME.rpt holds what they have to
be, line for line. A report lists the signals in the order in which the
design declares them, and it marks the pins that the design states. The
stored text gives both, so the test declares the pins and nodes of the
fixture's PLA in the order of the stored lists and gives a pin its number
where the stored pinout marks it as assigned. Pins that have a name and no
number cannot be stated in a PLA; for those parts the mark is not compared.

An automatic fit, without a placement, writes a report too, and the pin of
every signal in its pinout is the pin that the saved placement of that fit
states. A fit without the option writes no report, and a part of another
family is refused.

The summaries count a cluster as used when it serves a macrocell, and the
cluster of a macrocell itself when the logic there needs no cluster or has
an XOR term: a sum in the cluster beside its macrocell makes two clusters
with an XOR term and one without.

A fit that is refused leaves a report with the refusal. When no placement
holds the design the report has the design summary beside it. When the fit
is refused after every signal has its place, by the control terms of a
block or by the router, the report has the design summary, the pinout and
the signal lists with the stated places, and a section for the block that
refused with its functions and the number of signals that it has to read.

`machxl --emit-jedec NAME.pds --fitter-reports DIR` writes the report for a
source that names a MACH 5 part. The test compiles
tests/mach5-sources/features.pds, saves the placement of the fit and fits
the PLA of the source from that placement with `machfitr`. Both runs fit
the same design to the same places, so their reports agree in the summaries
of design, device and blocks, in the pinout and in the array inputs line
for line, and in the rows of the signal lists; the order of the rows
follows the declarations of each input and is not compared.
"""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from mach5_report_sections import DESIGN, design_sections, sections

fitter = Path(sys.argv[1]).resolve()
machxl = Path(sys.argv[2]).resolve()
corpus = ROOT / 'tests/mach5-reference'
manifest = json.loads((corpus / 'manifest.json').read_text())
failures = []


def check(condition, message):
    if not condition:
        failures.append(message)
        print('FAIL', message)


def listed(body):
    """The signals of a signal list, in its order."""
    return [line.split()[-1] for line in body if re.match(r'\s*\S+\s+\d[A-D.]\s', line)]


def declaration_order(expected):
    """The pins and the nodes in the order in which the design of a report declares them.

    The input list and the buried list are in that order. The pins with
    logic are spread over the output and the bidirectional list; the rows
    of the fan-out list show how the two interleave.
    """
    outputs, bidirs = listed(expected['Output_Signal_List']), listed(expected['Bidir_Signal_List'])
    logic = set(outputs) | set(bidirs)
    sequences, sources, row = [outputs, bidirs], [], []
    for line in expected['Signals_Fanout_List']:
        if ':' not in line or line.startswith(('Signal Source', '<Note>')):
            continue
        source, users = line.split(':', 1)
        if source.strip():
            sources.append(source.strip().split('{')[0])
            row = []
            sequences.append(row)
        row += [user.split('{')[0] for user in users.split()]
    sequences.append(sources)
    first, after = {}, {name: set() for name in logic}
    for sequence in sequences:
        sequence = [name for name in sequence if name in logic]
        for name in sequence:
            first.setdefault(name, len(first))
        for a, b in zip(sequence, sequence[1:]):
            after[a].add(b)
    waiting = {name: sum(name in users for users in after.values()) for name in logic}
    order = []
    while len(order) < len(logic):
        name = min((name for name in logic if not waiting[name] and name not in order), key=first.get)
        order.append(name)
        for user in after[name]:
            waiting[user] -= 1
    return listed(expected['Input_Signal_List']) + order, listed(expected['Buried_Signal_List'])


def declared(pla, expected):
    """The PLA with its pins and nodes declared as the report `expected` has them; whether pins have numbers."""
    pins, nodes = declaration_order(expected)
    rank = {name: n for n, name in enumerate(pins + nodes)}
    assigned = {}
    for line in expected['Pinout_Listing']:
        fields = line.split('|')
        if len(fields) == 5 and '*' in fields[3]:
            assigned[fields[4].strip()] = fields[0].strip()
    numbers = all(number.isdigit() for number in assigned.values())
    lines = pla.split('\n')
    for n, line in enumerate(lines):
        if line.startswith(('#AMD PIN', '#AMD NODE')):
            words = line.split()
            names = sorted((word.split(':')[0] for word in words[3:]), key=rank.__getitem__)
            lines[n] = ' '.join(words[:3] + [f'{name}:{assigned.get(name, 0) if numbers else 0}' for name in names])
    return '\n'.join(lines), numbers


def run(work, name, pla, placement=None, options=()):
    """Runs the fitter in a new directory with --fitter-reports; returns its result and the report or None."""
    work.mkdir()
    (work / f'{name}.pla').write_text(pla)
    if placement is not None:
        (work / f'{name}.plc').write_text(placement)
    result = subprocess.run([str(fitter), f'{name}.pla', *options, *(['+p', f'{name}.plc'] if placement else [])],
                            cwd=work, capture_output=True, text=True, timeout=300)
    report = work / 'reports' / f'{name}.RPT'
    return result, report.read_text() if report.exists() else None


def differences(got, expected, numbers):
    """The lines of the design sections that differ."""
    found = []
    for title, body in expected.items():
        mine = got.get(title, [])
        if len(mine) != len(body):
            found.append(f'{title}: {len(mine)} lines for {len(body)}')
            continue
        for a, b in zip(mine, body):
            if title == 'Pinout_Listing' and not numbers:
                a, b = a.replace('|    *   |', '|        |'), b.replace('|    *   |', '|        |')
            if a != b:
                found.append(f'{title}: {a!r} for {b!r}')
    return found


with tempfile.TemporaryDirectory() as temporary:
    temporary = Path(temporary)
    for case in manifest['cases']:
        name, where = case['name'], f"{case['device']}/{case['name']}"
        base = corpus / case['device'] / name
        expected = sections(base.with_suffix('.rpt').read_text())
        pla, numbers = declared(base.with_suffix('.pla').read_text(), expected)
        result, report = run(temporary / where.replace('/', '-'), name, pla, base.with_suffix('.plc').read_text(),
                             [*case['options'], '--fitter-reports', 'reports'])
        check(result.returncode == 0 and report is not None, f'{where}: no report: {result.stderr.strip()}')
        if report is None:
            continue
        check(design_sections(report) == design_sections(design_sections(report)), f'{where}: sections not stable')
        found = differences(sections(design_sections(report)), expected, numbers)
        check(not found, f'{where}: {len(found)} lines differ, the first: {found[:1]}')
        check(list(sections(design_sections(report))) == list(expected), f'{where}: other sections')
        check(f"Project Name :          {name}\n" in report and case['part'] in report and 'Fitted Successfully' in report,
              f'{where}: the summary does not name the design and the part')

    # An automatic fit: the pinout is that of the placement the fit saves.
    for case in manifest['cases'][:6]:
        name = case['name']
        pla = (corpus / case['device'] / f'{name}.pla').read_text()
        work = temporary / f'auto-{case["device"]}-{name}'
        result, report = run(work, name, pla,
                             options=[*case['options'], '--fitter-reports', 'reports', '--save-placement', 'saved.plc'])
        check(result.returncode == 0 and report is not None, f'automatic {name}: no report: {result.stderr.strip()}')
        if report is None:
            continue
        pins = {}
        for line in sections(report)['Pinout_Listing']:
            fields = line.split('|')
            if len(fields) == 5 and fields[4].strip() and fields[0].strip() != 'Pin No':
                pins[fields[4].strip()] = fields[0].strip()
        saved = {}
        for line in (work / 'saved.plc').read_text().split('\n'):
            words = line.split(';')[0].split()
            if words and words[0] == 'Pin':
                saved[words[2]] = words[1]
        check(pins == saved and pins, f'automatic {name}: the pinout differs from the saved placement')
        check('  Places :                             Yes' in report, f'automatic {name}: places not named as chosen')
        # No option, no report.
        plain = temporary / f'plain-{case["device"]}-{name}'
        plain.mkdir()
        (plain / f'{name}.pla').write_text(pla)
        subprocess.run([str(fitter), f'{name}.pla', *case['options']], cwd=plain, capture_output=True, timeout=300)
        check(sorted(path.name for path in plain.iterdir()) == [f'{name}.jed', f'{name}.pla'],
              f'{name}: a fit without --fitter-reports wrote {sorted(path.name for path in plain.iterdir())}')

    # A fit that is refused leaves a report with the refusal.
    wide = ('#AMD TITLE  wide\n#AMD DEVICE  M5-128/68-10YC\n#AMD PIN  34 ' +
            ' '.join(f'i{n}:0' for n in range(33)) + ' y:0\n.i 33\n.o 1\n.type f\n.ilb ' +
            ' '.join(f'i{n}' for n in range(33)) + '\n.ob y\n.p 1\n' + '1' * 33 + ' 1\n.e\n')
    result, report = run(temporary / 'wide', 'wide', wide, options=['--fitter-reports', 'reports'])
    check(result.returncode != 0 and report is not None and 'was NOT Fitted' in report and
          result.stderr.strip().split(': ', 1)[-1] in report, f'refused fit: no report with the refusal: {report}')
    # No placement holds that design: the report has the design summary
    # and nothing of a fit.
    found = sections(report or '')
    check('cannot be placed' in result.stderr and set(found) & set(DESIGN) == {'Design_Summary'} and
          any(re.fullmatch(r'  Total Input Pins :\s+33', line) for line in found.get('Design_Summary', [])) and
          any(re.fullmatch(r'  Total Output Pins :\s+1', line) for line in found.get('Design_Summary', [])),
          f'refused placement: the report has {sorted(found)}')

    # A fit that is refused after every signal has its place: the report
    # has the design summary, the pinout and the signal lists as placed and
    # the block that refused. Three output enables in one block find no
    # control terms; 33 signals for one block find no array inputs.
    enables = ('#AMD TITLE  enables\n#AMD DEVICE  M5-128/68-10YC\n'
               '#AMD PIN  9 a:5 b:6 c:7 e0:8 e1:9 e2:10 y0:93 y1:94 y2:95\n'
               '.i 6\n.o 6\n.type f\n.ilb a b c e0 e1 e2\n.ob y0 y0.OE y1 y1.OE y2 y2.OE\n.p 6\n'
               '1----- 100000\n---1-- 010000\n-1---- 001000\n----1- 000100\n--1--- 000010\n-----1 000001\n.e\n')
    pins = [*range(5, 13), *range(19, 27), 27, *range(31, 39), *range(43, 51)]
    routed = ('#AMD TITLE  routed\n#AMD DEVICE  M5-128/68-10YC\n#AMD PIN  34 ' +
              ' '.join(f'i{n}:{pins[n]}' for n in range(33)) + ' y:93\n.i 33\n.o 1\n.type f\n.ilb ' +
              ' '.join(f'i{n}' for n in range(33)) + '\n.ob y\n.p 1\n' + '1' * 33 + ' 1\n.e\n')
    for name, pla, refusal, outputs, block_rows, read in (
            ('enables', enables, 'block 0A has too few output enables', ('y0', 'y1', 'y2'), 3, 6),
            ('routed', routed, 'block 0A', ('y',), 1, 33)):
        result, report = run(temporary / name, name, pla, options=['--fitter-reports', 'reports'])
        found = sections(report or '')
        refused = found.get('BLOCK_0A_AS_REFUSED', [])
        pinout = {fields[0].strip(): fields[4].strip() for fields in
                  (line.split('|') for line in found.get('Pinout_Listing', [])) if len(fields) == 5}
        check(result.returncode != 0 and refusal in result.stderr and report is not None and
              'was NOT Fitted' in report and result.stderr.strip().split(': ', 1)[-1] in report,
              f'{name}: not refused with a report: {result.stderr.strip()}')
        check({'Design_Summary', 'Pinout_Listing', 'Input_Signal_List', 'Output_Signal_List'} <= set(found) and
              not any(title.endswith('LOGIC_ARRAY_FANIN') or title == 'Device_Resource_Summary' for title in found),
              f'{name}: the report of the refused fit has {sorted(found)}')
        check(all(pinout.get(str(93 + n)) == output for n, output in enumerate(outputs)) and
              listed(found.get('Output_Signal_List', [])) == list(outputs),
              f'{name}: the pinout and the output list are not the stated places')
        check(any(re.fullmatch(rf'  Macrocells with Logic :\s+{block_rows} of 16', line) for line in refused) and
              any(re.fullmatch(rf'  Signals to Read :\s+{read} of 32', line) for line in refused) and
              all(any(line.split()[-1:] == [output] for line in refused) for output in outputs),
              f'{name}: the refused block is not described: {refused[:8]}')

    # The clusters in use. The sum of y is in cluster 3, beside its macrocell 2. With an XOR
    # term the macrocell counts with its own cluster too; without one it does not.
    for name, outputs, rows, clusters in (('xor', 'y.XORL y.XORR', '--1 10\n11- 01\n1-1 01\n', 2),
                                          ('sum', 'y', '11- 1\n1-1 1\n', 1)):
        pla = (f'#AMD TITLE  {name}\n#AMD DEVICE  M5-128/68-10YC\n#AMD PIN  4 a:5 b:6 c:7 y:93\n.i 3\n'
               f'.o {len(outputs.split())}\n.type f\n.ilb a b c\n.ob {outputs}\n.p {rows.count(chr(10))}\n{rows}.e\n')
        result, report = run(temporary / name, name, pla, 'Cluster 0A 3 y\nTerm 0A 3.0 y 0\nTerm 0A 3.1 y 1\n',
                             ['--fitter-reports', 'reports'])
        found = sections(report or '')
        check(any(re.fullmatch(rf'Product Term Clusters\s+128\s+{clusters}\s+{128 - clusters}\s.*', line)
                  for line in found.get('Device_Resource_Summary', [])) and
              any(re.fullmatch(rf'  Block 0A\s.*\s{clusters}', line)
                  for line in found.get('Blocks_Resource_Summary', [])),
              f'clusters in use, {name}: not {clusters}: {result.stderr.strip()}')

    # A part of another family has no such report on this path.
    other = ('#AMD TITLE  other\n#AMD DEVICE  MACH110\n#AMD PIN  2 a:0 y:0\n.i 1\n.o 1\n.type f\n.ilb a\n.ob y\n'
             '.p 1\n1 1\n.e\n')
    result, report = run(temporary / 'other', 'other', other, options=['--fitter-reports', 'reports'])
    check(result.returncode != 0 and report is None and '--fitter-reports' in result.stderr,
          f'another family: {result.stderr.strip()}')

    # A source: the report of machxl against the report of machfitr for
    # the PLA of the source and the placement that the first fit saved.
    work = temporary / 'source'
    work.mkdir()
    (work / 'features.pds').write_bytes((ROOT / 'tests/mach5-sources/features.pds').read_bytes())
    compiled = subprocess.run([str(machxl), '--emit-jedec', 'features.pds', '--fitter-reports', 'reports',
                               '--save-placement', 'features.plc'], cwd=work, capture_output=True, timeout=300)
    logic = subprocess.run([str(machxl), '--emit-pla', 'features.pds'], cwd=work, capture_output=True, timeout=300)
    first = work / 'reports' / 'features.RPT'
    check(compiled.returncode == 0 and logic.returncode == 0 and first.exists(),
          f'source: no report: {compiled.stderr.decode().strip()}')
    if first.exists():
        result, second = run(work / 'pla', 'features', logic.stdout.decode(), (work / 'features.plc').read_text(),
                             ['--fitter-reports', 'reports'])
        check(second is not None, f'source: no report for its PLA: {result.stderr.strip()}')
        got, again = sections(design_sections(first.read_text())), sections(design_sections(second or ''))
        check(list(got) == list(again) and 'Pinout_Listing' in got, 'source: other sections')
        for title in got:
            if title == 'Signals_Fanout_List':
                continue
            rows = sorted if title.endswith('_Signal_List') else list
            check(rows(got[title]) == rows(again.get(title, [])), f'source: {title} differs')
        check("Project 'features' was Fitted Successfully" in first.read_text(), 'source: the design is not named')

print(f"{len(manifest['cases'])} reports compared, {len(failures)} failures")
sys.exit(1 if failures else 0)
