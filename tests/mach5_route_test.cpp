// The MACH 5 router on made-up problems: small ones with a known answer,
// dense random ones that an independent check of the wiring rules verifies,
// and problems that cannot be routed, whose refusal must name what is in
// the way.
//
// `mach5_route_test stress [TRIES]` routes random problems in which every
// block of a device reads 24, 28, 30 or 32 signals and prints how many of
// them the router solves. It is a measurement, not a test.
#include "device_mach5.hpp"
#include "fitter_mach5_route.hpp"
#include "logic.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace machxl;
using Kind = Mach5RouteSource::Kind;

namespace {
// Every rule of the wiring, from the tables of the device and the result
// alone: each line, segment-interconnect line and array input carries one
// signal, each switch offers what it is set to, and every reader is served.
void verify(const Mach5DeviceLayout& d, const std::vector<Mach5RouteSignal>& signals, const Mach5Routing& routing)
{
    std::map<std::pair<unsigned, unsigned>, unsigned> carried;  // (segment, line) -> signal
    std::set<std::pair<unsigned, unsigned>> fed, sources, connected, served;
    std::map<unsigned, unsigned> driven;  // segment-interconnect line -> signal
    for (const auto& feed : routing.feeds) {
        const auto& source = signals.at(feed.signal).sources.at(feed.source);
        bool offered       = false;
        if (source.kind == Kind::Clock) {
            assert(d.clock_segments[source.index] == feed.segment);
            for (unsigned n = 0; n < 3; ++n)
                offered = offered || d.clock_line(source.index, n) == feed.line;
        } else {
            assert(source.block / 4 == feed.segment);
            for (unsigned n = 0; n < 3; ++n)
                offered = offered || d.level2_line(source.block, source.index + (source.kind == Kind::Pad ? 16 : 0),
                                                   n) == feed.line;
        }
        assert(offered);
        assert(carried.emplace(std::make_pair(feed.segment, feed.line), feed.signal).second);
        assert(sources.insert({feed.signal, feed.source}).second);
        fed.insert({feed.segment, feed.line});
    }
    const auto reaches = [&](unsigned segment, unsigned g, unsigned line) {
        bool found = false;
        for (unsigned n = 0; n < 3; ++n)
            found = found || d.level3_line(segment, g, n) == line;
        return found;
    };
    for (const auto& drive : routing.drives) {
        assert(drive.long_line < d.lines && reaches(drive.segment, drive.long_line, drive.line));
        // Only a line that a source feeds drives a segment-interconnect line.
        assert(fed.count({drive.segment, drive.line}) && carried.at({drive.segment, drive.line}) == drive.signal);
        assert(driven.emplace(drive.long_line, drive.signal).second);
        assert(connected.insert({drive.segment, drive.long_line}).second);
    }
    for (const auto& listen : routing.listens) {
        assert(reaches(listen.segment, listen.long_line, listen.line));
        assert(driven.count(listen.long_line) && driven.at(listen.long_line) == listen.signal);
        assert(carried.emplace(std::make_pair(listen.segment, listen.line), listen.signal).second);
        assert(connected.insert({listen.segment, listen.long_line}).second);
    }
    std::set<std::pair<unsigned, unsigned>> inputs;
    for (const auto& input : routing.inputs) {
        assert(inputs.insert({input.block, input.input}).second);
        assert(served.insert({input.signal, input.block}).second);
        if (input.line < 0) {
            bool local = false;
            for (const auto& source : signals.at(input.signal).sources)
                local = local || (source.kind != Kind::Clock && source.block == input.block &&
                                  source.index + (source.kind == Kind::Pad ? 16 : 0) == input.input &&
                                  (!source.second || routing.local_pads));
            assert(local);
        } else {
            bool offered = false;
            for (unsigned n = 0; n < 7; ++n)
                offered = offered || d.level1_line(input.block, input.input, n) == unsigned(input.line);
            assert(offered);
            assert(carried.count({input.block / 4, unsigned(input.line)}) &&
                   carried.at({input.block / 4, unsigned(input.line)}) == input.signal);
        }
    }
    std::set<std::pair<unsigned, unsigned>> wanted;
    for (unsigned n = 0; n < signals.size(); ++n)
        for (const unsigned block : signals[n].readers)
            wanted.insert({n, block});
    assert(served == wanted);
}

bool same(const Mach5Routing& a, const Mach5Routing& b)
{
    const auto text = [](const Mach5Routing& r) {
        std::string out;
        for (const auto& x : r.feeds)
            out += "F" + std::to_string(x.signal) + "." + std::to_string(x.source) + "." + std::to_string(x.segment) +
                   "." + std::to_string(x.line);
        for (const auto& x : r.drives)
            out += "D" + std::to_string(x.signal) + "." + std::to_string(x.long_line) + "." +
                   std::to_string(x.segment) + "." + std::to_string(x.line);
        for (const auto& x : r.listens)
            out += "L" + std::to_string(x.signal) + "." + std::to_string(x.segment) + "." + std::to_string(x.line) +
                   "." + std::to_string(x.long_line);
        for (const auto& x : r.inputs)
            out += "I" + std::to_string(x.signal) + "." + std::to_string(x.block) + "." + std::to_string(x.input) +
                   "." + std::to_string(x.line);
        return out;
    };
    return text(a) == text(b) && a.iterations == b.iterations && a.starts == b.starts;
}

// The message of the refusal, or nothing when the problem is routed.
std::string refusal(const Mach5DeviceLayout& d, const std::vector<Mach5RouteSignal>& signals,
                    const Mach5RouteLimits& limits = {})
{
    try {
        verify(d, signals, route_mach5(d, signals, limits));
    } catch (const LogicError& error) {
        return error.what();
    }
    return {};
}

bool contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// Numbers for the random problems: the same on every platform.
class Numbers
{
   public:
    explicit Numbers(std::uint32_t seed) : state_(seed * 747796405u + 2891336453u) {}
    unsigned below(unsigned limit)
    {
        state_ = state_ * 1664525u + 1013904223u;
        return unsigned((std::uint64_t(state_ >> 8) * limit) >> 24);
    }
    // `count` of the numbers below `limit`, in random order.
    std::vector<unsigned> sample(unsigned limit, unsigned count)
    {
        std::vector<unsigned> all(limit);
        for (unsigned n = 0; n < limit; ++n)
            all[n] = n;
        count = std::min(count, limit);
        for (unsigned n = 0; n < count; ++n)
            std::swap(all[n], all[n + below(limit - n)]);
        all.resize(count);
        return all;
    }

   private:
    std::uint32_t state_;
};

// A device on which every block has 16 macrocell signals and `pads` input
// pads and reads `reads` signals: the share `own` from its own segment, the
// rest from `exported` signals that the other segments offer.
std::vector<Mach5RouteSignal> dense(const Mach5DeviceLayout& d, std::uint32_t seed, unsigned reads, double own,
                                    unsigned exported, unsigned pads)
{
    Numbers numbers(seed);
    std::vector<Mach5RouteSignal> signals;
    std::vector<std::vector<unsigned>> by_segment(d.segments);
    for (unsigned block = 0; block < d.blocks(); ++block) {
        for (unsigned cell = 0; cell < 16; ++cell) {
            by_segment[block / 4].push_back(unsigned(signals.size()));
            signals.push_back(
                {"c" + std::to_string(block) + "_" + std::to_string(cell), {{Kind::Cell, block, cell, false}}, {}});
        }
        for (const unsigned pad : numbers.sample(16, pads)) {
            by_segment[block / 4].push_back(unsigned(signals.size()));
            signals.push_back(
                {"p" + std::to_string(block) + "_" + std::to_string(pad), {{Kind::Pad, block, pad, false}}, {}});
        }
    }
    const auto pool = numbers.sample(unsigned(signals.size()), exported);
    for (unsigned block = 0; block < d.blocks(); ++block) {
        const unsigned segment = block / 4;
        const auto& local      = by_segment[segment];
        const unsigned near    = std::min(unsigned(reads * own + 0.5), unsigned(local.size()));
        for (const unsigned n : numbers.sample(unsigned(local.size()), near))
            signals[local[n]].readers.push_back(block);
        std::vector<unsigned> other;
        for (const unsigned n : pool)
            if (signals[n].sources.front().block / 4 != segment)
                other.push_back(n);
        for (const unsigned n : numbers.sample(unsigned(other.size()), reads - near))
            signals[other[n]].readers.push_back(block);
    }
    return signals;
}

int stress(unsigned tries)
{
    std::cout << "every block reads K signals; routed / tried, one attempt of 400 iterations each\n";
    for (const unsigned reads : {24u, 28u, 30u, 32u}) {
        unsigned total = 0, solved = 0;
        std::cout << "K = " << reads << ":";
        for (const char* device : {"MACH128100", "MACH256208", "MACH512352"}) {
            const auto& d   = mach5_device_layout(device);
            unsigned routed = 0, tried = 0;
            for (const double own : {1.0, 0.75, 0.5})
                for (const double share : {0.5, 0.8, 1.0})
                    for (const unsigned pads : {4u, 16u}) {
                        if (own == 1.0 && share != 0.5)
                            continue;
                        for (unsigned n = 0; n < tries; ++n, ++tried) {
                            const auto signals = dense(d, 1000 * d.segments + 17 * n + reads, reads, own,
                                                       unsigned(d.lines * share), pads);
                            Mach5RouteLimits limits;
                            limits.starts = 1;
                            routed += refusal(d, signals, limits).empty();
                        }
                    }
            std::cout << "  " << d.segments << " segments " << routed << "/" << tried;
            total += tried;
            solved += routed;
        }
        std::cout << "  all " << solved << "/" << total << std::endl;
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::string(argv[1]) == "stress")
        return stress(argc > 2 ? unsigned(std::atoi(argv[2])) : 10);

    const auto& small = mach5_device_layout("MACH128100");
    // A signal that only its own block reads needs no line: the array input
    // with the number of its macrocell reads it Local.
    {
        const std::vector<Mach5RouteSignal> signals{{"q", {{Kind::Cell, 1, 3, false}}, {1}}};
        const auto routing = route_mach5(small, signals);
        verify(small, signals, routing);
        assert(routing.feeds.empty() && routing.drives.empty() && routing.listens.empty());
        assert(routing.inputs.size() == 1 && routing.inputs[0].block == 1 && routing.inputs[0].input == 3 &&
               routing.inputs[0].line < 0);
        assert(routing.iterations == 1 && routing.starts == 1 && !routing.matched && !routing.local_pads);
    }
    // An input pad read in its own block, in another block of its segment
    // and in the other segment: Local, one line, and one
    // segment-interconnect line with a line that listens.
    {
        const std::vector<Mach5RouteSignal> signals{{"a", {{Kind::Pad, 0, 5, false}}, {4, 0, 2, 0}}};
        const auto routing = route_mach5(small, signals);
        verify(small, signals, routing);
        assert(routing.feeds.size() == 1 && routing.drives.size() == 1 && routing.listens.size() == 1);
        assert(routing.inputs.size() == 3 && routing.inputs[0].input == 21 && routing.inputs[0].line < 0);
        assert(routing.listens[0].segment == 1 && routing.drives[0].line == routing.feeds[0].line);
    }
    // A second-source pad drives a line like any source but is not read
    // Local: the own block takes the macrocell.
    {
        const std::vector<Mach5RouteSignal> signals{
            {"y", {{Kind::Cell, 2, 7, false}, {Kind::Pad, 2, 7, true}}, {2, 3}}};
        const auto routing = route_mach5(small, signals);
        verify(small, signals, routing);
        assert(routing.feeds.size() == 1 && routing.inputs.size() == 2);
        assert(routing.inputs[0].block == 2 && routing.inputs[0].input == 7 && routing.inputs[0].line < 0);
    }
    // The four clock pins, each read in every block; a signal without a
    // reader takes nothing.
    {
        std::vector<Mach5RouteSignal> signals;
        for (unsigned pin = 0; pin < 4; ++pin)
            signals.push_back({"ck" + std::to_string(pin), {{Kind::Clock, 0, pin, false}}, {0, 1, 2, 3, 4, 5, 6, 7}});
        signals.push_back({"idle", {{Kind::Cell, 0, 0, false}}, {}});
        const auto routing = route_mach5(small, signals);
        verify(small, signals, routing);
        assert(routing.signals == 4 && routing.inputs.size() == 32 && routing.listens.size() == 4);
    }
    // Dense problems on the dies of two, four and eight segments: every
    // block reads 24 signals, half of them from other segments. The result
    // obeys every rule and is the same when the problem is routed again.
    for (const char* device : {"MACH128100", "MACH256208", "MACH512352"}) {
        const auto& d      = mach5_device_layout(device);
        const auto signals = dense(d, 7, 24, 0.5, d.lines / 2, 8);
        const auto routing = route_mach5(d, signals);
        verify(d, signals, routing);
        assert(routing.iterations > 1);
        assert(same(routing, route_mach5(d, signals)));
        for (unsigned block = 0; block < d.blocks(); ++block)
            assert(std::count_if(routing.inputs.begin(), routing.inputs.end(),
                                 [&](const Mach5Routing::Input& input) { return input.block == block; }) == 24);
    }

    // More signals than a block has array inputs.
    {
        std::vector<Mach5RouteSignal> signals;
        for (unsigned n = 0; n < 33; ++n)
            signals.push_back({"s" + std::to_string(n), {{Kind::Cell, 4 + n / 16, n % 16, false}}, {1}});
        const auto message = refusal(small, signals);
        assert(contains(message, "block 0B reads 33 signals, and a block has 32 array inputs: s0 s1 s10"));
    }
    // More signals than a segment has lines: all 128 elements of segment 0
    // are read in segment 1, and a clock pin of segment 0 in block 0A.
    {
        std::vector<Mach5RouteSignal> signals;
        for (unsigned n = 0; n < 128; ++n)
            signals.push_back({"s" + std::to_string(n),
                               {{n % 32 < 16 ? Kind::Cell : Kind::Pad, n / 32, n % 16, false}},
                               {4 + n / 32}});
        unsigned pin = 0;
        while (small.clock_segments[pin] != 0)
            ++pin;
        signals.push_back({"ck", {{Kind::Clock, 0, pin, false}}, {0}});
        const auto message = refusal(small, signals);
        assert(contains(message, "segment 0 needs 129 block-interconnect lines"));
    }
    // More signals between the segments than the device has
    // segment-interconnect lines: 33 signals of each of four segments are
    // read in the next segment.
    {
        const auto& d = mach5_device_layout("MACH256208");
        std::vector<Mach5RouteSignal> signals;
        for (unsigned segment = 0; segment < 4; ++segment)
            for (unsigned n = 0; n < 33; ++n)
                signals.push_back({"s" + std::to_string(segment) + "_" + std::to_string(n),
                                   {{n % 32 < 16 ? Kind::Cell : Kind::Pad, 4 * segment + n / 32, n % 16, false}},
                                   {4 * ((segment + 1) % 4) + n % 4}});
        const auto message = refusal(d, signals);
        assert(contains(message,
                        "132 signals are read outside their own segment, and MACH256208 has 128 "
                        "segment-interconnect lines"));
        signals.resize(64);
        assert(refusal(d, signals).empty());
    }
    // A problem within every count that still has no routing. The sources
    // of a segment and its lines fall into groups: the sources of a group
    // drive lines of that group only, and a group has as many lines as
    // sources. When every source of the groups that hold the three lines of
    // a clock pin needs a line, none is left for the clock pin. The refusal
    // names the segment, a line and the signals that want it, and it is the
    // same when the problem is routed again.
    {
        unsigned pin = 0;
        while (small.clock_segments[pin] != 0)
            ++pin;
        // group[line]: the lowest line that it is joined to through sources.
        std::vector<unsigned> group(128);
        for (unsigned line = 0; line < 128; ++line)
            group[line] = line;
        for (bool changed = true; changed;) {
            changed = false;
            for (unsigned block = 0; block < 4; ++block)
                for (unsigned element = 0; element < 32; ++element) {
                    unsigned lowest = 128;
                    for (unsigned n = 0; n < 3; ++n)
                        lowest = std::min(lowest, group[small.level2_line(block, element, n)]);
                    for (unsigned n = 0; n < 3; ++n) {
                        auto& held = group[small.level2_line(block, element, n)];
                        changed    = changed || held != lowest;
                        held       = lowest;
                    }
                }
        }
        std::set<unsigned> groups;
        for (unsigned n = 0; n < 3; ++n)
            groups.insert(group[small.clock_line(pin, n)]);
        std::vector<Mach5RouteSignal> signals;
        for (unsigned block = 0; block < 4; ++block)
            for (unsigned element = 0; element < 32; ++element)
                if (groups.count(group[small.level2_line(block, element, 0)]))
                    signals.push_back({"s" + std::to_string(block) + "_" + std::to_string(element),
                                       {{element < 16 ? Kind::Cell : Kind::Pad, block, element % 16, false}},
                                       {(block + 1) % 4}});
        assert(!signals.empty() && signals.size() < 128);
        assert(refusal(small, signals).empty());
        signals.push_back({"ck", {{Kind::Clock, 0, pin, false}}, {4}});
        const auto message = refusal(small, signals);
        assert(contains(message, "the design cannot be routed: segment 0: block-interconnect line "));
        assert(contains(message, " is wanted by "));
        assert(contains(message, "(4 attempts of 400 iterations)"));
        assert(message == refusal(small, signals));
        // The refusal carries the blocks of the contested segment for a
        // placer to relieve; a design beyond a capacity names none.
        try {
            route_mach5(small, signals);
            assert(false);
        } catch (const Mach5RouteError& error) {
            assert(!error.blocks.empty() && error.blocks.front() < 4);
        }
        try {
            signals.clear();
            for (unsigned n = 0; n < 33; ++n)
                signals.push_back({"w" + std::to_string(n), {{Kind::Cell, 4 + n / 16, n % 16, false}}, {0}});
            route_mach5(small, signals);
            assert(false);
        } catch (const Mach5RouteError& error) {
            assert(error.blocks.empty());
        }
    }
    // Sources that are not a place of the device.
    assert(contains(refusal(small, {{"x", {}, {0}}}), "x is read but has no place"));
    assert(contains(refusal(small, {{"x", {{Kind::Cell, 8, 0, false}}, {0}}}), "x: no such macrocell or pad"));
    assert(contains(refusal(small, {{"x", {{Kind::Cell, 0, 0, false}}, {8}}}), "x: no such block"));
    std::cout << "MACH 5 router: made-up problems routed, checked and refused\n";
    return 0;
}
