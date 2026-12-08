# OpenMACHXL

OpenMACHXL is an open-source compiler for AMD MACH programmable logic devices
on macOS and Linux. It compiles MachXL `.pds` designs into JEDEC programming
files, with logic minimization, placement, routing, and simulation.

## Supported devices

| Family | Devices | Pins |
| --- | --- | ---: |
| MACH1 | MACH110, MACH111 | 44 |
| MACH1 | MACH120, MACH121 | 68 |
| MACH1 | MACH130, MACH131 | 84 |
| MACH2 | MACH210, MACH211, MACH215 | 44 |
| MACH2 | MACH220, MACH221 | 68 |
| MACH2 | MACH231 | 84 |
| MACH3 | MACH355 | 144 |
| MACH4 | MACH435 | 84 |
| MACH4 | MACH445, MACH446 | 100 |
| MACH4 | MACH465 | 208 |

The Lattice MACH 4 and MACH 4A parts that share these dies are supported
under the names below. An `A` suffix selects the MACH 4A part, which adds a
pull-up bit.

| Lattice part | Package | Device | Die |
| --- | --- | --- | --- |
| M4-128N/64 | 84 PLCC | MACH436 | MACH435 |
| M4-128/64, M4A-128/64 | 100 PQFP | MACH446, MACH446A | MACH446 |
| M4-128/64, M4A-128/64 | 100 TQFP | MACH447, MACH447A | MACH446 |
| M4A3-128/64 | 100 caBGA | MACH448A; MACH448 without the pull-up bit | MACH446 |
| M4-256/128, M4A-256/128 | 208 PQFP | MACH466, MACH466A | MACH465 |
| M4-256/128, M4A-256/128 | 256 BGA | MACH467, MACH467A | MACH465 |
| M4A3-256/128 | 256 fpBGA | MACH470A; MACH470 without the pull-up bit | MACH465 |

Other Lattice parts have dies of their own. The fitter uses each die's own
switch matrices and fuse map with the rules of an original device: the
32/32 and 256/160-192 dies like MACH355 (one macrocell per I/O cell, no
input registers), the 64/32 and 96/48 dies like MACH445, the 192/96, 384
and 512 dies like MACH465. On the 384 and 512 dies, blocks 16 and up are
named AX, BX, ... The 32/32 and 64/32 dies have two clock pins: block
clocks 2 and 3 come from the same pins as clocks 0 and 1. On the 208-pin
packages, as on MACH466, pins 187, 74, 83 and 178 are clocks 0 to 3, and a
floating clock gets pin 187 first. The output switch of the 256/160-192
die reaches across the whole block: I/O cell k takes macrocells k to k + 7,
counted modulo 16.

Packages with fewer pins than the die has I/O cells leave some I/O cells
unbonded. The fitter places no pin and no output on them.

| Lattice part | Package | Device | Die |
| --- | --- | --- | --- |
| M4-32/32, M4A-32/32 | 44 PLCC | MACH432, MACH432A | 32/32 |
| M4-32/32, M4A-32/32 | 44 TQFP | MACH433, MACH433A | 32/32 |
| M4-32/32, M4A-32/32 | 48 TQFP | MACH434, MACH434A | 32/32 |
| M4-64/32, M4A-64/32 | 44 PLCC | MACH463, MACH463A | 64/32 |
| M4-64/32, M4A-64/32 | 44 TQFP | MACH464, MACH464A | 64/32 |
| M4-64/32, M4A-64/32 | 48 TQFP | MACH468, MACH468A | 64/32 |
| M4-96/48, M4A-96/48 | 100 TQFP | MACH496, MACH496A | 96/48 |
| M4-192/96, M4A-192/96 | 144 TQFP | MACH4192, MACH4192A | 192/96 |
| M4A3-192/96 | 144 caBGA | MACH4193A; MACH4193 without the pull-up bit | 192/96 |
| M4A3-384/192 | 256 BGA | MACH4384A; MACH4384 without the pull-up bit | 384 |
| M4A3-384/192 | 256 fpBGA | MACH4388A; MACH4388 without the pull-up bit | 384 |
| M4A3-256/160 | 208 PQFP | MACH4257A; MACH4257 without the pull-up bit | 256/160-192 |
| M4A3-256/192 | 256 fpBGA | MACH4258A; MACH4258 without the pull-up bit | 256/160-192 |
| M4A3-384/160 | 208 PQFP | MACH4385A; MACH4385 without the pull-up bit | 384 |
| M4A3-512/160 | 208 PQFP | MACH4515A; MACH4515 without the pull-up bit | 512 |
| M4A3-512/192 | 256 fpBGA | MACH4516A; MACH4516 without the pull-up bit | 512 |
| M4A3-512/192 | 256 BGA | MACH4518A; MACH4518 without the pull-up bit | 512 |
| M4A3-512/256 | 388 fpBGA | MACH4517A; MACH4517 without the pull-up bit | 512 |

The M4A3-64/64 is built on the MACH446 die, but it has only 64 usable
macrocells. Its fitter treats it as four blocks of 16 macrocells, each one
built like a 32/32 block. Each such block uses the I/O cells of two
MACH446 blocks, and its switch matrix offers 13 inputs per mux, not 18.
OpenMachXL first places the design on these four blocks, under the rules
of MACH355. It then fits the MACH446 die of the same package with the pins
chosen by that placement. Like the Lattice fitter, it writes the JEDEC
file for MACH447A, or for MACH447 when the device is MACH46464.

| Lattice part | Package | Device | Die |
| --- | --- | --- | --- |
| M4A3-64/64 | 100 TQFP | MACH46464A; MACH46464 without the pull-up bit | MACH446 |

Pins of the array packages are numbered by ball index, as in the Lattice
device data. On the 256-ball BGA, inputs 393 and 394 follow the data sheet
(ball D10 is pin 132, C10 is pin 131); earlier device data exchanged them.

Select the device in the source file, for example `CHIP example MACH111`.
Use the device names shown above, without package or speed-grade suffixes.
Pin assignments must use the compiler's device pin numbering; package variants
are not automatically remapped.

The compiler produces `.jed` files. Programming the chip requires a separate
programmer that supports your device.

## Build

Requirements:

- A C99 and C++17 compiler, such as Clang, GCC or Visual Studio 2022.
- CMake 3.16 or newer and Make, Ninja, or another CMake build tool.
- Python 3.10 or newer to run the complete regression suite.

On macOS, install the Xcode Command Line Tools and CMake. On Linux, install
your distribution's C/C++ development tools and CMake. On Windows, use
Visual Studio 2022 with its C++ tools, and add `--config Release` to the
build and install commands. Espresso is included
in the source tree and does not need to be installed separately.

From the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
```

To build only the compiler, add `-DBUILD_TESTING=OFF` to the CMake command.
Python is not required for compilation or normal use.

### Install

Install into a directory owned by your user:

```sh
cmake --install build --prefix "$HOME/.local"
```

The executables are installed as `$HOME/.local/bin/machxl` and
`$HOME/.local/bin/machfitr`. Add that directory to your `PATH` to invoke them
by name.

For a Makefile build, `make install` is also available:

```sh
cmake -S . -B build/make -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$HOME/.local"
make -C build/make -j4
make -C build/make install
```

The default installation prefix is `/usr/local`. `CMAKE_INSTALL_BINDIR`
controls the executable directory, and `DESTDIR` supports package staging.
The BSD 2-Clause license and Espresso copyright notice are installed in
`share/licenses/machxl`.

### Use from another CMake project

A project that ships the programs, for example as a git submodule, can
build them with `add_subdirectory()`:

```cmake
add_subdirectory(third_party/openmachxl)
install(TARGETS machfitr RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
```

As a subproject OpenMACHXL defines no tests, install rules or format
targets; `-DMACHXL_TESTS=ON` and `-DMACHXL_INSTALL=ON` turn them back on.

After installation, check the version:

```sh
machxl --version
```

## Compile a design

Save this two-input AND gate as `example.pds`:

```text
CHIP example MACH111

PIN ? A
PIN ? B
PIN ? Y COMBINATORIAL

EQUATIONS
Y = A * B
```

`?` lets the fitter assign a pin. Use pin numbers when a design must match
an existing board.

Compile it to a JEDEC file:

```sh
machxl --emit-jedec example.pds > example.jed
```

To apply a project's `.mxl` settings:

```sh
machxl --emit-jedec design.pds --settings design.mxl > design.jed
```

Without `--settings`, the compiler uses its defaults. A `.mxl` file beside
the source is not loaded automatically. Project settings control minimization,
register type and polarity, placement policies, and fitting limits.

To inspect the optimized logic without placing and routing it:

```sh
machxl --emit-pla design.pds --settings design.mxl > design.pla
```

PLA and JEDEC output go to standard output; warnings and errors go to standard
error. A compilation error returns a nonzero status and produces no partial
PLA or JEDEC data. Shell redirection still creates or truncates the destination
file, so check the command's exit status before using it.

### Command-line options

Choose one output mode, `--emit-pla` or `--emit-jedec`, and provide one input
file. Options may appear before or after the input filename.

| Option | Purpose |
| --- | --- |
| `--emit-pla` | Write the minimized logic as a PLA file. |
| `--emit-jedec` | Compile, place, and route the design; write a JEDEC file. |
| `--settings FILE` | Read MachXL project settings from an `.mxl` file. |
| `--placement FILE` | Apply pin and node positions from a `.plc` or `.blc` file. Requires `--emit-jedec`. |
| `--compatibility` | Enable legacy MachXL 2.1 behavior, including known compiler and simulator quirks. |
| `--simulate` | Run the design's simulation commands and include test vectors in the JEDEC output. Requires `--emit-jedec`. |
| `--fitter-reports DIR` | Write resource, placement/routing, and timing reports. Requires `--emit-jedec`. |
| `--simulation-reports DIR` | Write simulation history and trace reports. Requires `--simulate`. |
| `--version` | Print the program version. Use on its own. |

Running `machxl` without arguments prints a usage summary.

### Compatibility mode

Use `--compatibility` when rebuilding an existing design that depends on
MachXL 2.1 behavior:

```sh
machxl --compatibility --emit-jedec design.pds \
  --settings design.mxl > design.jed
```

This option affects language interpretation, optimization, project settings,
and simulation, writes MACH446's original power fuses and places MACH446
designs as MACHFITR does. It also enables known legacy bugs that can change the design's
logic. Leave it off for new designs to use corrected behavior. When rebuilding
a legacy project, use its complete `.mxl` file as well as its source.

## Placement and routing

The fitter handles the device resources needed to turn logic equations into
a programming file:

- **Pin and node placement:** automatic placement, fixed assignments, and
  combinations of fixed and floating signals. Saved `.plc` and `.blc` files
  can supply placement constraints. On the Lattice parts and MACH446, floating inputs
  get the dedicated input pins first, then the clock pins, then the I/O
  pins, as in the Lattice fitter; MACHFITR offers all pins in pin order.
  On the 256/160-192 die, an output is offered the I/O cells its macrocell
  reaches in the order of their output slot, the I/O cell modulo 8, as in
  the Lattice fitter.
- **Logic-block allocation:** partitions equations across blocks and assigns
  macrocells, buried nodes, and product terms. Product-term steering allows
  equations to use neighboring resources where the device supports it. On
  the Lattice parts and MACH446, the partition is improved in three rounds of moves and
  pair exchanges, as in the Lattice fitter; MACHFITR runs one round.
- **Signal routing:** connects inputs and feedback through the central switch
  matrix, retrying alternative placements and partitions when necessary. On
  the Lattice dies with their own fuse maps, the routing order breaks ties
  between signals on pins that the design or a saved placement fixes by die
  I/O cell, and between signals on pins the fitter chose by their place in
  the design, as in the Lattice fitter.
- **Clocks and controls:** allocates dedicated clocks, register controls,
  output enables, and shared reset/preset terms according to the device.
- **Device configuration:** generates fuse maps and checksums, including
  low-power configuration and user signatures on devices that support them.

MACH446 is also the Lattice M4-128/64, so it follows the Lattice fitter's
rules unless `--compatibility` selects MACHFITR's.

### Electrical fuses of MACH 4 devices

MACH446 and the Lattice packages write the electrical fuses in the form the
data sheets and programmers describe: the zero-hold-time bit, then for each
block, from the last to the first, a low-power bit and a slow-slew bit for
each I/O cell, and on MACH 4A parts a final pull-up bit. The fitter sets
them as the Lattice fitter does:

- A block is at low power when it has no macrocell and no I/O cell in use,
  or when every macrocell in use is in `LOW_POWER_LIST`.
- An I/O cell whose output can be enabled has a slow slew rate, unless its
  output is in `FAST_SLEW_LIST`; other I/O cells keep the fast setting.
- The pull-up bit selects bus hold on the I/O pins, the default, or pull-up
  resistors: MXL setting `PULL_UP=Y`, or `machfitr` option `+pu`.

Declare the lists as groups: `GROUP FAST_SLEW_LIST q0 q1` in a MachXL
source, or a group of that name in a design that `machfitr` reads. A fitter
PLA carries it as `#AMD GROUP 3 FAST_SLEW_LIST q0 q1`. Both settings warn on
devices that lack the fuses.

The 32/32 die has no zero-hold-time bit and lists the slew bits of a block
from I/O cell 0 up.

MachXL 2.1 wrote 129 electrical fuses for MACH446, one power bit per
macrocell, which does not match the device; OpenMACHXL writes that form only
with `--compatibility`. MACH435, MACH445 and MACH465 keep their original
fuses.

Source declarations such as `LOW_POWER_LIST` and `MACH_SEG_A` constrain power
usage and block placement. MXL settings such as `BALANCED_PAR`, `SPREAD_PL`,
and `ITERATE_FITR` control block balancing, placement spreading, and retries.
`M3XX_RUNTIME` limits fitting time in 15-minute units; zero means no time limit.

To fit with a saved placement:

```sh
machxl --emit-jedec design.pds --settings design.mxl \
  --placement design.plc > design.jed
```

## Fit a PLA from another compiler

`machfitr` fits a fitter PLA, the `#AMD` PLA format that compilers such as
CUPL write for MACH devices, and writes the JEDEC file beside it:

```sh
machfitr design.pla
```

It takes MACHFITR's command line, `machfitr NAME.pla [OPTION...]`, so a
compiler that runs MACHFITR can run it unchanged. `machxl --machfitr` selects
the same mode. The PLA's products are fitted as written, without further
minimization.

| Option | Meaning |
| --- | --- |
| `+r` | Iterate between partitioning and placement/routing. |
| `+s` | Balanced partitioning. |
| `x=524288` | Spread placement. `x=18434` reduces routes per placement. |
| `+c` | 22V10/MACH1xx/2xx set/reset compatibility. |
| `+e` | Implicit set/reset equal ground. |
| `+g` / `-g` | Dedicated clock pins are not / are routable as product-term clocks. |
| `-t` | Input pairing off for MACH2xx and MACH4xx. |
| `-sh` | Zero hold time for input registers; `+sh`, the default, selects nonzero hold time. |
| `+pu` / `-pu` | Pull-up resistors / bus hold (the default) on MACH 4A I/O pins. Not a MACHFITR option. |
| `j=N` | Reduce the number of unforced global clocks by 1 or 2. |
| `l=N` | Run-time limit in 15-minute units; 0 means no limit. |
| `+p FILE` | Use the placement in a `.plc` file. |
| `-log FILE` | Accepted for compatibility; no log is written. |
| `--compatibility` | Place MACH446 designs and write MACH446's 129 power fuses as MACHFITR does. |

Without options, partitioning is unbalanced, placement is not spread and no
iteration takes place, as in MACHFITR; MachXL projects normally select
`+r +s l=0 +g +c x=526336`. The output functions REG, T, G, C, RE, PR, OE and
the XOR forms are accepted, as are the names D, AR, AP, L, LE and LH for
them. A dotted input such as `q0.R` names the signal `q0_R`, and signals that
only the PLA names become floating nodes.

On MACH 2 devices, MACHFITR can choose input pins differently after an
output retry. A retry that moves a combinatorial output to another pin
takes effect in the final routing, but MACHFITR's search for input pins
still routes the output from its old pin. It can therefore reject pins
that would route. The native fitter routes the output from its new pin.
The reference design r12100 shows the difference.

On the MACH110, MACHFITR offers an input that feeds a single block only
the free dedicated input pins and the free I/O pins of that block, and
it leaves an input without a pin when these run out. It then rejects
designs whose inputs would route from the I/O pins of another block,
such as the reference design r11102; the native fitter fits them.

## Simulation and reports

Add `--simulate` to execute the source's `SIMULATION` section, including
`SETF`, `CLOCKF`, `CHECK`, loops, and `PRELOAD`:

```sh
machxl --emit-jedec design.pds --settings design.mxl --simulate \
  --fitter-reports build/reports \
  --simulation-reports build/reports > design.jed
```

Reports use the source filename's stem. For `design.pds`, the files are:

| File | Contents |
| --- | --- |
| `design.RPT` | Resource use and logic-block partitioning. |
| `design.PRD` | Pin/node placement and signal routing. |
| `design.TAL` | Structural timing analysis. Values count switch-matrix passes, not nanoseconds. |
| `design.HST` | Simulation history and check results. |
| `design.TRF` | Signal traces requested by `TRACE_ON` in the source. |

Report directories are created automatically. Rerunning a design replaces its
requested reports. Failed fits can still produce reports to help diagnose
resource or routing problems.

Simulation is enabled only by `--simulate`; the MXL `SIM_OPT` preference does
not start it automatically. `SIM_PLACE` accepts `Last successful placement`
(the default, using the current fit), `Design file`, or `Saved placement`
(using the sibling `.blc` file). With `[SIMF_OPT]=Y`, simulation commands come
from the sibling `.SIM` file, with an optional `.TBL` file.

`CHECK` mismatches are reported as warnings and do not change the process exit
status. Review the diagnostics or history report. Floating simulation pins can
prevent JEDEC vector generation, and `PRELOAD` disables subsequent vectors.
For MACH3/4 devices, `Design file` simulation does not generate JEDEC vectors;
use the current fit or a saved placement instead.

## Regression tests

Build with testing enabled and run CTest:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure --parallel 4
```

The tests cover language parsing, minimization, device configuration, fitting,
simulation, and report generation. The complete suite needs Python 3.10 or
newer, the data in `tests/`, and `dos/EXAMPLES.ZIP` and `dos/DAT.ZIP`. Python
packages beyond the standard library are not required.

List the configured tests with:

```sh
ctest --test-dir build -N
```

There are currently 73 tests. If only 22 appear, CMake did not find Python;
install it and rerun configuration. To select an interpreter explicitly, add
`-DPython3_EXECUTABLE=/path/to/python3` to the CMake command.

Run just the optimizer tests with:

```sh
ctest --test-dir build -R espresso_optimizer --output-on-failure
```

The full test log is saved in `build/Testing/Temporary/LastTest.log`.
