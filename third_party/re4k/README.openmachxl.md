# ispMACH 4000 device tables

`src/lc4k/lc4k_tables.c`, `src/lc4k/lc4k_dev.h` and `src/lc4k/lc4k_dev.c`
describe the ispMACH 4000 dies: the product term array, the GLB input
multiplexers, the macrocell, I/O cell, GLB and device configuration
fields and the pins of every package. They are the files of FuseCraft
(https://github.com/reinauer/FuseCraft, BSD-2-Clause; called LinCUPL
before 3.0), unchanged, so that the fitter and FuseCraft's JEDEC tools
read every fuse map the same way. `tools/lc4k_import.py` copies them
from a FuseCraft checkout; with `--check` it reports files that differ.

FuseCraft generates the tables. The fuse layout of the LC4032, LC4064 and
LC4128 dies follows RE4k, https://github.com/bcrist/re4k, commit
`fd116f87057bc391a0e3c022c8e91d663a24c281`, Copyright 2022 - 2026
Benjamin M. Crist, under the MIT license. `LICENSE-MIT.txt` is the
licence text of that repository; the tables carry the notice in their
header, and the installation copies the licence to
`share/licenses/machxl/re4k-LICENSE-MIT.txt`.
