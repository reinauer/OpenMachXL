#pragma once

#include "device_mach5.hpp"
#include "logic.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace machxl {

// Routing of a MACH 5 fit: which block-interconnect lines, which
// segment-interconnect lines and which array inputs carry every signal from
// its place to the blocks whose product terms read it.
//
// A signal has one or two source elements: a macrocell feedback, a pad or a
// clock pin. A source drives one of its three lines of its segment. A line
// of the signal's segment can drive a segment-interconnect line, which a
// line of another segment listens to. An array input of a reading block
// takes one of the lines that carry the signal in the block's segment, or
// reads the source of its own number in its own block (Local) without any
// line. Every line, every segment-interconnect line and every array input
// carries one signal.

// A source element of a signal.
struct Mach5RouteSource
{
    enum class Kind : std::uint8_t
    {
        Cell,
        Pad,
        Clock
    };
    Kind kind      = Kind::Cell;
    unsigned block = 0;  // Cell, Pad
    unsigned index = 0;  // macrocell or pad 0-15 of the block; clock pin 0-3
    // A pad that stands beside the macrocell of the signal. It can drive a
    // line like any source. An array input reads it Local only when the
    // design cannot be routed otherwise.
    bool second = false;
};

struct Mach5RouteSignal
{
    std::string name;
    std::vector<Mach5RouteSource> sources;  // one, or the macrocell and the pad of one place
    std::vector<unsigned> readers;          // the blocks whose product terms read the signal
};

// The routes of all signals. `signal` and `source` count in the lists that
// route_mach5() was given.
struct Mach5Routing
{
    struct Feed
    {
        unsigned signal, source, segment, line;
    };
    struct Drive
    {
        unsigned signal, long_line, segment, line;
    };
    struct Listen
    {
        unsigned signal, segment, line, long_line;
    };
    struct Input
    {
        unsigned signal, block, input;
        int line;  // -1: Local
    };
    std::vector<Feed> feeds;      // by segment and line
    std::vector<Drive> drives;    // by segment-interconnect line
    std::vector<Listen> listens;  // by segment and line
    std::vector<Input> inputs;    // by block and array input
    unsigned signals    = 0;      // signals with a reader
    unsigned starts     = 0;      // attempts, the successful one included
    unsigned iterations = 0;      // of the successful attempt
    bool matched        = false;  // the array inputs come from the matching
    bool local_pads     = false;  // second-source pads were open to Local reads
};

struct Mach5RouteLimits
{
    unsigned iterations = 400;  // of one attempt
    unsigned starts     = 4;    // attempts for each of the two rules for Local reads
};

// The failure of route_mach5(). `blocks` are the blocks that a placer can
// relieve, the most contested first: a block counts once for each of its
// array inputs that stays contested and a quarter for each contested line
// of its segment. It is empty when the design exceeds a capacity that no
// routing can change.
class Mach5RouteError : public LogicError
{
   public:
    Mach5RouteError(const std::string& message, std::vector<unsigned> contested)
        : LogicError(message), blocks(std::move(contested))
    {
    }
    std::vector<unsigned> blocks;
};

// Routes every signal, or throws Mach5RouteError with the resources that
// stay contested: the block whose array inputs, or the segment whose lines,
// the named signals cannot share. The result is the same on every platform.
//
// The method is negotiated congestion. Every signal in turn takes the
// cheapest of its complete routes, where a resource costs more the more
// signals use it now and the more often it was contested before. Signals on
// contested resources are routed again until nothing is shared. When only
// array inputs are still shared, a bipartite matching of each block's
// signals to its array inputs settles them. An attempt that does not end
// starts again with other initial costs; after `starts` attempts the same
// number is made with Local reads of second-source pads allowed.
Mach5Routing route_mach5(const Mach5DeviceLayout& layout, const std::vector<Mach5RouteSignal>& signals,
                         const Mach5RouteLimits& limits = {});

}  // namespace machxl
