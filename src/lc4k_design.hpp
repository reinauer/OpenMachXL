#pragma once
// The design an ispMACH 4000 (LC4000) fit works on: signals with their
// logic as sums of products, the constraints of the pins and macrocells,
// and the readers of the inputs that describe it.
#include <map>
#include <optional>
#include <string>
#include <vector>

extern "C" {
#include "lc4k/lc4k_dev.h"
}

namespace machxl {
struct MachfitrPla;

namespace lc4k {
// A part: the device (LC4064ZE, ...) and its package.
struct Part
{
    const Lc4kDevice* device   = nullptr;
    const Lc4kPackage* package = nullptr;
    // The part as the input names it, such as LC4064ZE-7TN100C.
    std::string label;
    const Lc4kDie& die() const { return *device->die; }
    // LC4064ZE-TN100: the part without speed grade and temperature range.
    std::string part_name() const;
    // lc4064ze-tq100
    std::string short_name() const;
};

// The part a name selects: a Lattice part number with or without speed
// grade and temperature range (LC4064ZE-7TN100C, LC4064ZE-TN100), or the
// short name (lc4064ze-tq100, lc4064zetq100, LC4064ZE_TQFP100). A name
// that names an LC4000 device but no package, or a package the device is
// not made in, is an error; a name that is no LC4000 part gives nullopt.
std::optional<Part> select_part(const std::string& name);

struct Literal
{
    int net      = 0;
    bool negated = false;
    bool operator==(const Literal& other) const { return net == other.net && negated == other.negated; }
    bool operator<(const Literal& other) const { return net != other.net ? net < other.net : negated < other.negated; }
};
// The literals of a product term, sorted; no literals: the term is true.
using Product = std::vector<Literal>;

// A function of a signal: a sum of products, or with `inverted` its
// complement.
struct Cover
{
    bool present  = false;
    bool inverted = false;
    std::vector<Product> products;
    std::string label;  // the output label of the input
};

enum class Storage
{
    Input,
    Combinatorial,
    DRegister,
    TRegister,
    Latch
};

struct Signal
{
    std::string name;
    bool pin        = false;  // a pin of the design, else a buried node
    Storage storage = Storage::Input;
    // data: the D, T or latch input or the combinatorial function. With
    // `exclusive` present the function is data XOR exclusive.
    Cover data, exclusive;
    // clock: the clock of a register, the enable of a latch (it passes its
    // input while the enable is high).
    Cover clock, enable, reset, preset, output_enable;
    // Constraints.
    std::string location;  // the package pin, empty: the fitter chooses
    int cell = -1;         // the macrocell (16 * GLB + macrocell) of the logic
    int glb  = -1;         // the GLB of the logic
    // I/O settings; -1: the default.
    int slew       = -1;  // 0 fast, 1 slow
    int open_drain = -1;  // 1 open drain
    int pull       = -1;  // enum Lc4kPull
    int threshold  = -1;  // 0 high (2.5 V, 3.3 V), 1 low (1.5 V, 1.8 V)
    std::string io_type;  // the I/O standard (LVCMOS33, LVTTL_OD, ...), empty: the default
    // The 5-PT fast path of a combinatorial output: 1 the pin must take
    // it, 0 it must not, -1 the fitter chooses.
    int fast_path = -1;
    // The state of a register or latch at power-up: 0 low, 1 high, -1 the
    // fitter chooses (the state its reset, else its preset, drives).
    int power_up = -1;
    bool has_logic() const { return storage != Storage::Input; }
    bool registered() const { return storage == Storage::DRegister || storage == Storage::TRegister; }
};

// What logic reads of a signal: the output of its macrocell or its pin.
enum class NetKind
{
    Feedback,
    Pad
};
struct Net
{
    int signal   = 0;
    NetKind kind = NetKind::Feedback;
};

// The oscillator and timer of the ZE parts (OSCTIMER): the nodes its
// outputs drive, which the logic reads, and the signals whose logic drives
// its inputs; -1 for none. A design names them in its constraints
// ([OSCTIMER Assignments]) or by the node names OSCOUT, TIMEROUT,
// DYNOSCDIS and TIMERRES.
struct Oscillator
{
    int oscout   = -1;   // the oscillator, 5 MHz nominal
    int timerout = -1;   // the oscillator divided by `divider`
    int disable  = -1;   // DYNOSCDIS: high stops the oscillator and resets the timer
    int reset    = -1;   // TIMERRES: high resets the timer
    long divider = 128;  // TIMER_DIV: 128, 1024 or 1048576
    bool used() const { return oscout >= 0 || timerout >= 0; }
};

// A timing target of a design: the longest path of its kind between the
// signals it names takes at most `limit`. tPD: input pin to output; tCO:
// clock pin to output; tSU: data input pin to register (the setup time
// against its clock); fMAX: register to register on a clock, as the clock
// period. An empty name is any signal.
struct TimingTarget
{
    enum Kind
    {
        PD,
        CO,
        SU,
        FMAX
    };
    Kind kind = PD;
    int limit = 0;         // in units of 10 ps
    std::string from, to;  // fMAX: the clock in either
    std::string name;      // where it comes from: "tPD_0", "-str tpd_target"
};

// A target of kind `kind` ("tPD", "tCO", "tSU", "fMAX", any case) from a
// value in ns (fMAX: MHz; a unit may follow the number). Throws LogicError
// for an unknown kind or a value that is no positive number.
TimingTarget timing_target(const std::string& kind, const std::string& value, const std::string& name);

struct Design
{
    std::string name;
    std::string part;  // the part the input names, if any
    int default_slew = -1;  // of outputs without a slew rate of their own
    int default_pull = -1;  // of pins without a pull of their own
    std::string default_io_type;  // of pins without an I/O standard of their own
    std::string speed;            // the speed grade the constraints name ("-10"), if any
    std::vector<TimingTarget> targets;
    std::vector<Signal> signals;
    std::vector<Net> nets;
    Oscillator oscillator;
    std::map<std::string, int> index;
    // The net of a signal; added when it is new.
    int net(int signal, NetKind kind);
    int find(const std::string& name) const;
    int add(const std::string& name, bool pin);
};

// Reads a .tt4 PLA: a PLA of the functions D, T, C, CE, AR, AP, LH, OE
// and the XOR halves X1, X2 of a design, with the pins and nodes in "#$
// PINS" and "#$ NODES" lines and properties in "#$ PROPERTY" lines.
Design read_tt4(const std::string& text, const std::string& name);

// The design of a fitter PLA (#AMD records) for an LC4000 part.
Design design_from_pla(const MachfitrPla& input, const Part& part);

// Takes the nodes OSCOUT, TIMEROUT, DYNOSCDIS and TIMERRES (in any case)
// for the oscillator, where the design has them. The readers call it.
void name_oscillator(Design& design);

// A PROPERTY statement of the source without its keyword: "LATTICE
// TIMER_DIV = 1024" sets the timer divider; others have no effect.
void apply_property(Design& design, const std::string& property);

// Checks that the logic reads a node without logic only as an output of
// the oscillator, and the oscillator: its outputs are nodes without logic,
// its inputs signals with logic, the divider one of the three. Throws
// LogicError. The fitter calls it once the constraints are applied.
void check_sources(const Design& design);

// Applies a constraint file: the part and speed grade ([Device]
// PartNumber, Speed, Default_Device_IO_Types), the places of pins and
// nodes ([Location Assignments]), I/O standards, slew rates, pull-ups and
// the outputs that must or must not take the 5-PT fast path ([Fast
// Bypass] FORCED = ..., NONE = ...) and the oscillator ([OSCTIMER
// Assignments]: OSCTIMER = DYNOSCDIS, TIMERRES, OSCOUT, TIMEROUT,
// TIMER_DIV, with '-' for an unused signal) and the timing targets
// ([Timing Constraints] tPD_0 = 7.5, a, y; fMAX_1 = 100, clk, clk; ...).
// Constraints of signals the design does not have are ignored.
void apply_lci(Design& design, const std::string& text);

// The I/O cell, clock or input pin a package pin is: -1 when the package
// has no such pin. `name` is the pin name ("12", "B4") or its number in
// JEDEC order.
int find_pin(const Part& part, const std::string& name);
}  // namespace lc4k
}  // namespace machxl
