#!/usr/bin/env python3
"""The sections of a MACH 5 fitter report that describe the design and its fit.

usage: mach5_report_sections.py REPORT [OUTPUT]

A fitter report for a MACH 5 part has sections about the run that wrote it
(the project summary with its date, the times, the options) and sections
about the design and its fit: the summaries of the design, of the device
and of its blocks, the pinout, the lists of the input, output,
bidirectional and buried signals, the fan-out of every signal and the array
inputs of every block. This tool writes the second kind and nothing else:
each section under its title, a blank line between two sections, LF line
ends, no page breaks and no blank lines at the end of a section. Two
reports of the same fit then give the same text, whichever run wrote them
and wherever it ran.

tests/mach5_report.py compares the report of the native fitter with texts
that this tool wrote, tests/mach5-reference/DEVICE/NAME.rpt.
"""
from pathlib import Path
import re
import sys

# The sections that are kept, in the order of a report. The array inputs
# have a section for each block.
DESIGN = ('Design_Summary', 'Device_Resource_Summary', 'Blocks_Resource_Summary', 'Pinout_Listing',
          'Input_Signal_List', 'Output_Signal_List', 'Bidir_Signal_List', 'Buried_Signal_List',
          'Signals_Fanout_List')
ARRAY = re.compile(r'BLOCK_\d[A-D]_LOGIC_ARRAY_FANIN')


def sections(text):
    """The sections of a report: title -> lines, in the order of the report."""
    lines = [line.rstrip('\r') for line in text.split('\n')]
    found, body = {}, None
    for n, line in enumerate(lines):
        if line.strip() and n + 1 < len(lines) and re.fullmatch('~+', lines[n + 1]):
            body = found.setdefault(line.strip(), [])
        elif body is not None and not (re.fullmatch('~+', line) and not body):
            body.append(line)
    for body in found.values():
        while body and not body[-1].strip(' \f'):
            body.pop()
    return found


def design_sections(text):
    """The sections about the design and its fit as one text."""
    kept = []
    for title, body in sections(text).items():
        if title in DESIGN or ARRAY.fullmatch(title):
            kept += [title, '~' * len(title), *body, '']
    return '\n'.join(kept)


if __name__ == '__main__':
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    result = design_sections(Path(sys.argv[1]).read_bytes().decode('latin-1'))
    if len(sys.argv) == 3:
        Path(sys.argv[2]).write_text(result)
    else:
        sys.stdout.write(result)
