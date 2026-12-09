// The MACH 5 placer on made-up designs: small ones with a known answer,
// designs that no placement can hold, whose refusal must name what ran out,
// fixed pins and nodes, the same result from a second run, a larger design
// within a time bound, and the moves of a fit whose router refuses
// placements.
//
// The placer asks a test whether a block can hold functions in given
// macrocells. Here a stand-in answers: a block holds a bounded number of
// clock classes and of control terms, which each function names, and on
// request refuses a light output below a heavy one.
#include "device_mach5.hpp"
#include "fitter_mach5_place.hpp"
#include "logic.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace machxl;

namespace {
constexpr unsigned cells = Mach5DeviceLayout::cells_per_block;

void require(bool condition, const std::string& what)
{
    if (condition)
        return;
    std::cerr << "mach5_place_test: " << what << "\n";
    std::exit(1);
}

// A design and what the stand-in knows of its functions.
struct Sample
{
    std::vector<Mach5PlaceSignal> signals;
    std::vector<int> clock;    // by signal: the clock class of a register, -1 for none
    std::vector<int> control;  // by signal: its control term, -1 for none

    unsigned add(const std::string& name, bool pin)
    {
        Mach5PlaceSignal signal;
        signal.name = name;
        signal.pin  = pin;
        signals.push_back(signal);
        clock.push_back(-1);
        control.push_back(-1);
        return unsigned(signals.size() - 1);
    }
    unsigned function(const std::string& name, bool pin, unsigned terms, std::vector<unsigned> reads)
    {
        const unsigned s = add(name, pin);
        signals[s].logic = true;
        signals[s].terms = terms;
        signals[s].reads = std::move(reads);
        return s;
    }
    void clocked(unsigned s, unsigned by)
    {
        signals[s].clock_reads   = {by};
        signals[s].clock_literal = true;
        clock[s]                 = int(by);
    }
};

struct Rules
{
    unsigned clocks   = 4;  // clock classes of a block
    unsigned controls = 3;  // control terms of a block
    bool heavy_first  = false;

    Mach5BlockLimit ask(const Sample& design, const Mach5BlockContent& content) const
    {
        std::set<int> clocks_used, controls_used;
        int heaviest = -1;
        for (unsigned cell = 0; cell < cells; ++cell) {
            const int s = content.cells[cell];
            if (s < 0)
                continue;
            const auto& signal = design.signals[std::size_t(s)];
            require(signal.logic, "the block test is asked about functions only");
            if (design.clock[std::size_t(s)] >= 0)
                clocks_used.insert(design.clock[std::size_t(s)]);
            if (design.control[std::size_t(s)] >= 0)
                controls_used.insert(design.control[std::size_t(s)]);
            if (heavy_first && signal.pin) {
                if (heaviest >= 0 && int(signal.terms) > heaviest)
                    return Mach5BlockLimit::Clusters;
                heaviest = int(signal.terms);
            }
        }
        if (clocks_used.size() > clocks)
            return Mach5BlockLimit::ClockLines;
        if (controls_used.size() > controls)
            return Mach5BlockLimit::ControlTerms;
        return Mach5BlockLimit::None;
    }
    Mach5BlockTest test(const Sample& design) const
    {
        return [this, &design](const Mach5BlockContent& content, const std::array<int, 4>&) {
            return ask(design, content);
        };
    }
};

// Everything a placement must keep, from the device, the design and the
// result alone: a place of its own for every signal, outputs on the pad of
// their macrocell, fixed places, at most 32 signals read in a block, and
// blocks that the stand-in accepts.
void verify(const Mach5DeviceLayout& d, const Sample& design, const Rules& rules, const Mach5Placement& placement)
{
    const auto& signals = design.signals;
    require(placement.pins.size() == signals.size() && placement.cells.size() == signals.size(),
            "a placement has a place for every signal");
    std::set<unsigned> pins;
    std::set<int> used;
    std::vector<Mach5BlockContent> blocks(d.blocks());
    for (unsigned block = 0; block < d.blocks(); ++block) {
        blocks[block].block = block;
        blocks[block].cells.fill(-1);
    }
    std::vector<int> clock_of(signals.size(), -1);
    for (unsigned k = 0; k < 4; ++k)
        if (placement.clock_signals[k] >= 0)
            clock_of[std::size_t(placement.clock_signals[k])] = int(k);
    for (unsigned s = 0; s < signals.size(); ++s) {
        const auto& signal = signals[s];
        const int cell     = placement.cells[s];
        const unsigned pin = placement.pins[s];
        if (signal.logic) {
            require(cell >= 0 && unsigned(cell) < d.macrocells, signal.name + " has a macrocell");
            require(used.insert(cell).second, signal.name + " has a macrocell of its own");
            blocks[unsigned(cell) / cells].cells[unsigned(cell) % cells] = int(s);
        } else {
            require(cell < 0, signal.name + " has no logic and no macrocell");
        }
        if (!signal.pin) {
            require(pin == 0, signal.name + " is a node and has no pin");
            require(signal.fixed_cell < 0 || signal.fixed_cell == cell, signal.name + " is in its fixed macrocell");
            continue;
        }
        require(pin != 0 && pins.insert(pin).second, signal.name + " has a pin of its own");
        require(!signal.fixed_pin || signal.fixed_pin == pin, signal.name + " is on its fixed pin");
        if (signal.logic)
            require(d.pad_pin(unsigned(cell) / cells, unsigned(cell) % cells) == pin,
                    signal.name + " is on the pad of its macrocell");
        else if (clock_of[s] >= 0)
            require(d.clock_pins[std::size_t(clock_of[s])] == pin, signal.name + " is on its clock pin");
        else
            require(d.pin(pin).kind == Mach5PinKind::Io, signal.name + " is on an I/O pin");
    }
    unsigned with_logic = 0;
    for (const auto& block : blocks) {
        std::set<unsigned> read;
        bool any = false;
        for (const int s : block.cells) {
            if (s < 0)
                continue;
            any                = true;
            const auto& signal = signals[std::size_t(s)];
            read.insert(signal.reads.begin(), signal.reads.end());
            const bool on_pin =
                signal.clock_literal && signal.clock_reads.size() == 1 && clock_of[signal.clock_reads.front()] >= 0;
            if (!on_pin)
                read.insert(signal.clock_reads.begin(), signal.clock_reads.end());
        }
        with_logic += any;
        require(read.size() <= Mach5DeviceLayout::inputs_per_block, "a block reads at most 32 signals");
        require(!any || rules.ask(design, block) == Mach5BlockLimit::None, "every block passes the block test");
    }
    require(placement.blocks == with_logic, "the placement counts its blocks");
}

std::string refusal(const Mach5DeviceLayout& d, const Sample& design, const Rules& rules)
{
    try {
        place_mach5(d, design.signals, rules.test(design));
    } catch (const LogicError& error) {
        return error.what();
    }
    return "";
}

void refuses(const Mach5DeviceLayout& d, const Sample& design, const Rules& rules, const std::string& part,
             const std::string& what)
{
    const auto message = refusal(d, design, rules);
    if (message.find(part) == std::string::npos)
        require(false, what + ": expected a refusal with \"" + part + "\", got \"" + message + "\"");
}

unsigned block_of(const Mach5Placement& placement, unsigned s)
{
    return unsigned(placement.cells[s]) / cells;
}

// The block of a segment with the most pins, the lowest of them: the first
// that the placer fills.
unsigned first_block(const Mach5DeviceLayout& d, unsigned segment)
{
    unsigned best = segment * 4, most = 0;
    for (unsigned block = segment * 4; block < segment * 4 + 4; ++block) {
        unsigned bonded = 0;
        for (unsigned cell = 0; cell < cells; ++cell)
            bonded += d.pad_pin(block, cell) != 0;
        if (bonded > most) {
            most = bonded;
            best = block;
        }
    }
    return best;
}

// Groups of four buried functions; a group reads ten inputs of its own.
Sample groups(unsigned count)
{
    Sample design;
    for (unsigned g = 0; g < count; ++g) {
        std::vector<unsigned> inputs;
        for (unsigned n = 0; n < 10; ++n)
            inputs.push_back(design.add("in" + std::to_string(g) + "_" + std::to_string(n), true));
        for (unsigned n = 0; n < 4; ++n)
            design.function("f" + std::to_string(g) + "_" + std::to_string(n), false, 3, inputs);
    }
    return design;
}

struct Sequence
{
    std::uint32_t state;
    unsigned next(unsigned bound)
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return unsigned(state % bound);
    }
};

// Functions in groups of twelve. A function reads two or three signals in
// each of one to four terms: functions of its group, six inputs of its
// group and four functions of the group before. Four of ten are registers
// on one clock, one of four is an output.
Sample chained(unsigned functions, unsigned inputs, std::uint32_t seed)
{
    Sample design;
    Sequence random{seed};
    const unsigned clock = design.add("clk", true);
    std::vector<unsigned> in, f;
    for (unsigned n = 0; n < inputs; ++n)
        in.push_back(design.add("i" + std::to_string(n), true));
    for (unsigned n = 0; n < functions; ++n)
        f.push_back(design.function("f" + std::to_string(n), random.next(4) == 0, 0, {}));
    for (unsigned n = 0; n < functions; ++n) {
        const unsigned group = n / 12;
        std::vector<unsigned> pool;
        for (unsigned m = group * 12; m < std::min(functions, group * 12 + 12); ++m)
            if (m != n)
                pool.push_back(f[m]);
        for (unsigned m = 0; m < 6; ++m)
            pool.push_back(in[(5 * group + m) % inputs]);
        for (unsigned m = 0; m < 4 && group > 0; ++m)
            pool.push_back(f[(group - 1) * 12 + m]);
        std::set<unsigned> reads;
        auto& signal = design.signals[f[n]];
        signal.terms = 1 + random.next(4);
        for (unsigned term = 0; term < signal.terms; ++term)
            for (unsigned literal = 0, wanted = 2 + random.next(2); literal < wanted; ++literal)
                reads.insert(pool[random.next(unsigned(pool.size()))]);
        signal.reads.assign(reads.begin(), reads.end());
        if (random.next(10) < 4)
            design.clocked(f[n], clock);
    }
    return design;
}

std::vector<Mach5Placement> all(const Mach5DeviceLayout& d, const Sample& design, const Rules& rules)
{
    std::vector<Mach5Placement> placements;
    Mach5Placer placer(d, design.signals, rules.test(design));
    while (auto placement = placer.next())
        placements.push_back(*placement);
    require(!placer.failure().empty(), "a placer without a placement left says why");
    return placements;
}

bool same(const Mach5Placement& a, const Mach5Placement& b)
{
    return a.pins == b.pins && a.cells == b.cells && a.clock_signals == b.clock_signals && a.target == b.target &&
           a.variant == b.variant && a.crossing == b.crossing && a.blocks == b.blocks;
}

// How a fit uses the placer. Every placement that the placer offers is
// routed. One that the router refuses is relieved in the blocks that the
// router names and routed again; when the router names none, or nothing can
// leave the blocks, the next placement follows. The routings of one design
// are bounded. `route` stands in for the router: it says whether it routes
// a placement, and names the blocks that it is short in when it does not.
struct Attempt
{
    bool fitted         = false;
    unsigned placements = 0, routings = 0, moves = 0;
    unsigned most = 0;  // the most moves of one placement
    Mach5Placement placement;
};

template <typename Route, typename Check>
Attempt fit(Mach5Placer& placer, unsigned routing_limit, const Route& route, const Check& check)
{
    Attempt attempt;
    for (auto placement = placer.next(); placement && !attempt.fitted && attempt.routings < routing_limit;) {
        ++attempt.placements;
        unsigned moves = 0;
        while (placement && !attempt.fitted && attempt.routings < routing_limit) {
            check(*placement);
            ++attempt.routings;
            std::vector<unsigned> short_blocks;
            if (route(*placement, short_blocks)) {
                attempt.fitted    = true;
                attempt.placement = *placement;
                break;
            }
            placement = short_blocks.empty() ? std::nullopt : placer.relieve(short_blocks);
            ++moves;
            ++attempt.moves;
        }
        attempt.most = std::max(attempt.most, moves);
        if (!attempt.fitted)
            placement = placer.next();
    }
    return attempt;
}

// The places of a placement in one number.
std::uint32_t digest(const Mach5Placement& placement)
{
    std::uint32_t hash = 2166136261u;
    const auto mix     = [&](std::uint32_t value) {
        for (unsigned byte = 0; byte < 4; ++byte)
            hash = (hash ^ ((value >> (8 * byte)) & 0xff)) * 16777619u;
    };
    for (const unsigned pin : placement.pins)
        mix(pin);
    for (const int cell : placement.cells)
        mix(std::uint32_t(cell));
    return hash;
}
}  // namespace

int main(int argc, char** argv)
{
    const auto& small  = mach5_device_layout("MACH128100");
    const auto& medium = mach5_device_layout("MACH256208");
    const auto& large  = mach5_device_layout("MACH512352");
    unsigned pads      = 0;
    for (unsigned block = 0; block < small.blocks(); ++block)
        for (unsigned cell = 0; cell < cells; ++cell)
            pads += small.pad_pin(block, cell) != 0;

    // A counter: four registers that read each other and an enable, on one
    // clock. The clock takes the first clock pin and needs no array input;
    // the registers share the block with the most pins of the first
    // segment, evenly over its pads; the enable takes the first pad of that
    // block whose macrocell is empty.
    {
        Sample design;
        Rules rules;
        const unsigned clock = design.add("clk", true), enable = design.add("en", true);
        std::vector<unsigned> q;
        for (unsigned n = 0; n < 4; ++n)
            q.push_back(design.function("q" + std::to_string(n), true, 2, {}));
        for (const unsigned s : q) {
            design.signals[s].reads = {enable, q[0], q[1], q[2], q[3]};
            design.clocked(s, clock);
        }
        const auto placement = place_mach5(small, design.signals, rules.test(design));
        verify(small, design, rules, placement);
        require(placement.clock_signals[0] == int(clock) && placement.pins[clock] == small.clock_pins[0],
                "the clock of the counter is on the first clock pin");
        require(placement.blocks == 1 && placement.crossing == 0 && placement.segment_reads == 5,
                "the counter is in one block that reads five signals");
        require(placement.target == 30 && placement.variant == 0, "the counter fits at the first attempt");
        const unsigned block = first_block(small, 0);
        std::vector<unsigned> bonded;
        for (unsigned cell = 0; cell < cells; ++cell)
            if (small.pad_pin(block, cell))
                bonded.push_back(cell);
        for (unsigned n = 0; n < 4; ++n)
            require(placement.cells[q[n]] == int(block * cells + bonded[n * bonded.size() / 4]),
                    "the registers of the counter are spread over the pads of the first block");
        std::size_t free = 0;
        while (std::count(placement.cells.begin(), placement.cells.end(), int(block * cells + bonded[free])))
            ++free;
        require(placement.pins[enable] == small.pad_pin(block, bonded[free]),
                "the enable of the counter is on the first free pad of the block that reads it");
    }

    // Eight groups of ten inputs: three groups make the 30 signals that a
    // block is grown to, so three blocks hold them, each group whole, and
    // no function reads a signal of another segment.
    const auto eight = groups(8);
    {
        Rules rules;
        const auto placement = place_mach5(medium, eight.signals, rules.test(eight));
        verify(medium, eight, rules, placement);
        require(placement.blocks == 3 && placement.crossing == 0, "eight groups of ten inputs take three blocks");
        std::vector<unsigned> held(medium.blocks(), 0);
        for (unsigned g = 0; g < 8; ++g) {
            const unsigned first = g * 14 + 10;
            for (unsigned n = 1; n < 4; ++n)
                require(block_of(placement, first) == block_of(placement, first + n), "a group stays whole");
            ++held[block_of(placement, first)];
        }
        std::sort(held.begin(), held.end());
        require(held[medium.blocks() - 1] == 3 && held[medium.blocks() - 2] == 3 && held[medium.blocks() - 3] == 2,
                "the blocks hold three, three and two groups");

        // Every placement that the placer offers is whole; those of one
        // size come with the fewest signals between segments first.
        const auto placements = all(medium, eight, rules);
        require(!placements.empty() && placements.size() <= 16, "at most four orders for each of four sizes");
        require(same(placements.front(), placement), "the first placement is the one that place_mach5 gives");
        for (std::size_t n = 0; n < placements.size(); ++n) {
            verify(medium, eight, rules, placements[n]);
            if (n && placements[n].target == placements[n - 1].target)
                require(placements[n - 1].crossing <= placements[n].crossing, "placements of one size are ordered");
        }
        // A second run gives the same placements.
        const auto again = all(medium, eight, rules);
        require(again.size() == placements.size(), "a second run gives as many placements");
        for (std::size_t n = 0; n < placements.size(); ++n)
            require(same(placements[n], again[n]), "a second run gives the same placements");

        // The router is short in the first block: a function leaves it for
        // the empty block of its segment, since a block that has functions
        // only takes it with two signals to spare. The moves are bounded.
        Mach5Placer placer(medium, eight.signals, rules.test(eight));
        const auto before = placer.next();
        require(bool(before), "eight groups are placed");
        const unsigned crowded = block_of(*before, 10);
        const auto relieved    = placer.relieve({crowded});
        require(bool(relieved), "a function can leave a block");
        verify(medium, eight, rules, *relieved);
        require(relieved->blocks == 4, "the function that leaves takes an empty block");
        unsigned moved = 0, left = 0;
        for (unsigned s = 0; s < eight.signals.size(); ++s)
            if (eight.signals[s].logic && block_of(*relieved, s) != block_of(*before, s)) {
                ++moved;
                left = s;
            }
        require(moved == 1 && block_of(*before, left) == crowded && block_of(*relieved, left) / 4 == crowded / 4,
                "one function moves, out of the named block and inside its segment");
        unsigned moves = 1;
        while (auto more = placer.relieve({crowded})) {
            verify(medium, eight, rules, *more);
            ++moves;
            require(moves <= 8, "the moves of one placement are bounded");
        }
        require(moves > 1, "a block can be relieved more than once");
        require(!placer.relieve({medium.blocks() + 3}), "a block that the device does not have relieves nothing");

        // A whole fit with a router that is short in every block of more
        // than ten functions. The first placement has two blocks of twelve:
        // the router names them, two functions leave each, and the fifth
        // routing is accepted. No second placement is asked for.
        const auto count = [&](const Mach5Placement& placement) {
            std::vector<unsigned> functions(medium.blocks(), 0);
            for (unsigned s = 0; s < eight.signals.size(); ++s)
                if (eight.signals[s].logic)
                    ++functions[block_of(placement, s)];
            return functions;
        };
        const auto whole  = [&](const Mach5Placement& placement) { verify(medium, eight, rules, placement); };
        const auto crowds = [&](unsigned limit) {
            return [&, limit](const Mach5Placement& placement, std::vector<unsigned>& short_blocks) {
                const auto functions = count(placement);
                for (unsigned b = 0; b < medium.blocks(); ++b)
                    if (functions[b] > limit)
                        short_blocks.push_back(b);
                return short_blocks.empty();
            };
        };
        {
            Mach5Placer fitter(medium, eight.signals, rules.test(eight));
            const auto attempt = fit(fitter, 64, crowds(10), whole);
            require(attempt.fitted && attempt.placements == 1 && attempt.routings == 5 && attempt.moves == 4,
                    "four moves content a router that is short in two blocks");
            const auto functions = count(attempt.placement);
            require(*std::max_element(functions.begin(), functions.end()) == 10,
                    "the placement that the router accepts has no block of more than ten functions");
            unsigned changed = 0;
            for (unsigned s = 0; s < eight.signals.size(); ++s)
                changed += eight.signals[s].logic && block_of(attempt.placement, s) != block_of(placements.front(), s);
            require(changed == 4, "the accepted placement is the first one with four functions moved");
            Mach5Placer second(medium, eight.signals, rules.test(eight));
            const auto again = fit(second, 64, crowds(10), whole);
            require(again.fitted == attempt.fitted && same(again.placement, attempt.placement),
                    "a second fit moves the same functions");
        }
        // A router that is short wherever a block has functions is never
        // content: every placement is relieved as often as the placer
        // allows, then the next one follows, until the routings of the
        // design are spent.
        {
            Mach5Placer fitter(medium, eight.signals, rules.test(eight));
            const auto attempt = fit(fitter, 64, crowds(0), whole);
            require(!attempt.fitted && attempt.routings == 64 && attempt.moves == 64,
                    "a router that is never content spends the routings of the design");
            require(attempt.most == 9 && attempt.placements == 8,
                    "a placement is given up after eight moves, and the next one follows");
        }
        // A router that names no block leaves nothing to relieve: the next
        // placement follows at once. Here it refuses the first two.
        {
            Mach5Placer fitter(medium, eight.signals, rules.test(eight));
            unsigned seen = 0;
            const auto attempt =
                fit(fitter, 64, [&](const Mach5Placement&, std::vector<unsigned>&) { return ++seen > 2; }, whole);
            require(attempt.fitted && attempt.placements == 3 && attempt.routings == 3 && attempt.most == 1,
                    "a refusal that names no block takes the next placement");
            require(placements.size() >= 3 && same(attempt.placement, placements[2]),
                    "the third placement is fitted as the placer offers it");
        }
    }

    // The macrocells of a block are tried in four arrangements. A test that
    // refuses a light output below a heavy one refuses the outputs in the
    // order they came and accepts them heaviest first.
    {
        Sample design;
        Rules rules;
        rules.heavy_first = true;
        const unsigned a = design.add("a", true), b = design.add("b", true);
        const unsigned light = design.function("y1", true, 1, {a, b});
        const unsigned mid   = design.function("y2", true, 5, {a, b});
        const unsigned heavy = design.function("y3", true, 9, {a, b});
        const auto placement = place_mach5(small, design.signals, rules.test(design));
        verify(small, design, rules, placement);
        require(placement.blocks == 1 && placement.cells[heavy] < placement.cells[mid] &&
                    placement.cells[mid] < placement.cells[light],
                "the arrangement that the block test accepts is taken");
    }

    // Refusals. A function that reads 33 signals fits no block.
    {
        Sample design;
        Rules rules;
        std::vector<unsigned> inputs;
        for (unsigned n = 0; n < 33; ++n)
            inputs.push_back(design.add("i" + std::to_string(n), true));
        design.function("wide", false, 1, inputs);
        refuses(small, design, rules, "wide reads 33 signals, and a block has 32 array inputs",
                "a function of 33 signals");
        design.signals.back().reads.pop_back();
        require(refusal(small, design, rules).empty(), "a function of 32 signals is placed");
    }
    // More functions than macrocells.
    {
        Sample design;
        Rules rules;
        const unsigned a = design.add("a", true);
        for (unsigned n = 0; n < small.macrocells + 2; ++n)
            design.function("n" + std::to_string(n), false, 1, {a});
        refuses(small, design, rules, "2 of 130 functions found no block", "130 functions on 128 macrocells");
        refuses(small, design, rules, "ran out of macrocells", "130 functions on 128 macrocells");
        design.signals.resize(design.signals.size() - 2);
        const auto placement = place_mach5(small, design.signals, rules.test(design));
        verify(small, design, rules, placement);
        require(placement.blocks == small.blocks(), "128 functions fill 128 macrocells");
    }
    // More outputs than pads: every pad holds an output of a node that
    // reads itself, and one more finds none.
    {
        Sample design;
        Rules rules;
        const unsigned a = design.function("a", false, 1, {0});
        for (unsigned n = 0; n < pads; ++n)
            design.function("y" + std::to_string(n), true, 1, {a});
        verify(small, design, rules, place_mach5(small, design.signals, rules.test(design)));
        design.function("over", true, 1, {a});
        refuses(small, design, rules, "1 of " + std::to_string(pads + 2) + " functions found no block",
                "one output more than pads");
        refuses(small, design, rules, "ran out of pins", "one output more than pads");
    }
    // More inputs than pins.
    {
        Sample design;
        Rules rules;
        std::vector<unsigned> inputs;
        for (unsigned n = 0; n < pads + 1; ++n)
            inputs.push_back(design.add("i" + std::to_string(n), true));
        for (std::size_t n = 0; n < inputs.size(); n += 23)
            design.function(
                "n" + std::to_string(n), false, 1,
                {inputs.begin() + std::ptrdiff_t(n), inputs.begin() + std::ptrdiff_t(std::min(n + 23, inputs.size()))});
        refuses(small, design, rules, "no pin is left for the input", "one input more than pins");
        design.signals[0].pin = false;  // one of them is no pin signal after all
        verify(small, design, rules, place_mach5(small, design.signals, rules.test(design)));
    }
    // A sum of 68 product terms needs 17 clusters.
    {
        Sample design;
        Rules rules;
        const unsigned a = design.add("a", true);
        design.function("sum", true, 68, {a});
        refuses(small, design, rules, "1 of 1 function found no block", "a sum of 68 product terms");
        refuses(small, design, rules, "ran out of clusters", "a sum of 68 product terms");
        design.signals.back().terms = 64;
        require(refusal(small, design, rules).empty(), "a sum of 64 product terms is placed");
    }
    // What the block test refuses is named: nine clocks, or nine control
    // terms, when a block holds one and the device has eight blocks.
    for (const bool clocks : {true, false}) {
        Sample design;
        Rules rules;
        (clocks ? rules.clocks : rules.controls) = 1;
        const unsigned a                         = design.add("a", true);
        for (unsigned n = 0; n < small.blocks() + 1; ++n) {
            const unsigned s                            = design.function("r" + std::to_string(n), false, 1, {a});
            (clocks ? design.clock : design.control)[s] = int(n);
        }
        refuses(small, design, rules, "1 of 9 functions found no block", "nine clocks or control terms");
        refuses(small, design, rules, clocks ? "ran out of clock lines" : "ran out of control terms",
                "nine clocks or control terms");
        design.signals.pop_back();
        const auto placement = place_mach5(small, design.signals, rules.test(design));
        verify(small, design, rules, placement);
        require(placement.blocks == small.blocks(), "eight clocks or control terms take eight blocks");
    }
    // Segment-interconnect lines. Every macrocell holds a fixed node that
    // reads a node of the other segment: 128 signals between the segments,
    // which the 128 lines of the device carry. An input that both segments
    // read is one too many.
    {
        Sample design;
        Rules rules;
        for (unsigned n = 0; n < small.macrocells; ++n) {
            const unsigned s             = design.function("n" + std::to_string(n), false, 1, {});
            design.signals[s].reads      = {(n + small.macrocells / 2) % small.macrocells};
            design.signals[s].fixed_cell = int(n);
        }
        const auto placement = place_mach5(small, design.signals, rules.test(design));
        verify(small, design, rules, placement);
        require(placement.crossing == small.lines && placement.segment_reads == 64,
                "every node is read in the other segment");
        const unsigned x = design.add("x", true);
        design.signals[0].reads.push_back(x);
        design.signals[small.macrocells / 2].reads.push_back(x);
        refuses(small, design, rules, "129 signals between the segments for 128 segment-interconnect lines",
                "one signal more than segment-interconnect lines");
    }

    // Fixed places: an output and an input on I/O pins, a clock on the
    // third clock pin and a buried function in a macrocell.
    {
        Sample design;
        Rules rules;
        const unsigned clock = design.add("clk", true), enable = design.add("en", true);
        std::vector<unsigned> q;
        for (unsigned n = 0; n < 4; ++n)
            q.push_back(design.function("q" + std::to_string(n), true, 2, {}));
        for (const unsigned s : q) {
            design.signals[s].reads = {enable, q[0], q[1], q[2], q[3]};
            design.clocked(s, clock);
        }
        const unsigned node = design.function("node", false, 1, {q[0], q[3]});
        unsigned out_cell = 0, in_cell = 15;
        while (!medium.pad_pin(9, out_cell))
            ++out_cell;
        while (!medium.pad_pin(1, in_cell))
            --in_cell;
        design.signals[q[0]].fixed_pin   = medium.pad_pin(9, out_cell);
        design.signals[enable].fixed_pin = medium.pad_pin(1, in_cell);
        design.signals[clock].fixed_pin  = medium.clock_pins[2];
        design.signals[node].fixed_cell  = 13 * 16 + 5;
        const auto placement             = place_mach5(medium, design.signals, rules.test(design));
        verify(medium, design, rules, placement);
        require(placement.cells[q[0]] == int(9 * cells + out_cell) && placement.cells[node] == 13 * 16 + 5,
                "fixed functions are in their macrocells");
        require(placement.pins[enable] == medium.pad_pin(1, in_cell), "a fixed input is on its pin");
        require(placement.clock_signals[2] == int(clock) && placement.clock_signals[0] < 0,
                "a fixed clock is on its clock pin and takes no other");

        // Places that the device does not have, or that two signals claim.
        auto wrong                    = design;
        wrong.signals[q[1]].fixed_pin = wrong.signals[q[0]].fixed_pin;
        refuses(medium, wrong, rules, "q0 and q1 are fixed on one pin", "two signals on one pin");
        wrong                           = design;
        wrong.signals[enable].fixed_pin = medium.ground_pins.front();
        refuses(medium, wrong, rules, "which is no I/O or clock pin", "an input on a ground pin");
        wrong                         = design;
        wrong.signals[q[2]].fixed_pin = medium.clock_pins[0];
        refuses(medium, wrong, rules, "q2 has logic and cannot be on a clock pin", "a function on a clock pin");
        wrong                          = design;
        wrong.signals[node].fixed_cell = int(medium.macrocells);
        refuses(medium, wrong, rules, "a macrocell that", "a node in a macrocell that is not there");
        // A block that cannot hold what is fixed in it.
        wrong                           = design;
        const unsigned other            = wrong.function("other", false, 1, {q[0]});
        wrong.signals[other].fixed_cell = 13 * 16 + 6;
        wrong.control[node]             = 1;
        wrong.control[other]            = 2;
        rules.controls                  = 1;
        refuses(medium, wrong, rules,
                "block 3B cannot hold the functions that the design fixes there: it runs out of control terms",
                "two control terms fixed in a block of one");
    }

    // A larger design: 300 functions on 512 macrocells, twice with the same
    // result, in bounded time. The result is the same on every platform.
    {
        const auto design = chained(300, 90, 20231);
        Rules rules;
        const auto start     = std::chrono::steady_clock::now();
        const auto placement = place_mach5(large, design.signals, rules.test(design));
        const auto seconds   = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        verify(large, design, rules, placement);
        require(placement.crossing <= large.lines && placement.segment_reads <= Mach5DeviceLayout::segment_lines,
                "the larger design stays within the lines of the device");
        require(seconds < 60, "the larger design is placed in a minute");
        require(same(placement, place_mach5(large, design.signals, rules.test(design))),
                "the larger design is placed the same way twice");
        if (argc > 1)
            std::cout << "300 functions: " << placement.blocks << " blocks, " << placement.crossing
                      << " signals between segments, size " << placement.target << ", order " << placement.variant
                      << ", digest " << digest(placement) << ", " << seconds << " s\n";
        require(digest(placement) == 1292994568u, "the larger design is placed as on every other platform");
    }
    std::cout << "mach5_place_test: ok\n";
    return 0;
}
