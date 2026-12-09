#include "device_mach5.hpp"
#include "fitter_mach5_alloc.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <set>
#include <utility>
#include <vector>

// Checks the choices that the MACH 5 fit makes inside a block: the clusters
// against an independent search over every choice, and the clock lines and
// set/reset terms on cases whose answer is known.
namespace {
using namespace machxl;

int failures = 0;
void expect(bool condition, const std::string& what)
{
    if (!condition) {
        ++failures;
        std::cerr << "failed: " << what << '\n';
    }
}

// Whether the clusters can serve the terms at all: macrocell by macrocell,
// every set of free clusters in its reach.
bool possible(const Mach5ClusterDemand& demand, unsigned cell, unsigned taken,
              std::set<std::pair<unsigned, unsigned>>& failed)
{
    while (cell < 16 && !demand.terms[cell])
        ++cell;
    if (cell == 16)
        return true;
    if (failed.count({cell, taken}))
        return false;
    const auto reach     = mach5_steering_clusters(cell);
    const unsigned width = reach.last - reach.first + 1;
    for (unsigned subset = 1; subset < (1u << width); ++subset) {
        unsigned clusters = 0, capacity = 0, count = 0;
        for (unsigned n = 0; n < width; ++n)
            if (subset >> n & 1) {
                clusters |= 1u << (reach.first + n);
                capacity += demand.exclusive[reach.first + n] ? 3 : 4;
                ++count;
            }
        if (count > mach5_clusters_per_macrocell || (clusters & taken) || capacity < demand.terms[cell])
            continue;
        if (possible(demand, cell + 1, taken | clusters, failed))
            return true;
    }
    failed.insert({cell, taken});
    return false;
}

void clusters()
{
    std::uint32_t state = 12345;
    const auto random   = [&](unsigned limit) {
        state = state * 1664525u + 1013904223u;
        return unsigned((state >> 8) % limit);
    };
    unsigned found = 0, searched = 0;
    unsigned long most = 0;
    double slowest     = 0;
    for (unsigned block = 0; block < 400; ++block) {
        Mach5ClusterDemand demand;
        const unsigned functions = 4 + random(13), limit = 2 + random(15);
        for (unsigned n = 0; n < functions; ++n) {
            const unsigned cell    = random(16);
            demand.terms[cell]     = random(limit + 1);
            demand.exclusive[cell] = random(10) < 3;
        }
        unsigned short_cell = 99;
        const auto start    = std::chrono::steady_clock::now();
        const auto choice   = mach5_allocate_clusters(demand, short_cell);
        const double time   = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        slowest             = std::max(slowest, time);
        std::set<std::pair<unsigned, unsigned>> failed;
        const bool wanted = possible(demand, 0, 0, failed);
        expect(bool(choice) == wanted, "block " + std::to_string(block) + ": the search and the allocator disagree");
        if (!choice) {
            expect(short_cell < 16 && demand.terms[short_cell], "block " + std::to_string(block) + ": short macrocell");
            continue;
        }
        ++found;
        searched += choice->steps != 0;
        most = std::max(most, choice->steps);
        std::array<unsigned, 16> capacity{}, count{};
        for (unsigned c = 0; c < 16; ++c) {
            const int owner = choice->owner[c];
            if (owner < 0)
                continue;
            const auto reach = mach5_steering_clusters(unsigned(owner));
            expect(c >= reach.first && c <= reach.last, "block " + std::to_string(block) + ": cluster out of reach");
            capacity[unsigned(owner)] += demand.exclusive[c] ? 3 : 4;
            ++count[unsigned(owner)];
        }
        for (unsigned cell = 0; cell < 16; ++cell)
            expect(capacity[cell] >= demand.terms[cell] && count[cell] <= mach5_clusters_per_macrocell,
                   "block " + std::to_string(block) + ": macrocell " + std::to_string(cell) + " is not served");
    }
    std::cout << "clusters: 400 blocks, " << found << " allocated, " << searched << " by the exact search, at most "
              << most << " steps\n";
    // Not part of the result: the time differs from run to run.
    std::cerr << "slowest cluster allocation: " << slowest * 1000 << " ms\n";
}

void clocks()
{
    const auto lines = [](std::vector<Mach5ClockClass> classes, std::vector<Mach5ClockUser> users = {},
                          bool rest = false) { return mach5_allocate_clock_lines(classes, users, rest); };
    Mach5ClockClass rising, falling, term, complemented, other;
    rising.pin = falling.pin = other.pin = true;
    rising.clock_pin = falling.clock_pin = 0;
    falling.rising                       = false;
    other.clock_pin                      = 1;
    complemented.rising                  = false;
    using Lines                          = std::vector<unsigned>;
    expect(lines({rising}) == Lines{2}, "a rising clock pin takes line 2");
    expect(lines({falling}) == Lines{3}, "a falling clock pin takes line 3");
    expect(lines({rising, falling}) == (Lines{2, 3}), "both edges of a pin take lines 2 and 3");
    expect(lines({rising, other}) == (Lines{0, 2}), "two pins take lines 0 and 2");
    expect(lines({term}) == Lines{3}, "a product-term clock takes line 3");
    expect(lines({complemented}) == Lines{0}, "a complemented product-term clock takes line 0");
    expect(lines({term, term}) == (Lines{0, 3}), "two product-term clocks take lines 0 and 3");
    expect(!lines({term, term, term}), "three product-term clocks do not fit");
    expect(!lines({complemented, complemented}), "two complemented product-term clocks do not fit");
    auto enabled   = rising;
    enabled.enable = 5;
    expect(lines({enabled, term}) == (Lines{2, 0}), "CK3 cannot be a clock and the enable of line 2");
    expect(lines({enabled, falling}) == (Lines{0, 3}), "the edges of lines 2 and 3 share their enable");
    auto fixed  = rising;
    fixed.fixed = 1;
    expect(lines({fixed, other}) == (Lines{1, 2}), "a line that the placement gives stays");
    expect(lines({rising, other, falling, term}) == (Lines{2, 1, 3, 0}), "four clocks take the four lines");
    expect(!lines({rising, other, falling, term, complemented}), "five clocks do not fit");
    // A latch below a register would take line 2 first: the register moves.
    expect(lines({rising}, {{-1}, {0}}, true) == Lines{0}, "a latch below a register rests on line 2");
    expect(lines({rising}, {{0}, {-1}}, true) == Lines{2}, "a latch above a register rests on line 0");
    // The line that a latch rests on has a constant-0 enable: on line 2 that is CK3, the enable of
    // lines 2 and 3. A register whose macrocell comes after the latch stays off these lines.
    expect(lines({enabled}, {{-1}, {0}}, true) == Lines{0}, "a clock enable leaves CK3 to a latch below it");
    expect(lines({enabled}, {{0}, {-1}}, true) == Lines{2}, "a clock enable keeps CK3 before a latch above it");
    expect(lines({enabled, other}, {{0}, {1}, {-1}}, true) == (Lines{0, 2}),
           "a latch above two clock pins rests on line 1");
    expect(lines({enabled, other}, {{0}, {-1}, {1}}, true) == (Lines{2, 1}),
           "a latch between two clock pins rests on line 0 and the later pin takes line 1");
    auto enabled_falling   = falling;
    enabled_falling.enable = 5;
    expect(lines({enabled, enabled_falling}, {{-1}, {0}, {1}}, true) == (Lines{2, 3}),
           "both edges of a pin are set up before the macrocells: a latch below them rests on line 0");
    auto third      = other;
    third.clock_pin = 2;
    expect(!lines({enabled, other, third}, {{-1}, {0}, {1}, {2}}, true), "three clock pins leave no line to a latch");
    // A latch shares line 1 with registers on the falling edge of the first clock pin.
    expect(lines({rising, other, falling, term}, {{0}, {1}, {2}, {3}, {-1}}, true) == (Lines{0, 2, 1, 3}),
           "a latch shares line 1");
    expect(!lines({rising, other, third, term}, {{0}, {1}, {2}, {3}, {-1}}, true), "no line is left for a latch");
    expect(lines({rising, other, third, term}, {{0}, {1}, {2}, {3}, {-1}}, false).has_value(),
           "a latch needs no line on the larger dies");
}

void set_reset()
{
    Mach5SetResetTerm plain, complemented, latch;
    complemented.complemented = true;
    latch.latch_enable        = true;
    using Rows                = std::vector<unsigned>;
    expect(mach5_allocate_set_reset({plain, plain, plain}, false) == (Rows{0, 1, 2}), "three terms");
    expect(!mach5_allocate_set_reset({plain, plain, plain}, true), "no term is left for the other registers");
    expect(mach5_allocate_set_reset({plain, complemented, latch}, false) == (Rows{0, 1, 2}), "each kind in its term");
    expect(mach5_allocate_set_reset({plain, latch}, true) == (Rows{0, 2}), "the latch enable is RI2");
    expect(mach5_allocate_set_reset({plain, complemented}, true) == (Rows{0, 1}), "RI0 cannot be complemented");
    expect(!mach5_allocate_set_reset({complemented, complemented, latch}, false), "two complemented terms and a latch");
    expect(!mach5_allocate_set_reset({latch, latch}, false), "two latch enables");
}
}  // namespace

int main()
{
    clusters();
    clocks();
    set_reset();
    if (failures)
        return 1;
    std::cout << "MACH 5 allocation tests passed\n";
    return 0;
}
