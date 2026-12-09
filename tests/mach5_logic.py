#!/usr/bin/env python3
"""Compare the logic of two MACH 5 designs.

A design is a fitter PLA of the MACH 5 dialect, or a MACH 5 JEDEC file, whose
logic tools/mach5_placement.py reads from the fuses. Two designs are equal if
every signal with logic has the same kind (combinatorial, register or latch)
and the same functions in both: its data, the clock of a register with its
edge and its clock enable, set or reset, the enable of a latch, the output
enable, and the polarity of a register or latch. A T register of a PLA is a
register whose data is the XOR of its function with its own output, which is
how a MACH 5 macrocell holds it.

Functions are compared as functions, not as text. The inputs of a function
are the pins, the registers, the latches and the combinatorial signals that
both designs have. A combinatorial node that only one design has, such as a
node that a fitter made, is replaced by its own function. A pair of functions
with at most `bound` inputs is compared for every value of the inputs. Above
that it is compared for `samples` values drawn with a fixed seed, and for the
values that make each product term true and each of its literals false in
turn.

usage: mach5_logic.py FIRST SECOND [--bound N] [--samples N] [--seed N]
       mach5_logic.py --fixtures DIRECTORY

FIRST and SECOND are PLA files or JEDEC files (.jed). The script prints each
signal that differs with one set of input values that shows it, and ends with
status 1 if there is one. With --fixtures it checks itself on the cases of
DIRECTORY/manifest.json: the JEDEC file of every case must equal the PLA
beside it, also after a literal of the PLA has moved into a node of its own,
and single faults put into the PLA must be found in the signal that has them.
"""
import argparse
import copy
import json
from pathlib import Path
import random
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))

STORAGE = {'': 'combinatorial', 'REG': 'register', 'G': 'latch'}
CONTROLS = ('C', 'CE', 'RE', 'PR', 'OE')
# What a control function is when the design does not have it.
ABSENT = {'CE': True, 'RE': False, 'PR': False, 'OE': True}
NAMES = {'C': 'clock', 'CE': 'clock enable', 'RE': 'reset', 'PR': 'preset', 'OE': 'output enable'}


class Function:
    """A sum of product terms, complemented if `inverted`. A term maps a signal to the value it needs."""

    def __init__(self, terms=(), inverted=False):
        self.terms = [dict(term) for term in terms]
        self.inverted = inverted


class Signal:
    def __init__(self, name):
        self.name = name
        self.storage = None         # 'combinatorial', 'register' or 'latch' once it has logic
        self.data = None            # the sum
        self.exclusive = None       # the term of the XOR input
        self.controls = {}          # 'C', 'CE', 'RE', 'PR', 'OE' -> Function


class Design:
    def __init__(self):
        self.signals = {}
        self.nodes = set()

    def signal(self, name):
        return self.signals.setdefault(name, Signal(name))


def parse(text):
    """The design of a fitter PLA."""
    design = Design()
    words = {'.ilb': [], '.ob': []}
    rows, current = [], None
    for line in text.splitlines():
        fields = line.split()
        if not fields:
            continue
        if line.startswith('#'):
            if len(fields) > 2 and fields[1] in ('PIN', 'NODE'):
                for field in fields[3:]:
                    design.signal(field.split(':')[0])
                    if fields[1] == 'NODE':
                        design.nodes.add(field.split(':')[0])
            current = None
        elif fields[0] in words:
            current = words[fields[0]]
            current += fields[1:]
        elif fields[0].startswith('.'):
            current = None
        elif line[0].isspace() and current is not None:
            current += fields
        elif len(fields) == 2:
            rows.append(fields)
            current = None
    inputs, outputs = words['.ilb'], words['.ob']
    functions = []
    for label in outputs:
        function = Function()
        while label and label[-1] in '-%':
            function.inverted = not function.inverted
            label = label[:-1]
        name, _, kind = label.rpartition('.') if '.' in label else (label, '', '')
        signal = design.signal(name)
        left = kind.startswith('XORL')
        if kind.startswith('XOR'):
            kind = kind[5:]
        if kind in STORAGE:
            if signal.storage not in (None, STORAGE[kind]) or (signal.exclusive if left else signal.data):
                raise ValueError(f'output written twice: {label}')
            signal.storage = STORAGE[kind]
            if left:
                signal.exclusive = function
            else:
                signal.data = function
        elif kind == 'T':
            # A T register is a register fed by the XOR of its function with its own output.
            if signal.storage is not None or signal.data:
                raise ValueError(f'output written twice: {label}')
            signal.storage = 'register'
            signal.data = function
            signal.exclusive = Function([{name: True}])
        elif kind in CONTROLS:
            signal.controls[kind] = function
        else:
            raise ValueError(f'unknown function {label}')
        functions.append(function)
    for pattern, used in rows:
        if len(pattern) != len(inputs) or len(used) != len(functions):
            raise ValueError(f'malformed PLA row {pattern} {used}')
        term = {name: value == '1' for name, value in zip(inputs, pattern) if value in '01'}
        for function, mark in zip(functions, used):
            if mark == '1':
                function.terms.append(dict(term))
    for signal in design.signals.values():
        if signal.exclusive and not signal.data:
            raise ValueError(f'{signal.name} has an XOR term and no sum')
    return design


def load(path):
    """The design of a PLA file or of a MACH 5 JEDEC file."""
    path = Path(path)
    if path.suffix.lower() == '.jed':
        from mach5_placement import Translation
        return parse(Translation(path.read_bytes(), path.stem).pla())
    return parse(path.read_text())


class Comparison:
    def __init__(self, first, second, bound=16, samples=4096, seed=1):
        self.designs = (first, second)
        self.bound, self.samples, self.seed = bound, samples, seed
        self.differences = []
        # A combinatorial node of one design alone stands for its function.
        self.through = tuple({name for name, signal in design.signals.items()
                              if signal.storage == 'combinatorial' and name in design.nodes
                              and other.signals.get(name, Signal(name)).storage is None}
                             for design, other in ((first, second), (second, first)))
        for name in sorted(set(first.signals) | set(second.signals)):
            self.signal(name, first.signals.get(name, Signal(name)), second.signals.get(name, Signal(name)))

    def signal(self, name, one, two):
        if one.storage is None and two.storage is None:
            return
        if one.storage is None or two.storage is None:
            if name not in self.through[0] and name not in self.through[1]:
                self.differences.append(f'{name}: has logic in the {"second" if one.storage is None else "first"} '
                                        f'design only')
            return
        if one.storage != two.storage:
            self.differences.append(f'{name}: {one.storage} in the first design, {two.storage} in the second')
            return
        if one.storage == 'combinatorial':
            self.pair(name, 'data', self.data(one, True), self.data(two, True))
        else:
            if one.data.inverted != two.data.inverted:
                self.differences.append(f'{name}: the polarity of the {one.storage} differs')
                return
            self.pair(name, 'data', self.data(one, False), self.data(two, False))
        for kind in CONTROLS:
            a, b = one.controls.get(kind), two.controls.get(kind)
            if kind == 'C':
                if (a is None) != (b is None):
                    self.differences.append(f'{name}: has a {"latch enable" if one.storage == "latch" else "clock"} '
                                            f'in the {"second" if a is None else "first"} design only')
                    continue
                if a is None:
                    continue
                what = 'latch enable' if one.storage == 'latch' else 'clock'
            else:
                if a is None and b is None:
                    continue
                what = NAMES[kind]
                a = a or Function(inverted=ABSENT[kind])
                b = b or Function(inverted=ABSENT[kind])
            self.pair(name, what, [(a, None)], [(b, None)])

    @staticmethod
    def data(signal, polarity):
        """The parts whose XOR is the data of a signal: the sum, the XOR term and the polarity."""
        parts = [(Function(signal.data.terms), None)]
        if signal.exclusive:
            parts.append((Function(signal.exclusive.terms), None))
        if polarity and signal.data.inverted:
            parts.append((Function(inverted=True), None))
        return parts

    def support(self, side, parts, found, terms):
        """The inputs of the functions `parts` of one design, and their product terms over those inputs."""
        pending, seen = [function for function, _ in parts], set()
        while pending:
            function = pending.pop()
            for term in function.terms:
                direct = {name: value for name, value in term.items() if name not in self.through[side]}
                terms.append(direct)
                for name in term:
                    if name not in self.through[side]:
                        found.add(name)
                    elif name not in seen:
                        seen.add(name)
                        signal = self.designs[side].signals[name]
                        pending += [function for function, _ in self.data(signal, True)]

    def value(self, side, parts, vectors, mask, active=()):
        result = 0
        for function, _ in parts:
            total = 0
            for term in function.terms:
                product = mask
                for name, wanted in term.items():
                    if name in self.through[side]:
                        if name in active:
                            raise ValueError(f'{name} depends on itself through combinatorial nodes')
                        signal = self.designs[side].signals[name]
                        vector = self.value(side, self.data(signal, True), vectors, mask, active + (name,))
                    else:
                        vector = vectors[name]
                    product &= vector if wanted else vector ^ mask
                    if not product:
                        break
                total |= product
            result ^= total ^ mask if function.inverted else total
        return result

    def pair(self, name, what, one, two):
        inputs, terms = set(), []
        self.support(0, one, inputs, terms)
        self.support(1, two, inputs, terms)
        inputs = sorted(inputs)
        if len(inputs) <= self.bound:
            count = 1 << len(inputs)
            mask = (1 << count) - 1
            vectors = {signal: mask ^ (mask // ((1 << (1 << n)) + 1)) for n, signal in enumerate(inputs)}
        else:
            # Random values, then for every product term the values that make it true and those that
            # make one of its literals false.
            forced = []
            for term in terms:
                forced.append(term)
                forced += [{**term, signal: not term[signal]} for signal in sorted(term)]
            count = self.samples + len(forced)
            mask = (1 << count) - 1
            vectors = {}
            for signal in inputs:
                vector = random.Random(f'{self.seed}:{name}:{what}:{signal}').getrandbits(count)
                for n, values in enumerate(forced):
                    if signal in values:
                        bit = 1 << (self.samples + n)
                        vector = vector | bit if values[signal] else vector & ~bit
                vectors[signal] = vector
        difference = self.value(0, one, vectors, mask) ^ self.value(1, two, vectors, mask)
        if difference:
            bit = (difference & -difference).bit_length() - 1
            example = ' '.join(f'{signal}={vectors[signal] >> bit & 1}' for signal in inputs) or 'no inputs'
            self.differences.append(f'{name}: the {what} differs, for example with {example}')


def compare(first, second, **options):
    """The differences between two designs, one line each; none if their logic is equal."""
    return Comparison(first, second, **options).differences


# ---- self-test ---------------------------------------------------------------------------------
def faults(design, chooser):
    """Single faults in copies of a design: (what, signal, design with the fault)."""
    def changed(name):
        other = copy.deepcopy(design)
        return other, other.signals[name]

    with_logic = sorted(name for name, signal in design.signals.items() if signal.storage)
    literals = [(name, part, n, literal) for name in with_logic
                for part in ('data', 'exclusive') if getattr(design.signals[name], part)
                for n, term in enumerate(getattr(design.signals[name], part).terms) for literal in sorted(term)]
    if literals:
        name, part, n, literal = chooser.choice(literals)
        other, signal = changed(name)
        term = getattr(signal, part).terms[n]
        term[literal] = not term[literal]
        yield 'a literal of a term complemented', name, other
        other, signal = changed(name)
        del getattr(signal, part).terms[n]
        yield 'a term left out', name, other
    name = chooser.choice(with_logic)
    other, signal = changed(name)
    signal.data.inverted = not signal.data.inverted
    yield 'the polarity changed', name, other
    clocked = [name for name in with_logic if design.signals[name].controls.get('C') and
               design.signals[name].controls['C'].terms and design.signals[name].controls['C'].terms[0]]
    if clocked:
        name = chooser.choice(clocked)
        other, signal = changed(name)
        term = signal.controls['C'].terms[0]
        literal = sorted(term)[0]
        term[literal] = not term[literal]
        yield 'the other edge or level of the clock', name, other
        name = chooser.choice(clocked)
        other, signal = changed(name)
        term = signal.controls['C'].terms[0]
        others = sorted(set(design.signals) - set(term))
        if others:
            term[chooser.choice(others)] = term.pop(sorted(term)[0])
            yield 'another clock signal', name, other
        name = chooser.choice(clocked)
        other, signal = changed(name)
        signal.storage = 'latch' if signal.storage == 'register' else 'register'
        yield 'a register for a latch or a latch for a register', name, other
    for kind in ('CE', 'RE', 'PR', 'OE'):
        users = [name for name in with_logic if kind in design.signals[name].controls]
        if users:
            name = chooser.choice(users)
            other, signal = changed(name)
            function = signal.controls[kind]
            function.inverted = not function.inverted
            yield f'the {NAMES[kind]} complemented', name, other
            if kind in ('RE', 'PR') and function.terms:
                other, signal = changed(name)
                signal.controls['PR' if kind == 'RE' else 'RE'] = signal.controls.pop(kind)
                yield f'a {NAMES["PR" if kind == "RE" else "RE"]} for a {NAMES[kind]}', name, other


def with_node(design, chooser, wrong):
    """A copy of a design in which one literal of a term is a combinatorial node of its own, as a fitter
    makes nodes; with `wrong` the node is the complement of the literal. Also the signal of the term."""
    literals = [(name, n, literal) for name in sorted(design.signals) if design.signals[name].storage
                for n, term in enumerate(design.signals[name].data.terms) for literal in sorted(term)]
    if not literals:
        return None, None
    name, n, literal = chooser.choice(literals)
    other = copy.deepcopy(design)
    term = other.signals[name].data.terms[n]
    node = other.signal('made$node')
    other.nodes.add(node.name)
    node.storage = 'combinatorial'
    node.data = Function([{literal: term.pop(literal) != wrong}])
    term[node.name] = True
    return name, other


def check_fixtures(directory):
    manifest = json.loads((directory / 'manifest.json').read_text())
    failures, tried, caught, nodes = [], 0, 0, 0
    for case in manifest['cases']:
        stem = directory / case['device'] / case['name']
        label = f"{case['device']}/{case['name']}"
        source, fitted = load(stem.with_suffix('.pla')), load(stem.with_suffix('.JED'))
        for difference in compare(source, fitted) + compare(fitted, source):
            failures.append(f'{label}: {difference}')
        # The same comparison by sampling must agree.
        for difference in compare(source, fitted, bound=0, samples=256):
            failures.append(f'{label}: sampled: {difference}')
        # A node that only one design has stands for its function.
        for options in ({}, {'bound': 0, 'samples': 256}):
            name, split = with_node(source, random.Random(f'{label}'), False)
            if split is None:
                continue
            nodes += not options
            for difference in compare(split, fitted, **options) + compare(fitted, split, **options):
                failures.append(f'{label}: with a node in {name}: {difference}')
            name, split = with_node(source, random.Random(f'{label}'), True)
            if not any(difference.startswith(name + ':') for difference in compare(split, fitted, **options)):
                failures.append(f'{label}: a wrong node in {name} was not found')
        for what, name, faulty in faults(source, random.Random(f'{label}')):
            tried += 1
            for options in ({}, {'bound': 0, 'samples': 256}):
                found = compare(faulty, fitted, **options)
                if any(difference.startswith(name + ':') for difference in found):
                    continue
                failures.append(f'{label}: {what} in {name} was not found'
                                f'{" by sampling" if options else ""}: {found}')
                break
            else:
                caught += 1
    for failure in failures:
        print(failure, file=sys.stderr)
    print(f"{len(manifest['cases'])} fixtures compared with their logic, {nodes} of them also through a node, "
          f"{caught} of {tried} faults found")
    return 1 if failures else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description='Compare the logic of two MACH 5 designs.')
    parser.add_argument('designs', nargs='*', type=Path, metavar='FILE', help='two PLA or JEDEC files')
    parser.add_argument('--bound', type=int, default=16, help='inputs of a function compared for every value')
    parser.add_argument('--samples', type=int, default=4096, help='values drawn for a function with more inputs')
    parser.add_argument('--seed', type=int, default=1)
    parser.add_argument('--fixtures', type=Path, metavar='DIRECTORY', help='check the script on these cases')
    arguments = parser.parse_args(argv)
    if arguments.fixtures:
        return check_fixtures(arguments.fixtures)
    if len(arguments.designs) != 2:
        parser.error('give two files')
    first, second = arguments.designs
    differences = compare(load(first), load(second), bound=arguments.bound, samples=arguments.samples,
                          seed=arguments.seed)
    for difference in differences:
        print(f'{first} and {second}: {difference}', file=sys.stderr)
    return 1 if differences else 0


if __name__ == '__main__':
    sys.exit(main())
