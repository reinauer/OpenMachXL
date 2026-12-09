#pragma once
#include <array>
#include <optional>
#include <vector>

namespace machxl {
// The choices inside a MACH 5 block that a placement may leave to the fit:
// which clusters serve the product terms of each macrocell, which of RI0 to
// RI2 holds each set, reset and latch enable, and which of the four clock
// lines each clock takes. The functions here decide one block from numbers
// alone; they read no device tables beyond the reach of the cluster
// steering and write nothing. Every result is the same on every platform:
// candidates are tried in the order of their indices.

// A macrocell may take this many clusters.
constexpr unsigned mach5_clusters_per_macrocell = 4;

struct Mach5ClusterDemand
{
    // Product terms of the sum of each macrocell; 0 for none.
    std::array<unsigned, 16> terms{};
    // The macrocell has an XOR term, which takes term 0 of its own cluster.
    std::array<bool, 16> exclusive{};
};

struct Mach5ClusterChoice
{
    // The macrocell that each cluster serves, -1 for none.
    std::array<int, 16> owner;
    // Steps of the exact search; 0 if taking the nearest clusters sufficed.
    unsigned long steps = 0;
};

// Every macrocell with terms takes its own cluster; one that needs more
// takes the nearest cluster in its reach that is free and whose own
// macrocell has no terms. If a macrocell stays short, an exact search goes
// through the clusters in order. No value: the clusters of the block cannot
// hold the terms; `short_cell` is then a macrocell that stayed short.
std::optional<Mach5ClusterChoice> mach5_allocate_clusters(const Mach5ClusterDemand& demand, unsigned& short_cell);

// The registers of a block that share a clock.
struct Mach5ClockClass
{
    bool pin      = false;  // a clock pin; else a product term
    bool rising   = true;   // pin: its rising edge; term: not complemented
    int clock_pin = -1;     // pin: which clock pin, 0-3
    int enable    = -1;     // pin: its clock enable, a number per term; -1 for none
    int fixed     = -1;     // the clock line that the placement gives it
};

// A register or latch of a block, in the order of the macrocells.
struct Mach5ClockUser
{
    int clock_class = -1;  // -1: a latch
};

// The clock line of each class: the cheapest assignment that the device
// allows, a product term in line 3 or line 0, a clock pin in line 2 (rising
// edge), line 3 (falling edge), line 0 or line 1. With `latches_rest` every
// latch needs a clock line to rest on, as on the dies with fewer than five
// segments. A class keeps the line that the placement gives it. No value:
// the clocks do not fit the four lines.
std::optional<std::vector<unsigned>> mach5_allocate_clock_lines(const std::vector<Mach5ClockClass>& classes,
                                                                const std::vector<Mach5ClockUser>& users,
                                                                bool latches_rest);

// A term that needs one of RI0 to RI2.
struct Mach5SetResetTerm
{
    bool latch_enable = false;  // RI2 only
    bool complemented = false;  // RI1 or RI2
};

// The term of RI0 to RI2 for each entry, most restricted first. With `idle`
// one term must stay free for the registers without set and reset. No
// value: the block has too few set/reset terms.
std::optional<std::vector<unsigned>> mach5_allocate_set_reset(const std::vector<Mach5SetResetTerm>& terms, bool idle);
}  // namespace machxl
