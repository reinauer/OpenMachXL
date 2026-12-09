#pragma once
#include "device_mach5.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace machxl {
// The fitter report of a MACH 5 fit, NAME.RPT: after a summary of the run,
// the resources of the device and of every block, the pinout, the lists of
// the input, output, bidirectional and buried signals, the fan-out of every
// signal and the array inputs of every block. Apart from the date line the
// text follows from the finished fit alone, so the same fit gives the same
// report.
//
// How the report counts:
// - The lists and the fan-out follow the order in which the design
//   declares its pins and nodes.
// - A bidirectional pin has an output enable term, and logic reads the
//   signal back from the pin.
// - The clusters of a signal in the lists are what its product terms
//   amount to at four terms a cluster, one at least. The summaries count
//   the clusters in use; a macrocell whose logic needs no cluster, or
//   whose logic has an XOR term, counts with its own.
// - The fan-in of a segment counts, for every signal that an array of the
//   segment reads and that a block-interconnect line of the segment
//   carries, the lines with it that array inputs read, one at least.
// - The marks for preset, reset and output enable in the lists stay empty.

// A signal of the design with its place and its logic.
struct Mach5ReportSignal
{
    enum class Kind : std::uint8_t
    {
        Input,  // no logic
        Combinatorial,
        Register,
        Toggle,  // a register fed by the XOR of its sum with its own output
        Latch
    };
    std::string name;
    Kind kind          = Kind::Input;
    unsigned pin       = 0;       // package pin, 0 for a buried signal
    int clock_pin      = -1;      // which clock pin that is
    int pad            = -1;      // 16 * block + pad of an I/O pin
    int cell           = -1;      // 16 * block + macrocell of the logic
    bool node          = false;   // the design declares it as a buried node
    bool assigned      = false;   // the design states the pin
    bool output_enable = false;   // a product term enables the pin
    bool pad_read      = false;   // logic reads the signal back from the pin
    bool slow          = false;   // slew rate of the pin
    unsigned terms     = 0;       // product terms of the sum and of the XOR term
    unsigned xor_terms = 0;       // those of the XOR term
    std::vector<int> reads;       // the signals that its functions read, each once
    std::vector<int> data_reads;  // those that its sum and its XOR term read
    // The control terms and the clock line that serve the macrocell, -1
    // for none.
    int clock_line  = -1;  // 0-3: a clock line that a clock pin drives
    int clock_term  = -1;  // 0 or 3: CK0 or CK3 as the clock
    int enable_term = -1;  // 0-3: CK0 to CK3 as the clock enable
    int latch_term  = -1;  // 0: RI2 as the latch enable
    int set_reset   = -1;  // 0-2: RI0 to RI2 for reset and preset
    int output_term = -1;  // 0-1: OE0 or OE1
};

struct Mach5ReportData
{
    std::string name;       // of the design
    std::string timestamp;  // when the fit ran; empty for no date line
    const Mach5Part* part           = nullptr;
    const Mach5DeviceLayout* layout = nullptr;
    std::string part_number;
    // What the run was given: a placement file, and the groups of records
    // that the fitter chose itself.
    bool placement_file  = false;
    bool chosen_places   = false;
    bool chosen_clusters = false;
    bool chosen_controls = false;
    bool chosen_clocks   = false;
    bool chosen_routes   = false;
    std::vector<Mach5ReportSignal> signals;  // in the order of the design
    std::vector<int> array_inputs;           // [32 * block + input]: the signal, -1 for none
    std::vector<int> clusters;               // [16 * block + cluster]: the signal that it serves, -1 for none
    // A block-interconnect line in use: its signal, and whether an array
    // input reads the line.
    struct Line
    {
        int signal      = -1;
        bool read       = false;
        unsigned number = 0;
        int source      = -1;  // 0 macrocell, 1 pad, 2 clock pin of the segment; -1: the line listens
        int long_line   = -1;  // the segment-interconnect line that it listens to
    };
    std::vector<std::vector<Line>> lines;  // by segment
    unsigned long_lines = 0;               // segment-interconnect lines in use
    // A segment-interconnect line in use, driven by a block-interconnect
    // line of a segment.
    struct LongLine
    {
        unsigned number  = 0;
        int signal       = -1;
        unsigned segment = 0, line = 0;
    };
    std::vector<LongLine> long_line_list;
    std::vector<int> input_lines;   // [32 * block + input]: the line that the input reads, -1 for its local source
    std::vector<int> pin_clocks;    // [3 * block + selector]: the clock pin signal of a pin-clock selector, -1
    std::vector<Mach5Power> power;  // by block
};

std::string render_mach5_report(const Mach5ReportData& data);

// The placement report of a fit: where every signal sits, the clusters,
// control terms and clock lines of each block, the source and the line of
// each array input, and the lines of the block interconnect and of the
// segment interconnect in use.
std::string render_mach5_place_report(const Mach5ReportData& data);

// The timing report of a fit. It counts interconnect levels, not time: a
// block reads a source through 1 level when the source is a macrocell or a
// pin of the block itself, through 2 when a block-interconnect line of the
// segment carries it, and through 3 when a segment-interconnect line does.
// A path has the levels of all its routes: from an input pin to a register
// (TSU), from a register to an output pin (TCO), from an input pin to an
// output pin (TPD) and from a register to a register (TCR).
std::string render_mach5_timing_report(const Mach5ReportData& data);

// The levels that block `block` reads signal `signal` through, 0 when no
// array input of the block has the signal.
unsigned mach5_route_levels(const Mach5ReportData& data, int signal, unsigned block);

// The report of a fit that was refused: the part and the refusal. With
// `known`, which is the design as far as the fit got, the report has the
// design summary too. With `placed` every signal of `known` has its place:
// the report then has the pinout and the signal lists as placed, and for
// every block of `blocks`, or else for every block that the refusal names,
// its functions and the signals that it has to read. The routes of `known`
// are not used.
std::string render_mach5_failure_report(const std::string& name, const std::string& timestamp,
                                        const std::string& part_number, const std::string& refusal,
                                        const Mach5ReportData* known = nullptr, bool placed = false,
                                        const std::vector<unsigned>& blocks = {});
}  // namespace machxl
