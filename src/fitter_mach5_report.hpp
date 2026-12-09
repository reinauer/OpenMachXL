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
//   the clusters in use; a macrocell whose logic needs no cluster counts
//   with its own.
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
    unsigned pin       = 0;      // package pin, 0 for a buried signal
    int clock_pin      = -1;     // which clock pin that is
    int pad            = -1;     // 16 * block + pad of an I/O pin
    int cell           = -1;     // 16 * block + macrocell of the logic
    bool assigned      = false;  // the design states the pin
    bool output_enable = false;  // a product term enables the pin
    bool pad_read      = false;  // logic reads the signal back from the pin
    bool slow          = false;  // slew rate of the pin
    unsigned terms     = 0;      // product terms of the sum and of the XOR term
    std::vector<int> reads;      // the signals that its functions read, each once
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
        int signal = -1;
        bool read  = false;
    };
    std::vector<std::vector<Line>> lines;  // by segment
    unsigned long_lines = 0;               // segment-interconnect lines in use
    std::vector<Mach5Power> power;         // by block
};

std::string render_mach5_report(const Mach5ReportData& data);

// The report of a fit that was refused: the part and the refusal.
std::string render_mach5_failure_report(const std::string& name, const std::string& timestamp,
                                        const std::string& part_number, const std::string& refusal);
}  // namespace machxl
