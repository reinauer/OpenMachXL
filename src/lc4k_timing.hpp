#pragma once
// Timing of an ispMACH 4000 (LC4000) fit: the delays of the device
// elements per speed grade, the fitted design as the elements it uses,
// the path delays of the fit report (lc4k_timing.cpp), and a Verilog
// netlist of the fitted device with an SDF file of its delays for timing
// simulation (lc4k_netlist.cpp).
//
// The outputs of the oscillator of the ZE parts start paths like input
// pins, after tOSCOD (OSCOUT) or tTMRCO (TIMEROUT) and tFBK. The paths
// into its inputs, from the pins and registers whose logic drives
// DYNOSCDIS and TIMERRES, end at the outputs they start or reset, after
// tOSCEN and tOSCOD (OSCOUT) or tTMRRSTO (TIMEROUT); the report lists
// them on their own, and they count toward no worst path.
//
// The model follows the internal timing of the device: a signal enters at
// an input buffer (tIN, or tGCLK_IN for a block clock, tGOE for a global
// output enable), crosses the switch matrix to every GLB that reads it
// (tROUTE, and tBLA for each further GLB it loads), passes a product term
// into the sum of its macrocell (tMCELL, tEXP for each SuperWIDE step) or
// into a control (tPTCLK, tBCLK, tPTSR, tBSR, tPTOE, tGPTOE), the
// macrocell (tPDi combinatorial, tCOi from the clock, tGOi and tPDLi for a
// latch, tSRi from a set or reset) and the output routing (tORP, unless
// the macrocell drives the I/O cell of its own number) to the output
// buffer (tBUF; tEN and tDIS for its enable). A combinatorial output on
// the 5-PT fast path goes from its product terms to the output buffer
// in tPDb. I/O standards add tIOI to an
// input and tIOO to an output, a slow slew rate tSLW. Register outputs and
// combinatorial nodes feed the switch matrix again (tFBK). The setup and
// hold times of a register (tS, tH; tS_PT with a product term clock; tST,
// tHT of a T register; tSL, tHL of a latch; tCES, tCEH of its clock
// enable) and the recovery time after a set or reset (tSRR) count at the
// macrocell. An input register takes its data from its pad after tIN and
// tINREG (and tINDIO for zero hold time); its setup and hold times are
// tSIR and tHIR (tSIR_PT, tHIR_PT with a product term clock).
#include "lc4k_design.hpp"
#include <optional>
#include <string>
#include <vector>

namespace machxl {
namespace lc4k {
// Delay parameters, in units of 10 ps.
enum TimingParameter
{
    T_IN,
    T_GCLK_IN,
    T_GOE,
    T_BUF,
    T_EN,
    T_DIS,
    T_ROUTE,
    T_PDB,
    T_PDI,
    T_MCELL,
    T_FBK,
    T_S,
    T_S_PT,
    T_ST,
    T_ST_PT,
    T_H,
    T_HT,
    T_SL,
    T_SL_PT,
    T_HL,
    T_COI,
    T_CES,
    T_CEH,
    T_GOI,
    T_PDLI,
    T_SRI,
    T_SRR,
    T_BCLK,
    T_PTCLK,
    T_BSR,
    T_PTSR,
    T_PTOE,
    T_GPTOE,
    T_ORP,
    T_EXP,
    T_BLA,
    T_SLW,
    T_INREG,  // the pad to the input register
    T_INDIO,  // added to tINREG for zero hold time
    T_SIR,    // setup and hold of an input register: block clock, term clock
    T_SIR_PT,
    T_HIR,
    T_HIR_PT,
    T_COUNT
};

struct SpeedGrade
{
    const char* name;  // as in the part number: "75" for -7.5 ns
    const char* ns;    // the grade in ns: "7.5"
    int t[T_COUNT];
};

// The speed grade of a part: `grade` (an option such as "-7", "7", "75",
// "7.5" or "-10"), else the grade of the part number (LC4064ZE-7TN100C),
// else `fallback` (the grade of the constraints), else the fastest grade.
// Throws LogicError for a grade the device has not.
const SpeedGrade& speed_grade(const Part& part, const std::string& grade, const std::string& fallback = {});
// The grades of a device, fastest first: "-25 -27 ... -10".
std::string speed_grades(const Part& part);

// The input (tIOI) and output (tIOO) adders of an I/O standard. Unknown
// standards and the default have none (LVCMOS 1.8 V).
int input_adder(const Part& part, const std::string& io_type);
int output_adder(const Part& part, const std::string& io_type);

// The fitted design as the timing sees it: the macrocells the fit uses,
// their product terms over the nets of the design, their controls and
// outputs, the pins, and where each GLB takes each net it reads.
struct TimedTerm
{
    Product product;  // literals over Netlist::nets
    bool negated = false;
};

enum class ClockSource
{
    None,
    Block,  // a block clock: the clock pin of `clock_signal`, inverted or not
    Term,   // term 1 of the cluster
    Shared  // the shared clock term of the GLB
};
enum class EnableSource
{
    Always,
    Term,
    Shared
};
enum class InitSource
{
    None,
    Term,   // term 3
    Shared  // the shared initialization term of the GLB
};
enum class OutputEnableSource
{
    Always,
    Off,
    Term,   // term 4
    Global  // one of the four global output enables
};

struct TimedCell
{
    int signal = -1;
    std::string name;
    int cell        = -1;  // 16 * GLB + macrocell
    Storage storage = Storage::Combinatorial;
    // The data: OR of `sum` XOR `pt0` (when present) XOR `invert`.
    std::vector<Product> sum;
    std::vector<int> steps;  // per sum term: the SuperWIDE steps it takes
    std::optional<Product> pt0;
    bool invert       = false;
    int input         = -1;  // an input register: the input pin it samples
    ClockSource clock = ClockSource::None;
    int clock_signal  = -1;  // the input at the clock pin of a block clock
    bool clock_low    = false;
    std::optional<TimedTerm> clock_term;  // of a term clock or the shared one
    EnableSource enable = EnableSource::Always;
    std::optional<TimedTerm> enable_term;
    InitSource init = InitSource::None;
    bool init_set   = false;                         // the initialization sets the register
    std::optional<TimedTerm> init_term, async_term;  // async_term drives the opposite state
    bool power_up = false;                           // the state at power-up
    // Output.
    int pin         = -1;  // the package pin it drives, -1 none
    int io          = -1;  // its I/O cell
    bool orp_bypass = false;
    // The pin takes the sum of the cluster (and the XOR term, when there is
    // no sum) directly: tPDb instead of the macrocell and the routing.
    bool fast_path                   = false;
    OutputEnableSource output_enable = OutputEnableSource::Always;
    int goe                          = -1;  // the global output enable
    std::optional<TimedTerm> enable_out;    // the term of the enable (term 4 or the global one)
    bool slow       = false;
    bool open_drain = false;
    std::string io_type;
    // The macrocell of an output of the oscillator that drives no input
    // of it: it holds no logic.
    bool empty = false;
};

// A global output enable: from a GOE pin or the shared output enable term
// of a GLB, through the OE bus.
struct TimedGlobalEnable
{
    int line   = -1;
    int signal = -1;  // the input at the GOE pin, -1: the OE bus
    bool low   = false;
    int host   = -1;  // the GLB whose shared term drives the bus line
    std::optional<TimedTerm> term;
};

struct TimedSignal
{
    std::string name;
    int pin  = -1;        // package pin, -1 none
    int cell = -1;        // index into Netlist::cells, -1: an input
    std::string io_type;  // its I/O standard
    int pull = -1;        // enum Lc4kPull of its pin
    // 0 OSCOUT, 1 TIMEROUT: an output of the oscillator (ZE), a start of
    // paths like an input pin; -1 none.
    int oscillator = -1;
};

// The oscillator and timer of the ZE parts, when the design uses them.
struct TimedOscillator
{
    bool used    = false;
    long divider = 128;
    int disable = -1, reset = -1;  // the cells that drive DYNOSCDIS and TIMERRES, -1 none
};

// Where a GLB takes a net: the GLB input source (LC4K_SRC_*).
struct TimedRoute
{
    int glb    = -1;
    int net    = -1;
    int source = LC4K_SRC_NONE;
    int gi     = -1;  // the GLB input
};

struct Netlist
{
    Part part;
    std::string design;
    std::vector<TimedSignal> signals;
    std::vector<Net> nets;
    std::vector<TimedCell> cells;
    std::vector<TimedRoute> routes;
    std::vector<TimedGlobalEnable> enables;
    TimedOscillator oscillator;
    bool zero_hold = false;  // the input registers have zero hold time (tINDIO)
    std::vector<TimingTarget> targets;
};

// The delay from the oscillator to its output k (0 OSCOUT: tOSCOD, 1
// TIMEROUT: tTMRCO of the divider) at the speed grade, in units of 10 ps.
int oscillator_delay(int k, long divider, const SpeedGrade& speed);
// The delay from input k of the oscillator to the output it acts on, in
// units of 10 ps: 0 DYNOSCDIS to OSCOUT, tOSCEN and tOSCOD; 1 TIMERRES to
// TIMEROUT, tTMRRSTO.
int oscillator_control_delay(int k, const SpeedGrade& speed);

// The path delay section of the fit report; with `all` every path, not
// only the worst one of each output and register.
std::string timing_report(const Netlist& netlist, const SpeedGrade& speed, bool all = false);

// The longest path in units of 10 ps: input to output, clock to output,
// input to register or register to register; -1 for none.
int worst_delay(const Netlist& netlist, const SpeedGrade& speed);

// The longest path (as worst_delay) and the sum of the longest path of
// every output, every register's setup time and every clock's register to
// register path, in units of 10 ps: of two fits, the one with the shorter
// longest path is faster, with equal ones the one with the smaller sum.
//
// With timing targets (Netlist::targets) the faster fit is the one that
// misses its targets by less: the most it misses one by first, then the
// sum of the misses.
struct TimingSummary
{
    int worst       = -1;
    long long total = 0;
    int miss         = 0;             // the most a target is missed by
    long long misses = 0;             // the sum of what the targets are missed by
    int free_worst   = -1;            // the longest path no target constrains
    std::vector<std::string> missed;  // the targets missed, as text
};
// Of two fits, whether the one timed `a` is faster than the one timed `b`.
bool faster(const TimingSummary& a, const TimingSummary& b);
TimingSummary timing_summary(const Netlist& netlist, const SpeedGrade& speed);

// How critical the nets of a fit are, for a fit for speed: per net
// (Netlist::nets) the slack of the longest data path through it against
// the longest path of the fit, in units of 10 ps (0: on the longest path),
// or against the timing target of its end point, which may be negative,
// and the latest time it arrives at the GLB inputs, counted from the input
// pins or from the clock pins of the registers it comes from. A net on no
// path has the slack `no_path` and the arrival -1. The paths are those of
// timing_summary through the data of the macrocells: product terms that
// serve controls are not followed.
struct Criticality
{
    static constexpr int no_path = 1 << 28;
    std::vector<int> slack;
    std::vector<int> arrival;
};
Criticality criticality(const Netlist& netlist, const SpeedGrade& speed);

// The Verilog netlist (NAME.vo) of a fit with the cells of lc4k_cells.v,
// and with `sdf` its SDF file (NAME.sdo), which gives every instance its
// delays at the speed grade. `module` names the module and the files.
struct SimulationFiles
{
    std::string verilog, sdf;
};
SimulationFiles simulation_files(const Netlist& netlist, const SpeedGrade& speed, const std::string& module, bool sdf,
                                 const std::string& version);
}  // namespace lc4k
}  // namespace machxl
