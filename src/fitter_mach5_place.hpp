#pragma once

#include "device_mach5.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace machxl {

// Placement of a MACH 5 design: a pin for every pin signal and a macrocell
// for every signal with logic, chosen from the logic and the device alone,
// with the pins and nodes that the design fixes kept.
//
// The placer partitions the functions into blocks so that every block reads
// at most 32 signals and can hold its functions, keeps the number of
// signals that cross between segments within the lines of the die, and
// then gives every input signal a pad near its readers. Whether a block can
// hold a set of functions in given macrocells is asked of a test that the
// caller supplies: the clusters, control terms and clock lines of a block
// are not the placer's business.

// A signal of the design as the placer needs it. Signals are named by their
// index in the list that the placer is given.
struct Mach5PlaceSignal
{
    std::string name;
    bool pin   = false;  // a pin signal; else a buried node
    bool logic = false;  // a function: it needs a macrocell
    // Of a function: the product terms of its sum, and the signals that its
    // product terms read without its clock: the sum, the XOR term, the
    // output enable, set or reset and the clock enable.
    unsigned terms = 0;
    std::vector<unsigned> reads;
    // The signals of its clock term, or of the enable of a latch.
    std::vector<unsigned> clock_reads;
    // A register whose clock is one literal of one signal and not a
    // complemented term. If that signal gets a clock pin, the clock needs
    // no array input.
    bool clock_literal = false;
    // Places that the design fixes: the package pin of a pin signal, 0 for
    // none; the macrocell 16 * block + macrocell of a buried function, -1
    // for none.
    unsigned fixed_pin = 0;
    int fixed_cell     = -1;
};

// What a block ran out of.
enum class Mach5BlockLimit : std::uint8_t
{
    None,
    Inputs,        // more than 32 signals to read, or more than the block may grow to
    Cells,         // more functions than macrocells
    Pins,          // more outputs than pads with a pin
    Clusters,      // product terms that the clusters in reach cannot hold
    ControlTerms,  // output enables, sets, resets or latch enables
    ClockLines
};

// The functions of one block in their macrocells: the signal in each
// macrocell, -1 for none.
struct Mach5BlockContent
{
    unsigned block = 0;
    std::array<int, Mach5DeviceLayout::cells_per_block> cells;
};

// The test of one block: Mach5BlockLimit::None when the block can hold the
// functions in these macrocells, else what it runs out of. `clock_signals`
// is the signal on each clock pin, -1 for none. The test must give the same
// answer for the same question and must not depend on earlier questions;
// the placer keeps the answers.
using Mach5BlockTest =
    std::function<Mach5BlockLimit(const Mach5BlockContent& content, const std::array<int, 4>& clock_signals)>;

struct Mach5Placement
{
    std::vector<unsigned> pins;                        // by signal: its package pin, 0 for a node
    std::vector<int> cells;                            // by signal: 16 * block + macrocell of its logic, -1 for none
    std::array<int, 4> clock_signals{-1, -1, -1, -1};  // the signal on each clock pin
    // How it was found and what it costs.
    unsigned target  = 0;  // the signals a block was grown to
    unsigned variant = 0;  // the order of growth, 0-3
    unsigned blocks  = 0;  // blocks with logic
    // Signals read outside the segment of their source. An input without a
    // fixed pin counts when more than one segment reads it: its pad is
    // chosen last, in the segment that reads it most.
    unsigned crossing      = 0;
    unsigned segment_reads = 0;  // the most signals read in one segment
    unsigned moves         = 0;  // functions that changed segment to lower `crossing`
};

struct Mach5PlaceLimits
{
    // Block tests that one repair of a partition may spend on exchanges.
    unsigned repair_tests = 3000;
    // Functions that one exchange may displace in a chain.
    unsigned chain = 3;
    // Passes over the functions that lower the signals between segments.
    unsigned sweeps = 6;
    // Functions that relieve() may move in one placement.
    unsigned reliefs = 7;
};

// The placements of a design, best first.
//
// Functions are partitioned block after block. A block takes, one at a
// time, the function that makes its set of read signals grow least; ties go
// to the function that shares most with the block, then to the name. The
// first function of a block is the one closest to what its segment already
// reads, or the widest. Four orders of growth are tried for each of four
// sizes that a block is grown to (30, 32, 26 and 22 signals): least growth,
// wide functions earlier, every function into the block of least growth
// (widest function first), and connections to the functions of the block
// first. Functions that find no block are then inserted at up to 32
// signals or exchanged for a function that fits elsewhere, in chains of
// bounded length and with a bounded number of block tests. A pass over all
// functions then moves single functions to another segment where that
// lowers the number of signals between segments. A placement whose signals
// between segments exceed the segment-interconnect lines of the die, or
// whose segment reads more signals than it has lines, is dropped.
//
// Every choice is ordered by cost, block number, macrocell number and
// signal name, so the result does not depend on the platform.
class Mach5Placer
{
   public:
    // Throws LogicError for places that the design fixes and the device
    // does not have or that two signals claim.
    Mach5Placer(const Mach5DeviceLayout& layout, std::vector<Mach5PlaceSignal> signals, Mach5BlockTest test,
                const Mach5PlaceLimits& limits = {});
    ~Mach5Placer();
    Mach5Placer(const Mach5Placer&)            = delete;
    Mach5Placer& operator=(const Mach5Placer&) = delete;

    // The next placement worth routing; nothing when none is left, and
    // failure() then tells why. For each size the placements of the four
    // orders come with the fewest signals between segments first.
    std::optional<Mach5Placement> next();

    // The router could not serve these blocks, the worst first. From the
    // first of them that allows it, the function with the most signals
    // that no other function of the block reads moves to the block that
    // grows least; neither block grows again. Gives the changed placement,
    // or nothing when no function can move or the placement has had its
    // moves; next() then gives the placement after it.
    std::optional<Mach5Placement> relieve(const std::vector<unsigned>& blocks);

    // Why next() gave nothing: the functions that found no block and what
    // the blocks ran out of, or the lines between or inside the segments,
    // or the pins.
    const std::string& failure() const;

    // Questions put to the block test so far.
    unsigned long block_tests() const;

   private:
    class State;
    std::unique_ptr<State> state_;
};

// The first placement, or LogicError with the failure.
Mach5Placement place_mach5(const Mach5DeviceLayout& layout, std::vector<Mach5PlaceSignal> signals, Mach5BlockTest test,
                           const Mach5PlaceLimits& limits = {});

}  // namespace machxl
