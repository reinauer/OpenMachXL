# OpenMACHXL

OpenMACHXL is an open-source compiler for AMD MACH programmable logic devices
on macOS, Linux and Windows. It compiles MachXL `.pds` designs into JEDEC
programming files, with logic minimization, placement, routing, and simulation.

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

### MACH 5

The MACH 5 parts are the M5, M5A and M5LV families on dies of 128, 192, 256,
320, 384 and 512 macrocells. `machfitr NAME.pla` fits a fitter PLA to a
MACH 5 part and writes its JEDEC file. The fitter chooses the pins and the
macrocells of the signals, the clusters and rows of the product terms, the
control terms, the clock lines and the routes. A placement file can state
any of these choices, the pins of a board for instance, and the fitter keeps
what the file states. [MACH 5 placements](#mach-5-placements) describes the
file and how the fitter chooses.

`machxl` compiles a source whose `CHIP` statement names a MACH 5 part and
fits it the same way.
[Designs for MACH 5 parts](#designs-for-mach-5-parts) describes what such a
source states.

With `--fitter-reports DIR` both programs write the fitter report of the
fit, `NAME.RPT`, its placement report `NAME.PRD` and its timing report
`NAME.TAL`; see [Simulation and reports](#simulation-and-reports).

With `--simulate`, `machxl` runs the `SIMULATION` section of such a source
on the design as it was fitted; see
[Simulation and reports](#simulation-and-reports).

The PLA names the part by its ordering part number, as in `#AMD DEVICE
M5-128/68-10YC`. That fixes family, die and package. It can also name the
device, with `A` behind it for the M5A part and `LV` for the M5LV part:
`MACH128100`, `MACH128100A`, `MACH128100LV`. A device name tells no speed,
so the JEDEC file then names the part without one, `M5-128/68-YC`. The
144-pin PQFP and TQFP packages share a device; where a family has both, the
device name selects the TQFP part. `src/device_mach5_parts.inc` lists every
part with its package and device.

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

The macOS release binaries target macOS 13 or newer, for both Apple Silicon
and Intel. To use the same target in a local build, add
`-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0` when configuring CMake.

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
`share/licenses/machxl`, and the cell library of the
[timing simulation](#timing-simulation) netlists in `share/machxl/verilog`.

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
| `--fitter-reports DIR` | Write resource, placement/routing, and timing reports; for a MACH 5 part, its fitter report with them. Requires `--emit-jedec`. |
| `--save-placement FILE` | Write the complete placement of a MACH 5 fit. Requires `--emit-jedec`. |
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

### Designs for MACH 5 parts

A source names a MACH 5 part in `CHIP` the way a PLA names it: by its
ordering part number or by its device name.

```text
CHIP counter M5-128/68-10YC

PIN 13 CLK
PIN 93 A
PIN ?  /RES
PIN 99 Q REGISTERED
NODE ? N

EQUATIONS
N = A * /Q
Q = N + A * Q
Q.CLKF = CLK
Q.RSTF = RES
```

A `PIN` statement gives a pin number, a ball such as `E23` on a ball-grid
package, or `?` for a pin that the fitter chooses. Supply, ground and test
pins and pins without a connection carry no signal. A `NODE` statement gives
a macrocell or `?`: node 2 is the first macrocell of block 0A and each block
has 16, so the number is 16 times the block plus the macrocell plus 2. There
is no global node, and `PAIR` has no meaning, because a macrocell is the
cell of its own pad. The pads have no storage of their own: an input
register or an input latch is a node with the equation of its pin, such as
`R = IN`, which the fitter places in a macrocell.

A macrocell is combinatorial, a register or a latch. `.CLKF` of a register
is one of the four clock pins, complemented for the falling edge, or a
product term; `.CLKF` of a latch is its enable. A register has `.SETF` or
`.RSTF`, not both, and a latch has neither. `.TRST` is the output enable.
JK and SR equations become D registers, and a T register is one whose XOR
term reads its own output. With gate splitting on, a sum is split above 16
product terms, the four clusters that a macrocell can take: a part of it
moves into a node, for which the fitter chooses a macrocell.

An equation that is written as an XOR, with `:+:` or `:*:`, takes the XOR
term of its macrocell where that needs fewer product terms than the sum: one
half becomes the term and the other the sum beside it. The parity of five
inputs is then the XOR term and eight product terms instead of 16, and bit
*n* of a counter with an enable is two instead of *n* + 2. The polarity of
the equation stays what the source and the project settings make it: the
complement of an XNOR goes into an XOR term of one literal, and with a
longer term the equation stays a sum unless the polarity setting is `Best
for device`. A T register has its XOR term in use. A register that the
project settings convert to the other type and an equation that is not
minimized stay sums.

`.CE` is the clock enable of a register on a clock pin: with `Q.CE = EN` the
register takes its data at a clock edge only while `EN` is true, and holds
it otherwise. The enable is one product term. It has no polarity of its
own: `/Q.CE = EN` is the enable `/EN`, and an enable that is always true is
none. A register on a product-term clock has no clock enable, and neither
has a latch. The equation exists for MACH 5 parts only.

The device has no polarity at the pin: a register holds the level of its
pin. For a signal that is declared active low, such as `/RES` above, the
compiler rewrites the equations for the signal of the pin. Set and reset
keep the meaning they have on the other families, where a reset clears the
register of the equation and an active-low output is its complement. An
output that is active low at the pin, by its declaration or by its equation
and not by both, therefore goes high on a reset and low on a set.

`machxl --emit-jedec` passes the design to the MACH 5 fit described under
[MACH 5](#mach-5), which chooses what the source leaves open.
`--placement FILE` reads a file as described under
[MACH 5 placements](#mach-5-placements), which can state places and any
other choice of the fit, and `--save-placement FILE` writes the placement
that was used. `PULL_UP` in the project settings is the `+pu` option of
`machfitr`. `--fitter-reports DIR` writes the fitter report, the placement
report and the timing report, and `--simulate` runs the `SIMULATION` section
on the fitted design, both described under
[Simulation and reports](#simulation-and-reports).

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
| `+p FILE` | Use the placement in a `.plc` file. For a MACH 5 part it states the choices that the fitter has to keep; see [MACH 5 placements](#mach-5-placements). |
| `-log FILE` | Accepted for compatibility; no log is written. |
| `--compatibility` | Place MACH446 designs and write MACH446's 129 power fuses as MACHFITR does. |
| `--save-placement FILE` | Write the complete placement of a MACH 5 fit: the given one and the records the fitter chose. Not a MACHFITR option. |
| `--fitter-reports DIR` | Write the reports of a MACH 5 fit: `DIR/NAME.RPT`, `DIR/NAME.PRD` and `DIR/NAME.TAL`. Not a MACHFITR option. |

Without options, partitioning is unbalanced, placement is not spread and no
iteration takes place, as in MACHFITR; MachXL projects normally select
`+r +s l=0 +g +c x=526336`. The output functions REG, T, G, C, RE, PR, OE and
the XOR forms are accepted, as are the names D, AR, AP, L, LE and LH for
them. An input `x.PIN` or `x.IO` reads the pin of `x`, its pad; `x.FB` or
`x.REG` reads the output of the macrocell of `x`. Another dotted input such
as `q0.R` names the signal `q0_R`, and signals that only the PLA names
become floating nodes.

The pin and the macrocell differ for an output with an output enable: while
the output is disabled, the pin carries what drives it from outside. The
bare name of such an output reads its pin when the output is combinatorial
and its macrocell when it has a register or latch (on MACH 5 parts: its
pin). A PLA that reads the other one, or both, gets a node `RN_x` that names
the macrocell of `x`: on MACH 1 to 4 parts an output pair with the functions
of `x` but its output enable, which shares the macrocell of `x`; on MACH 5
parts a node without functions that takes the place of `x`. Logic reads the
node from the macrocell and `x` from its pin. A T register with an output
enable on a MACH 5 part toggles from its macrocell through such a node too,
whatever drives its pin. Of an output without an output
enable, of an input pin and of a node both reads are the bare name, and two
inputs that read the same become one. `x.FB` of a signal without logic and
`x.PIN` of a node are errors. An active-low pin (`x-`) reads as the
complement of its pin level either way.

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

## ispMACH 4000 parts

`machfitr` also fits designs to the Lattice ispMACH 4000 parts: LC4032,
LC4064, LC4128, LC4256, LC4384 and LC4512 in their V, B, C, ZC and ZE
versions, and the LA4032, LA4064 and LA4128 automotive parts.

| Device | Packages |
| --- | --- |
| LC4032V, LC4032B, LC4032C, LA4032V | 44 TQFP, 48 TQFP |
| LC4032ZC | 48 TQFP, 56 csBGA |
| LC4032ZE | 48 TQFP, 64 csBGA |
| LA4032ZC | 48 TQFP |
| LC4064V, LC4064B, LC4064C, LA4064V | 44 TQFP, 48 TQFP, 100 TQFP |
| LC4064ZC | 48 TQFP, 100 TQFP, 56 csBGA, 132 csBGA |
| LC4064ZE | 48 TQFP, 100 TQFP, 64 csBGA, 64 ucBGA, 144 csBGA |
| LA4064ZC | 48 TQFP, 100 TQFP |
| LC4128V, LA4128V | 100 TQFP, 128 TQFP, 144 TQFP |
| LC4128B, LC4128C | 100 TQFP, 128 TQFP |
| LC4128ZC | 100 TQFP, 132 csBGA |
| LC4128ZE | 100 TQFP, 144 TQFP, 132 ucBGA, 144 csBGA |
| LA4128ZC | 100 TQFP |
| LC4256V | 100 TQFP, 144 TQFP, 176 TQFP, 100 caBGA, 256 fpBGA and ftBGA (128 or 160 I/O) |
| LC4256B, LC4256C | 100 TQFP, 176 TQFP, 256 fpBGA and ftBGA (128 or 160 I/O) |
| LC4256ZC | 100 TQFP, 176 TQFP, 132 csBGA |
| LC4256ZE | 100 TQFP, 144 TQFP, 144 csBGA |
| LC4384V, LC4384B, LC4384C | 176 TQFP, 256 fpBGA and ftBGA |
| LC4512V, LC4512B, LC4512C | 176 TQFP (128 I/O), 256 fpBGA and ftBGA (208 I/O) |

A part is named as Lattice orders it, `LC4064ZE-7TN100C`, or by device
and package, `lc4064ze-tq100`. The 256-ball LC4256 parts come with 128 or
160 I/O cells: `LC4256V-75F256AC` and `lc4256v-fp256a` name the first,
`LC4256V-75F256BC` and `lc4256v-fp256b` the second. The input is a `.tt4` PLA, or a fitter PLA
whose `#AMD DEVICE` names an LC4000 part:

```sh
machfitr design.tt4 -dev LC4064V-75T100C
machfitr design.tt4 -lci design.lci
machfitr design.pla
```

The JEDEC file is written beside the input. `.tt4` inputs read the
functions D, T, C, CE, AR, AP, OE, LH (a latch enable) and the XOR halves
X1 and X2; inputs with `.Q` and `.D` read a macrocell, `.PIN` reads a pin.
A fitter PLA uses the functions of the [previous section](#fit-a-pla-from-another-compiler)
and pin numbers of the package. There, as in a `.tt4` input, `x.LH` is the
enable of a latch: `x.D` (or `x.REG`) is then the data of that latch, not of
a register. The bare name of an output with an output
enable reads its pin, of another signal with logic its macrocell; `x.io`
(or `x.PIN`) reads the pin and `x.reg` (or `x.FB`) the macrocell, which are
separate sources of the switch matrix. A node number in its `#AMD NODE` line
counts the macrocells from 2 and is checked; the fitter places the node
(an `-lci` `Node` entry fixes it). Its registers and latches power up low.
A register or latch on an active-low pin (`q-:15`) powers up with its pin
high: its macrocell holds the complement, with the reset and preset
exchanged, and logic that reads the signal reads its complement.

A register or latch whose data is an input pin (`R.D = IN` or `R.T =
IN`, the pin read as it is) uses the input register of the pin: the
macrocell of the pin's I/O cell takes its data straight from the pad. Its
clock (a block clock or a product term), clock enable, reset and preset
are those of any macrocell. It needs no product term and no GLB input
for the data, and its setup time at the pin is shorter. The fitter uses
it when the pin is fixed (by the PLA or the `.lci` file) and that
macrocell is free for the register, which can then reach its own pin, if
it has one; one register per pin. Where the design leaves the pin free,
the fitter fits the design as it is first, then again with the pin on an
I/O cell whose macrocell that fit gives the register or leaves free (in
the GLB of the register, else in another), and keeps the second fit when
it takes no more macrocells, product terms and GLB inputs and its longest
path is no longer (with timing targets: it misses them by no more).
Inputs that also clock, enable, set or reset logic or enable outputs,
and 5 V tolerant ones, keep the pins the fitter gives them. The report lists such a register with
the kind `D-in`, `T-in` or `L-in` (a latch). A fit with input
registers is also made without them; the fit with them is kept unless
it needs more product terms or more GLB inputs. The placement for speed
is made both ways too and judged like any other.

The ZE parts have an oscillator (nominally 5 MHz) and a timer that
divides it by 128, 1024 or 1048576 (TIMER_DIV). Their outputs OSCOUT and
TIMEROUT replace the feedback of two macrocells, whose outputs drive the
inputs DYNOSCDIS (high stops the oscillator and resets the timer) and
TIMERRES (high resets the timer): A15 and B15 of the LC4032ZE, A15 and
D15 of the LC4064ZE, A15 and G15 of the LC4128ZE, C15 and F15 of the
LC4256ZE. A design uses them through four nodes:

- In a fitter PLA, the nodes `OSCOUT` and `TIMEROUT` (in any case),
  which have no logic and are read like other signals, and `DYNOSCDIS`
  and `TIMERRES`, which have logic. The divider is the property
  `#$ PROPERTY LATTICE TIMER_DIV = 1024` (cupl: `PROPERTY LATTICE {
  TIMER_DIV = 1024 };`); the default is 128. A `.tt4` input can name the
  nodes the same way.
- In an `.lci` file, `OSCTIMER = DYNOSCDIS, TIMERRES, OSCOUT, TIMEROUT,
  TIMER_DIV;` in the section `[OSCTIMER Assignments]` names the signals
  of the design, `-` for one it does not use; for example
  `OSCTIMER = -, tmr_reset, -, tmr_clk, 1048576;`.

The fitter places the logic of DYNOSCDIS and TIMERRES in the macrocells
of the oscillator and timer, keeps these macrocells for them when only
the outputs are used, and leaves the oscillator off when the design does
not use it. The report lists them under `Oscillator`.

| Option | Meaning |
| --- | --- |
| `-dev PART` | The part. It overrides the part of the `.lci` file and of the PLA. |
| `-lci FILE` | Constraints: `[Device]` `PartNumber`, `Speed` and `Default_Device_IO_Types`; `[Location Assignments]` with `Pin` (pin number or ball) and `Node` (GLB and macrocell) entries; `[IO Types]` (`_OD` types are open drain; LVTTL, LVCMOS33 and PCI set the high input threshold; the outputs of an I/O bank share its supply, 3.3 V for LVTTL, LVCMOS33 and PCI, else 2.5, 1.8 or 1.5 V, which open-drain outputs and inputs do not need, but 5 V tolerant `_5V` pins need a 3.3 V bank; the fitter places outputs by the supplies, and a design whose outputs need more supplies than the part has banks does not fit); `[Slewrate]` `SLOW` or `FAST` and `[Pullup]` `UP`, `DOWN`, `HOLD` or `OFF` per signal, or as the `Default` of the signals without one, and `SLOW = a, b, ...;` lists; `[Fast Bypass]` `FORCED = a, b, ...;` puts outputs on the 5-PT fast path, `NONE = ...;` keeps them off it; `[Timing Constraints]` the [timing targets](#timing-targets). Constraints of signals the design does not have are ignored. |
| `--fitter-reports DIR` | Write `DIR/NAME.rpt`: the use of macrocells, terms and GLB inputs, the pin and macrocell of every signal, the global output enables, the oscillator and the path delays. |
| `-str tPD N` | Time the fit at speed grade -N (`7`, `-7`, `7.5` or `75`). Default: the grade of the part number, else the `Speed` of the `.lci` file, else the fastest grade of the device. |
| `-str timing_driven ON\|OFF\|SPEED` | [Timing-driven fitting](#timing-driven-fitting), `ON` by default: the fitter also fits the design for speed and keeps that fit when its longest path at the speed grade is shorter (or as long, with shorter paths elsewhere) and it takes no more macrocells, product terms or GLB inputs. `SPEED` also lets the fit for speed [spread the logic](#spreading-for-speed) over more GLBs, with more GLB inputs. `OFF` fits for density only. The report says which fit it kept (`Placement`). |
| `-str tpd_target NS`, `-str tco_target NS`, `-str tsu_target NS`, `-str fmax_target MHZ` | A [timing target](#timing-targets) for all paths of its kind: tPD, tCO and tSU in ns, fMAX in MHz. |
| `-str timing_report ON\|OFF\|ALL` | The path delays in the report: `ON` (the default) the worst path of each output and register, `ALL` also every path, `OFF` none. |
| `-str Verilog_sim SDF\|VERILOG\|OFF` | Write the [Verilog netlist](#timing-simulation) of the fit beside the input (`NAME.vo`), with `SDF` also its delays (`NAME.sdo`). Default: `OFF`. |
| `-str timing_netlist ON\|OFF` | The same as `-str Verilog_sim SDF` or `OFF`. |
| `--spread` | Spread the logic over the GLBs instead of packing it. |
| `-t` | No input registers. |
| `-sh` | Zero hold time for the input registers (`+sh`, the default: their nonzero hold time). |

### Path delays

The report ends with the path delays of the fit at its speed grade:
worst-case values in ns, summed along the paths of the fitted design with
the internal timing model of the device. For each output the
propagation delay from the inputs (tPD), clock to output (tCO), set or
reset to output (tR) and the output enable and disable times (tOE, tOD),
and whether the output comes from the macrocell of its I/O cell directly,
through the output routing pool or on the 5-PT fast path; for each register its clock, the
setup and hold times of its data and clock enable against the clock pins;
for each clock pin the longest register to register path and fMAX; and
the worst tPD, tCO, tSU and fMAX of the design.

A path adds up the input buffer (tIN; tGCLK_IN for a block clock, tGOE for
a global output enable pin), the switch matrix (tROUTE, and tBLA for each
further GLB that reads the signal), the product terms (tMCELL, tEXP for
each SuperWIDE step; tPTCLK, tBCLK, tPTSR, tBSR, tPTOE and tGPTOE for the
controls), the macrocell (tPDi, tCOi, tGOi, tPDLi, tSRi; tFBK where it
feeds the switch matrix again), the output routing (tORP) and the output
buffer (tBUF, tEN, tDIS). The setup and hold times are tS and tH (tS_PT
with a product term clock, tST and tHT for a T register, tSL and tHL for a
latch, tCES and tCEH for a clock enable). An input register takes its
data from the input buffer through tINREG (and tINDIO with zero hold
time); its setup and hold times are tSIR and tHIR (tSIR_PT and tHIR_PT
with a product term clock), but a T register keeps its setup time tST
and a latch its tSL and tHL. I/O standards add tIOI at the
input and tIOO at the output; the default is LVCMOS 1.8 V, which adds
nothing. The 5 V tolerant types (`LVTTL_5V`, `LVCMOS33_5V`) have the
adders of their standard. A slow slew rate adds tSLW to tBUF and tEN.
The oscillator outputs start their paths like input pins: OSCOUT after
tOSCOD (4.0 ns), TIMEROUT after tTMRCO (6.0, 7.5 or 12.5 ns for the
dividers 128, 1024 and 1048576; 2.0 ns more at -7), each with tFBK into
the switch matrix.
The inputs of the oscillator have a table of their own, `Oscillator
inputs`: the paths from the input pins (tPD) and the clock pins (tCO) of
the logic that drives DYNOSCDIS and TIMERRES, through that logic, to the
output the input acts on: DYNOSCDIS to OSCOUT with tOSCEN and tOSCOD
(9.0 ns), TIMERRES to TIMEROUT with tTMRRSTO (5.0 ns, 7.0 ns at -7).
These paths end inside the device. They count toward no worst path, no
fMAX and no timing target, and the fitter does not choose between fits
by them. The timing netlist does not carry them either: its oscillator
takes DYNOSCDIS and TIMERRES at its own clock edges, so they appear in
the report only.

The speed grades are: V, B and C parts -2.5, -2.7, -3, -3.5, -5, -7.5
and -10 (the fastest one by device size); ZC parts -3.5, -3.7, -4.2,
-4.5 (by device size), -5 and -7.5; ZE parts -4 (LC4032ZE and LC4064ZE,
each with its own values), -5 and -7; the automotive parts -7.5. A register output that drives the I/O cell of its
own number bypasses the output routing pool and saves tORP; the ZE parts
always use the pool. A combinatorial output on the 5-PT fast path takes
tPDb from its product terms to the output buffer instead of tMCELL, tPDi
and tORP: the tPD of the data sheet against tPD_MC.

### Timing-driven fitting

With `-str timing_driven ON` the fitter fits a design for density, then
three times for speed, and keeps the fastest of the fits for speed that
takes no more macrocells, product terms or GLB inputs than the fit for
density. All fits for speed place the outputs that can take the 5-PT fast
path first, in the macrocells of free I/O cells, and other outputs in the
macrocell of their own I/O cell where they can. The first partitions the
design anew. The second starts from the partition of the fit for density
and moves macrocells between GLBs only where that lowers the GLB inputs
or, with as many inputs, the GLBs that read critical signals: every
further GLB that reads a signal adds tBLA to all paths through it. A
signal is critical by its slack in the fit for density, the time by which
the longest path through it is shorter than the longest path of the fit
(or its [target](#timing-targets)): it counts fully on the longest path
and not at all from 2 ns of slack on.
The fitter does not copy logic into more GLBs to save tBLA: a copy takes
a macrocell and its product terms, which a fit for speed may not take
beyond the fit for density, and saves at most tBLA, 0.04 or 0.05 ns, for
each GLB.

The second fit for speed also orders the terms of each sum by the time
they settle in the fit for density, the latest first. A sum that needs a
SuperWIDE chain fills the allocator of its own macrocell first, so its
latest terms do not take the tEXP of the chain; of the ways to split a
sum between the allocators of its chain the fitter tries first the one
whose terms settle at the macrocell first, each step adding tEXP. The
timing model charges tEXP for each SuperWIDE step only: clusters steered
to the next macrocells add no delay.

The allocation of the first and the second fit for speed takes, in each
GLB, the first placement of its macrocells and SuperWIDE chains that
fits. The third fit for speed repeats the faster of the two (or the
first, when neither is faster than the fit for density), but its
allocation tries placements in each GLB and keeps the one whose sums
settle first, as in the fits that [spread the logic](#spreading-for-speed).
Wide sums that share a GLB then take fewer SuperWIDE steps, with no more
GLBs or GLB inputs.

### Spreading for speed

A fit for density packs the logic into as few GLBs as the GLB inputs
allow, and the fits for speed keep to its GLB inputs. Wide sums that
share a GLB then compete for its product term clusters: a sum that does
not find the clusters it needs next to its macrocell takes a SuperWIDE
step more, tEXP on all its paths. With `-str timing_driven SPEED`, and
with [timing targets](#timing-targets) that the fits within the resources
of the fit for density miss, the fitter also makes fits for speed that
spread the logic over more GLBs:

- The partition places each macrocell in the GLB whose product terms are
  fewest, counting a sum in whole clusters, and then moves and swaps
  macrocells to even them out, as long as every GLB has the inputs. It
  uses as many GLBs as the fit for density first, then one more at a
  time, until two more bring no faster fit: every further GLB that reads
  a signal adds tBLA to its paths.
- The allocation of each GLB tries placements of its macrocells and
  SuperWIDE chains and keeps the one whose sums settle first, with the
  output routing and the 5-PT fast path counted, rather than the first
  that fits; it stops early when every sum takes as few SuperWIDE steps
  as its terms allow. The third fit for speed of
  [timing-driven fitting](#timing-driven-fitting) allocates the same way.

Such a fit is kept when it is faster (with targets, when it misses them
by less) and takes no more macrocells and product terms than the fit for
density; it may take more GLB inputs and GLBs. Without `SPEED` and
without a target missed, the fitter makes none of these fits.

### Timing targets

Timing targets bound the paths of a design. In the `.lci` file they are
the entries of the section `[Timing Constraints]`: a kind (`tPD`, `tCO`,
`tSU`, `fMAX`, each with any suffix, such as `fMAX_1`), its limit in ns
(fMAX in MHz) and the signals of the paths, the one they start from and
the one they end at; `*` or no name is any signal:

```
[Timing Constraints]
tPD_0 = 7.5, *, y;       // from any input pin to the output y
tCO_0 = 6, clk;          // from the clock pin clk to any output
tSU_0 = 4, d, q;         // from the input d to the register q
fMAX_0 = 100, clk, clk;  // registers clocked by clk: period 10 ns
```

tPD runs from an input pin to an output, tCO from a clock pin to an
output, tSU from an input to a register (its setup time against the
clock), fMAX between the registers of a clock. `-str tpd_target`,
`tco_target`, `tsu_target` and `fmax_target` set a target for all paths of
their kind. Timing-driven fitting measures the slack of the signals
against the targets of the paths through them (paths without a target
against the longest path without one), fits once more with the slack as
without targets, and keeps the fit for speed that misses its targets by
least: the most it misses one by first, then the sum of the misses, then
the longest path. The fit is thus never further from the targets than
the one made without them. When all these fits miss a target, the fitter
also [spreads the logic](#spreading-for-speed) over more GLBs, as with
`-str timing_driven SPEED`. The report lists each target
with its limit, the longest path it bounds and the slack (`Timing
targets`). A target missed is a warning: the fit is written all the same.

When the environment variable `FUSECRAFT_FIT_SUMMARY` names a file,
`machfitr` writes the longest path of the fit to it (`delay 10.450`, in
ns): FuseCraft chooses between two fits of a design by it. Without it,
`LINCUPL_FIT_SUMMARY` is read, the name FuseCraft used before 3.0, when
it was called LinCUPL.

### Timing simulation

With `-str Verilog_sim SDF`, `machfitr` writes the fitted device as a
Verilog netlist, `NAME.vo`, and its delays as an SDF 3.0 file,
`NAME.sdo`. The module is named after the input file and has a port for
each pin the design uses, named after its signal; an output with an
enable is an `inout`. Every element of the fit is one instance of a cell
of `lc4k_cells.v`, which is installed in `share/machxl/verilog`: the
input buffer of a pin (with its pull-up, pull-down or bus keeper), each
GLB input of the switch matrix, each product term, the sum and XOR gate,
the macrocell's register, latch or combinatorial output (an input
register takes its data from the input buffer through `A6$inreg`), the
polarity of a control, the output enable and the output buffer (open
drain where the I/O type says so), and the oscillator and timer of a ZE
part (`lc4k_osctimer`, instance `OSCTIMER`, at its nominal 5 MHz; the
instances `OSCTIMER$oscout` and `OSCTIMER$timerout` carry the output
delays). The instance names give the macrocell (`A12$reg`), the GLB
(`A$gi3` is input 3 of GLB A) or the pin (`P12$obuf`) of each one.

The cells have no delays of their own. The SDF file gives each instance
the delay the path delay report counts for it, so the delays along a
path add up to the one in the report: the input buffers tIN, tGCLK_IN or
tGOE with the input adder of the I/O standard, a GLB input tROUTE with
tBLA (and tFBK for a macrocell output), a product term the delay of what
it drives (tMCELL and tEXP for each SuperWIDE step into the sum; tPTCLK,
tBCLK, tPTSR, tBSR, tPTOE or tGPTOE for a control), the data of an input
register tINREG (with tINDIO), the macrocell tPDi, tCOi, tGOi, tPDLi and
tSRi, the output enable tEN and tDIS, and the
output buffer tORP (unless the output bypasses the routing pool), tBUF,
the output adder and the slew rate. The setup and hold times of the
registers and latches are `SETUP` and `HOLD` checks of the SDF file. For
simulators without SDF timing checks, such as Icarus Verilog, define
`LINCUPL_TIMING_CHECKS` (the macros and the violation lines keep the
names that FuseCraft's own cells and timing simulation use, from when it
was called LinCUPL): the registers and latches then check the same
limits themselves and print a line for each violation,
`LINCUPL_TIMING_VIOLATION`, the time in ps, the instance, `setup` or
`hold`, the input (`d`, `t` or `ce`), the limit and the interval in ps.

Simulate with the SDF file annotated, for example with Icarus Verilog:

```sh
machfitr design.tt4 -dev LC4064V-10T100I -str Verilog_sim SDF
iverilog -g2012 -gspecify -DLINCUPL_SDF_ANNOTATE -DLINCUPL_TIMING_CHECKS -o sim testbench.v design.vo \
  /usr/local/share/machxl/verilog/lc4k_cells.v
vvp sim
```

`LINCUPL_SDF_ANNOTATE` makes the module annotate itself from `NAME.sdo`;
a testbench can call `$sdf_annotate` for its instance instead. Without
the SDF file, or with `-str Verilog_sim VERILOG`, the netlist simulates
the logic only.

### How the fitter works

The ispMACH 4000 part has GLBs of 16 macrocells. Each GLB takes 36 inputs
from the switch matrix and has 80 product terms in clusters of five, one
cluster per macrocell, and three shared terms for clock, initialization
and output enable. A cluster's sum goes to its own macrocell or one of
three neighbours; a macrocell can pass its sum four macrocells on
(SuperWIDE) for up to 80 terms. The device model (`src/lc4k/`: fuse
layout, switch matrix options, output routing and packages) is shared
with [FuseCraft](https://github.com/reinauer/FuseCraft)'s JEDEC tools
(FuseCraft was called LinCUPL before 3.0); `tools/lc4k_import.py` copies
it from a FuseCraft checkout and checks that both agree.

The fit runs in these steps:

1. Mapping. Every signal with logic takes a macrocell. Its sum goes to the
   clusters; a single-term XOR half or a single-term function takes term 0
   as the XOR input. Controls must be one product term or its complement:
   clock (a block clock when the clock is a clock pin alone, else term 1),
   clock enable (term 2), reset or preset (term 3 or the shared
   initialization term, the other one asynchronous through term 2) and
   output enable (term 4). A control that needs more becomes a
   combinatorial node of its own; controls of the same function share
   one node.
2. Output enables. Outputs read the four global output enables instead
   of a term 4 each, those of the most outputs first: an input that
   enables outputs alone, at a GOE pin (GOE0 and GOE1, GOE2 and GOE3 on
   the LC4032) that is free or where the constraints put it, with the
   polarity the enable asks for; otherwise a line of the OE bus, driven
   by the shared output enable term of one GLB. Enables beyond the four
   keep term 4.
3. Partition. The macrocells are spread over the GLBs within their
   macrocells, I/O cells, terms, clusters and 36 inputs. Pins and nodes the
   constraints fix stay in their GLB. Each macrocell first goes to the GLB
   that suits it best; moves and swaps between GLBs then bring every GLB
   within its inputs and lower the inputs in use. Each shared output
   enable term of the OE bus goes to the GLB where it adds the fewest
   inputs.
4. GLB allocation. For each GLB the fitter chooses the block clock
   polarities, the shared clock or clock enable term and the shared
   initialization term, then places the macrocells: every output must reach
   its I/O cell through the output routing, and a dynamic program steers the
   clusters to the macrocells that need them, with SuperWIDE chains for
   large sums.
5. Routing. The inputs of every GLB are matched to its 36 switch matrix
   multiplexers. A source that cannot be routed moves to another
   macrocell; inputs without a pin are placed on a pin from which every
   GLB that reads them can route them.
6. The fuse map: unused macrocells and I/O cells are set to their quiet
   state, outputs use the output routing (or its bypass where the
   macrocell is the I/O cell's own), and the JEDEC file names the pins and
   nodes in `NOTE PINS` and `NOTE NODES`. What the design leaves open
   follows the device defaults. Product terms that nothing reads stay
   erased, as in a blank device. A term that a sum or a control reads
   but the fit leaves unused is cleared, which makes it false. A register
   whose data is constant true takes it from term 0 of its cluster,
   erased and therefore true, through the XOR gate. On the ZE parts the
   power guard is off for the pins the design reads and on for all
   others. Each GLB's block input enable, its shared output enable term,
   is cleared unless an OE bus line takes it, so the unread pins stay
   held. A combinatorial output in the
   macrocell of its I/O cell whose sum lies in the macrocell's own
   cluster takes the 5-PT fast path (not on the ZE parts): the pin reads
   the sum of the cluster, true or inverted, and the macrocell keeps the
   function for the feedback. A single term in term 0 joins the sum when
   the cluster stays with its macrocell. A sum fills
   its own cluster before the clusters steered to it. Outputs that the
   constraints force onto the fast path keep their cluster and take the
   macrocell of their I/O cell; `NONE` keeps an output off it.

When a step fails, the fitter moves the macrocell that caused it to
another GLB and starts again. It reports the step that failed last.

Timing-driven fitting runs these steps twice: once for density, as
above, and once for speed. For speed, outputs that can take the 5-PT
fast path (combinatorial, their terms and output enable term within one
cluster) are placed first, in the macrocells of free I/O cells, and keep
their clusters where the steering allows; other outputs also prefer the
macrocell of a free I/O cell, which needs no output routing pool. The
fit for speed is kept when the path delays at the speed grade improve
(the longest path first, then the sum of the longest path of each output,
register and clock) and it takes no more macrocells, product terms or GLB
inputs.

The larger parts have fewer I/O cells than macrocells: 8 per GLB (10 on
the 160-I/O LC4256, 4 in some GLBs of the 208-I/O LC4512), so their
outputs take the macrocells that reach those I/O cells.

Input registers, macrocells shared by outputs of the same function, and the oscillator and timer of the ZE
parts are not supported yet.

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

For a MACH 5 part `--fitter-reports DIR` writes three reports, with `machxl
--emit-jedec NAME.pds` and with `machfitr NAME.pla` alike: the fitter report
`DIR/NAME.RPT`, the placement report `DIR/NAME.PRD` and the timing report
`DIR/NAME.TAL`. After a summary of the run the fitter report has these
sections:

| Section | Contents |
| --- | --- |
| `Design_Summary` | Input, output and bidirectional pins, flip-flops and product terms of the design. |
| `Device_Resource_Summary` | Clock pins, I/O pins, macrocells, array inputs, product terms, clusters and segment-interconnect lines: available and used. |
| `Blocks_Resource_Summary` | The same for every segment and every block. |
| `Optimizer_and_Fitter_Options` | Whether the design states pins, whether a placement file was given, and which groups of choices the fitter made itself. |
| `Pinout_Listing` | Every pin of the package with its type, its block and pad and its signal. `*` marks a pin that the design states. |
| `Input_Signal_List`, `Output_Signal_List`, `Bidir_Signal_List`, `Buried_Signal_List` | Every signal with its pin or macrocell, its block, its product terms and clusters, its kind of macrocell, the blocks that read it, and power level and slew rate. |
| `Signals_Fanout_List` | For every signal the signals whose logic reads it. |
| `BLOCK_xx_LOGIC_ARRAY_FANIN` | The 32 array inputs of a block with the signal on each. |

The lists follow the order in which the design declares its pins and nodes. A
bidirectional pin is one with an output enable term whose pin logic reads
back. `Cls` is the number of clusters that the product terms of a signal
amount to at four terms a cluster; the summaries count the clusters in use,
where a macrocell whose logic needs no cluster, or has an XOR term, counts
with its own. `TFF` is a register fed by the XOR of its sum with its own
output. The three columns `Pre`, `Res` and `OE` of the lists stay empty. The
report has no section with times and none with equations. Apart from the
date in its summary the report follows from the fit alone. Parts of the
other families have no report when the input is a PLA.

A fit that is refused leaves a report with the refusal and with what the fit
got to. When no placement holds the design that is the `Design_Summary`.
When the fit is refused after every signal has its place, by the clusters,
control terms or clock lines of a block or by the router, the report has the
`Design_Summary`, the `Pinout_Listing` and the four signal lists with those
places, and a section `BLOCK_xx_AS_REFUSED` for every block that the refusal
names: its functions with their product terms, and the signals that its
logic reads, of which a block takes 32. In these lists a block reads what
its logic reads, and a pin with an output enable counts as bidirectional
when logic reads it, since the fit has no routes. A refusal that comes
before the design is read, such as an unknown part, leaves the refusal
alone.

The placement report of a MACH 5 fit has the tables of the other families
where the part has the same things, and tables of its own for its
interconnect:

| Table | Contents |
| --- | --- |
| `Placement Completion` | For every block its macrocells, bonded I/O pins and array inputs, available and used; then the clock pins, the lines of every segment and the segment-interconnect lines in use. |
| `Signal Fanout Table` | Every signal with its block, its kind and its pin, and the blocks whose logic array reads it, four letters a segment. |
| `Device Pin Assignments` | Every pin of the package with its type, its block and pad and its signal. `*` marks a pin that the design states. |
| `Macrocell (MCell) Cluster Assignments` | For a block the signal in each macrocell with the product terms of its sum and of its XOR term, and the macrocell that each cluster serves. |
| `Clock Lines and Control Terms` | For a block the clock pin of each clock line, and for each macrocell its clock line or clock term, and its terms for clock enable, set or reset and output enable. |
| `Logic Array Fan-in` | The 32 array inputs of a block: the signal, its source, and `Local` or the line of the segment that the input reads; behind a line that takes a segment-interconnect line, that line and the line of the segment that drives it. |
| `Block Interconnect Lines` | For a segment every line in use: its signal, what drives it, and the array inputs and segment-interconnect lines that take it. |
| `Segment Interconnect Lines` | Every line in use: its signal, the line of the segment that drives it, and the lines of the segments that take it. |

The tables of a block are written for the blocks that hold something, the
table of a segment for the segments with a line in use. A source is a
macrocell (`Mcell 0B-03`), a pin (`IO Pin`, `Clk Pin`) or, for a buried
signal that is read from the pad of its macrocell, that pad (`Pad`). The
tables state what the records of the
[placement](#mach-5-placements) of the fit state: places, clusters, clock
lines, control terms and every route.

The timing report of a MACH 5 fit counts interconnect levels, not time, as
the timing report of the other families counts passes through the switch
matrix. A block reads a signal through one level when the source is a
macrocell or a pin of the block itself, through two when a
block-interconnect line of the segment carries it, and through three when a
segment-interconnect line does. The report first lists every signal with
each block that reads it and the levels of that route. Its second table has
the least and the greatest number of levels of the paths of a signal, a
path being a chain of routes through combinatorial macrocells: `TSU` from an
input pin to a register, `TCO` from a register to an output pin (0 for a
register on a pin), `TPD` from an input pin to a combinatorial output pin
and `TCR` from a register to a register. The paths follow the sum and the
XOR term of a macrocell, not its clock, set, reset or output enable; a latch
counts as a register. A design with a combinatorial loop has no second
table. A fit that is refused writes neither of the two reports.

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

For a MACH 5 part the simulation runs on the design as it was fitted: every
macrocell with its sum, XOR term and polarity, the clock of its register
with its edge or the enable of its latch, its set or reset and its output
enable. `SETF`, `CHECK` and the reports use the signals as the source
declares them, also those that are active low. A register and a latch hold a
low pin level at power-up. A register with a clock enable takes its data at
a clock edge only if the enable was true before the edge. Logic that reads
an output with an output enable reads its pin, also when the output is
registered: while the output is disabled, it sees what `SETF` drives onto
the pin, and an unknown value when nothing drives it. `CLOCKF` pulses a
clock that is declared active low to its true level and back. The history
lists the signals by pin and then the buried ones, without the supply pins.
The result does not depend on where the signals are placed, and `SIM_PLACE`
has no effect. The JEDEC file of a MACH 5 part carries no test vectors, so
`--simulate` leaves the file as it is.

### MACH 5 placements

For a MACH 5 part the file of `+p FILE` states the choices of the fit that
the fitter has to keep: the pins of some signals, the place of every signal,
or every choice down to the routes. Without the file the fitter chooses
everything. The file has one record a line: the kind, then its fields. A
semicolon starts a comment. Every other line must be a record of the kinds
below; the letter case of kinds and words is ignored. The fitter finds the
select codes, the literals and the fields of the macrocell and block words
in the tables of the device. It refuses a placement that states a part of a
group of records which it would otherwise choose itself, that states
clusters, control terms, clock lines or routes while it leaves the place of
a signal open, or that the device or the design does not allow, such as a
line that a mux does not offer, two signals on one resource or a product
term in a row that holds another.

Blocks are named by segment and letter, `0A` to `7D`. Macrocells, clusters,
array inputs, clock lines and interconnect lines are counted from 0. A row
is a control term, `OE0`, `OE1`, `RI0` to `RI2` or `CK0` to `CK3`, or a
term of a cluster as `CLUSTER.TERM`.

| Record | Choice |
| --- | --- |
| `Pin PIN SIGNAL` | The pin of a signal, by number or by ball. As in the placements of the other families, a further word is ignored. |
| `Node NUMBER SIGNAL` | The macrocell of a buried signal: 16 × block + macrocell + 2. A further word is ignored. |
| `Power BLOCK LEVEL` | Power of a block with logic: `Low`, `MedLow`, `MedHigh` or `High`. Without the record it is `High`. |
| `Slew SIGNAL Fast` or `Slow` | Slew rate of the macrocell of a signal with logic. Without the record it is fast. |
| `PinClock BLOCK SELECTOR SIGNAL` | The clock pin of a block's clock line 0 (selector 0), clock line 1 (selector 1) or clock lines 2 and 3 (selector 2). |
| `Clock BLOCK LINE SIGNAL` | The clock line of a register on a clock pin. Line 2 is the rising and line 3 the falling edge of their pin. |
| `Control BLOCK TERM SIGNAL.FUNCTION` | The control term of a function: `OE` in `OE0` or `OE1`; `RE` or `PR` in `RI0` to `RI2`; the enable `C` of a latch in `RI2`; a product-term clock `C` in `CK0` or `CK3`; the clock enable `CE` in the term of its clock line. |
| `Cluster BLOCK CLUSTER SIGNAL` | A cluster whose terms go to the macrocell of a signal. |
| `Term BLOCK CLUSTER.TERM SIGNAL NUMBER` | The row of a product term of a signal. `NUMBER` counts its terms from 0 in the order of the PLA. |
| `Input BLOCK INPUT SIGNAL LINE` | The block-interconnect line that an array input reads a signal from, or `Local` for the macrocell or pad of the input's own number. |
| `Feed SEGMENT LINE SIGNAL SOURCE` | A signal drives a block-interconnect line from its macrocell (`Cell`), its pad (`Pad`) or its clock pin (`Clock`). |
| `Drive LONG SIGNAL SEGMENT LINE` | A block-interconnect line of a segment drives a segment-interconnect line. |
| `Listen SEGMENT LINE SIGNAL LONG` | A block-interconnect line of a segment takes a segment-interconnect line. |

A placement can leave five groups of records to the fitter: the places,
`Pin` and `Node`; `Cluster` and `Term`; `Control`; `PinClock` and `Clock`;
and the routes, `Input`, `Feed`, `Drive` and `Listen`. Of the places it can
state any number: the place of every signal is a record of its own, and the
fitter places the signals without one around those that have one. A pin or
node number in the `#AMD PIN` or `#AMD NODE` line of the PLA is such a
record too. Of each other group a placement has all records or none, and
none of them as long as a place is open, because their records name the
blocks that the places decide. Where it has none, the fitter chooses the
group.

The fitter chooses places when a signal with logic, or a signal that logic
reads, has none. Every pin signal then gets a pin and every signal with
logic a macrocell. The inputs that clock the most registers through a single
literal take the clock pins. The functions are divided among the blocks: a
block takes, one at a time, the function that adds the fewest signals to
those that the block reads already, until it reads 30, and for every
function the fitter asks whether the clusters, control terms and clock lines
of the block can still serve its macrocells. A function that is left over
goes into any block that stays within 32 signals, or takes the place of a
function that fits elsewhere. Single functions then move to another segment
where that lowers the number of signals read outside their segment. In a
block the outputs are spread over the pads and the buried functions take the
macrocells without a pin first; every input gets a pad in the block that
reads it most. Four orders of growth are tried, and the placement with the
fewest signals between segments is routed first. When the router refuses a
placement, a function moves out of a block that the router names and the
design is routed again; when that does not help, the next placement
follows, and then blocks that read up to 32, 26 and 22 signals. The same
PLA and placement give the same file on every platform. A design that cannot
be placed is refused with what did not fit: the functions that found no
block and how often the blocks ran out of block inputs, macrocells, pins,
clusters, control terms or clock lines; the signals between segments against
the segment-interconnect lines of the device; the input that found no pin;
or the last refusal of the router.

The groups after the places are chosen block by block,
from the macrocells that `Pin` and `Node` give the signals and from the
records that the placement states; the routes come last, because they depend
on which clocks are product terms. For a block the fitter chooses the
clusters of the product terms of each macrocell, its own first and then the
nearest free ones in its reach, at most four; `OE0` and `OE1` for the output
enables in the order of the macrocells; `RI0` to `RI2` for sets, resets and
the latch enable; and the clock lines, a product-term clock in line 3 or 0
and a clock pin in line 2, 3, 0 or 1. Where the placement does not say, the
clock of a register is a clock pin when it is one literal of the signal of a
clock pin, and a product term otherwise. On the dies with fewer than five
segments a latch rests on a clock line whose enable term is constant 0, the
first free one of lines 2, 0 and 1 at its macrocell; the registers of its
block get clock lines that leave it that line and that term. The fitter
refuses a block that cannot hold its logic and names what ran out: clusters
within reach of a macrocell, output enables, set/reset terms or clock lines.

A placement can leave the routes to the fitter. When it has no `Input`,
`Feed`, `Drive` and `Listen` record at all, `machfitr` routes the design
itself: every block reads the signals of its product terms, and the fitter
chooses the block-interconnect lines, the segment-interconnect lines and the
array inputs that bring them there. An input signal is read from its pin. A
signal with logic is read from its macrocell, and from its pad where the pad
carries the same signal: the pin of an output, or a pad that the package
does not bond out. A signal with an output enable is read from its pin only.
The router is a negotiation: every signal takes the cheapest of its routes,
a resource costs more the more signals want it and the more often it was
contested, and the signals on contested resources are routed again until no
line and no array input is shared. The same PLA and placement give the same
file on every platform. A placement with its routes left out fits to the
same logic as the complete one, not to the same fuses: the routes are chosen
anew. A design that cannot be routed is refused with the block whose array
inputs, or the segment whose lines, the named signals contest. A block reads
at most 32 signals. The router can give up on a design whose blocks all read
31 or 32 signals; its refusal does not prove that there is no routing. A
placement that states some routes must state all of them.

`--save-placement FILE` writes the complete placement of a fit: the given
one, followed by the records that the fitter chose, each group under a
comment line. That file fits to the same JEDEC file again.
`tools/mach5_placement.py --leave-out GROUP` writes the placement of a JEDEC
file without the group `clusters`, `controls`, `clocks` or `routes`, and
`--unrouted` is short for `--leave-out routes`. A placement with a group
left out fits to the same logic as the complete one, and to the same fuses
only where the fitter makes the same choice. `--leave-out places` leaves out
the `Pin` and `Node` records, and with them the four other groups and the
`Power` records, which name blocks: the placement keeps its `Slew` records
and the fitter chooses everything else.

Resources that no logic uses are filled by fixed rules: array inputs without
a signal are parked on free lines, clusters without terms are steered to
macrocells without logic or made constant 0, a register without set and
reset gets a reset term that is constant 0, unused pin-clock selectors name
a clock pin, and the turbo fuse is set unless every block runs at `Low`. The
placement states none of this, and none of it changes the logic of the
device.

The PLA of a MACH 5 design uses the output functions above with these
differences:

- `CE` is the clock enable of a register on a clock pin. The clock generator
  of a block either gates a clock pin with a term or takes the term as the
  clock, so a register on a product-term clock has no clock enable: the fit
  refuses one before it places anything and says why its clock is a product
  term.
- `C` of a register that a `Clock` record puts on a clock pin is one literal
  of the pin's signal: `1` for the rising and `0` for the falling edge. With
  a `Control` record it is a product-term clock.
- `C` of a latch is its enable. A `-` behind `C`, `RE` or `PR` complements
  the term where the device can: the product-term clock in `CK0`, the latch
  enable, and set or reset in `RI1` and `RI2`.
- `XORL` is the term of the macrocell's XOR input, `XORR` the sum beside it.
- A macrocell has no T flip-flop. The fitter makes a `T` function the sum
  of a register whose XOR term reads the register's own output, so such a
  register cannot have an XOR term of its own (`XORL_T`, `XORR_T`). A `-`
  behind `T` complements the function as it does behind any other: the
  register toggles while none of its rows is true. `machxl` writes no such
  function for a MACH 5 part.
- A macrocell has a set or a reset, not both. `RE` or `PR` without a product
  term and without `-` is no set or reset and takes no `Control` record.

`+pu` sets the pull-up fuse of an M5A part. `SIGNATURE` and `GROUP` records
have no effect and give a warning.

`tools/mach5_placement.py FILE.JED` reads the JEDEC file of a MACH 5 part and
writes `FILE.pla` and `FILE.plc`: the logic as the fuses hold it, and the
placement in these records. `machfitr FILE.pla +p FILE.plc` writes the
JEDEC file again. The script warns of every fuse of an unused resource that
the file does not hold the way the fitter fills it; `machfitr` writes such a
fuse the fitter's way.

`tests/mach5_logic.py FIRST SECOND` compares the logic of two MACH 5 designs,
each a PLA or a JEDEC file: the kind of every signal and its data, clock,
clock enable, set or reset, latch enable, output enable and polarity. It
compares functions for every value of their inputs, or for sampled values
where a function has more than 16 inputs, and names each signal that differs.
A `T` register of a PLA is compared as the register with the XOR term that
the fitter makes of it.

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

`lc4k_corpus` fits ispMACH 4000 designs that are not part of the
repository: set `LC4K_CORPUS` to a directory of `.tt4` files, each beside
the `.jed` file of a fit of the same design (and its `.lci` file, if
any), and `LC4K_JEDCOMPARE` to FuseCraft's `jedcompare`. Every design is
fitted with the pins of its `.jed` file and proved equivalent to it.
Without these variables the test is skipped.

`lc4k_verilog` simulates the Verilog netlists of ispMACH 4000 fits with
Icarus Verilog (`iverilog` and `vvp`) and is skipped where it is not
installed.

List the configured tests with:

```sh
ctest --test-dir build -N
```

There are currently 91 tests. If only 25 appear, CMake did not find Python;
install it and rerun configuration. To select an interpreter explicitly, add
`-DPython3_EXECUTABLE=/path/to/python3` to the CMake command.

Run just the optimizer tests with:

```sh
ctest --test-dir build -R espresso_optimizer --output-on-failure
```

The full test log is saved in `build/Testing/Temporary/LastTest.log`.
