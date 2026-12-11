#include "fitter_mach5_alloc.hpp"

#include "device_mach5.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <set>
#include <utility>

namespace machxl {
namespace {
constexpr unsigned cells = 16;

// The exact search for the clusters of a block. Clusters are visited in
// order; each goes to a macrocell that reaches it and still needs terms,
// the one whose reach ends first tried first, or to none.
class ClusterSearch
{
   public:
    explicit ClusterSearch(const Mach5ClusterDemand& demand) : demand_(demand)
    {
        for (unsigned cell = 0; cell < cells; ++cell)
            if (demand.terms[cell])
                needy_.push_back(cell);
        std::stable_sort(needy_.begin(), needy_.end(), [](unsigned a, unsigned b) {
            return mach5_steering_clusters(a).last < mach5_steering_clusters(b).last;
        });
    }

    bool run(Mach5ClusterChoice& choice)
    {
        State state;
        for (const unsigned cell : needy_) {
            state.left.push_back(std::uint8_t(std::min(demand_.terms[cell], 255u)));
            state.budget.push_back(std::uint8_t(mach5_clusters_per_macrocell));
        }
        choice.owner.fill(-1);
        const bool found = visit(0, state, choice);
        choice.steps     = steps_;
        return found;
    }

   private:
    struct State
    {
        std::vector<std::uint8_t> left, budget;
    };

    unsigned capacity(unsigned cluster) const { return demand_.exclusive[cluster] ? 3 : 4; }

    bool visit(unsigned cluster, State& state, Mach5ClusterChoice& choice)
    {
        ++steps_;
        if (std::all_of(state.left.begin(), state.left.end(), [](std::uint8_t left) { return left == 0; }))
            return true;
        if (cluster == cells)
            return false;
        // A macrocell that the clusters still to come can no longer serve.
        for (std::size_t n = 0; n < needy_.size(); ++n) {
            if (!state.left[n])
                continue;
            const auto reach = mach5_steering_clusters(needy_[n]);
            std::vector<unsigned> open;
            for (unsigned c = std::max(cluster, reach.first); c <= reach.last; ++c)
                open.push_back(capacity(c));
            std::sort(open.begin(), open.end(), std::greater<unsigned>());
            unsigned total = 0;
            for (std::size_t i = 0; i < open.size() && i < state.budget[n]; ++i)
                total += open[i];
            if (total < state.left[n])
                return false;
        }
        std::vector<std::uint8_t> key{std::uint8_t(cluster)};
        key.insert(key.end(), state.left.begin(), state.left.end());
        key.insert(key.end(), state.budget.begin(), state.budget.end());
        if (!failed_.insert(std::move(key)).second)
            return false;
        for (std::size_t n = 0; n < needy_.size(); ++n) {
            const auto reach = mach5_steering_clusters(needy_[n]);
            if (!state.left[n] || !state.budget[n] || cluster < reach.first || cluster > reach.last)
                continue;
            State next   = state;
            next.left[n] = std::uint8_t(state.left[n] > capacity(cluster) ? state.left[n] - capacity(cluster) : 0);
            --next.budget[n];
            choice.owner[cluster] = int(needy_[n]);
            if (visit(cluster + 1, next, choice))
                return true;
        }
        choice.owner[cluster] = -1;
        return visit(cluster + 1, state, choice);
    }

    const Mach5ClusterDemand& demand_;
    std::vector<unsigned> needy_;  // macrocells with terms, earliest end of reach first
    std::set<std::vector<std::uint8_t>> failed_;
    unsigned long steps_ = 0;
};
}  // namespace

std::optional<Mach5ClusterChoice> mach5_allocate_clusters(const Mach5ClusterDemand& demand, unsigned& short_cell)
{
    const auto capacity = [&](unsigned cluster) { return demand.exclusive[cluster] ? 3 : 4; };
    Mach5ClusterChoice choice;
    choice.owner.fill(-1);
    std::array<int, cells> left{};
    std::array<unsigned, cells> taken{};
    std::vector<unsigned> needy;
    for (unsigned cell = 0; cell < cells; ++cell) {
        if (!demand.terms[cell])
            continue;
        needy.push_back(cell);
        choice.owner[cell] = int(cell);
        left[cell]         = int(demand.terms[cell]) - capacity(cell);
        taken[cell]        = 1;
    }
    std::stable_sort(needy.begin(), needy.end(), [](unsigned a, unsigned b) {
        return mach5_steering_clusters(a).last < mach5_steering_clusters(b).last;
    });
    bool served = true;
    short_cell  = 0;
    for (const unsigned cell : needy) {
        const auto reach = mach5_steering_clusters(cell);
        while (left[cell] > 0) {
            int nearest = -1;
            for (unsigned c = reach.first; c <= reach.last && taken[cell] < mach5_clusters_per_macrocell; ++c) {
                if (choice.owner[c] >= 0 || demand.terms[c])
                    continue;
                if (nearest < 0 || std::abs(int(c) - int(cell)) < std::abs(nearest - int(cell)))
                    nearest = int(c);
            }
            if (nearest < 0)
                break;
            choice.owner[std::size_t(nearest)] = int(cell);
            left[cell] -= capacity(unsigned(nearest));
            ++taken[cell];
        }
        if (left[cell] > 0 && served) {
            served     = false;
            short_cell = cell;
        }
    }
    if (served)
        return choice;
    ClusterSearch search(demand);
    if (!search.run(choice))
        return std::nullopt;
    return choice;
}

namespace {
// Whether every latch finds a clock line to rest on, and no register comes
// to a line afterwards that a latch rests on. The lines are given out in
// this order: product terms first, then the registers on clock pins and the
// latches by macrocell.
bool latches_find_lines(const std::vector<Mach5ClockClass>& classes, const std::vector<unsigned>& lines,
                        const std::vector<Mach5ClockUser>& users)
{
    std::array<int, 4> at{-1, -1, -1, -1};
    for (std::size_t n = 0; n < classes.size(); ++n)
        at[lines[n]] = int(n);
    const bool term0 = at[0] >= 0 && !classes[std::size_t(at[0])].pin;
    const bool term3 = at[3] >= 0 && !classes[std::size_t(at[3])].pin;
    std::array<bool, 4> used{term0, false, false, term3};
    if (at[2] >= 0 && at[3] >= 0 && !term3)
        used[2] = used[3] = true;
    // A latch shares line 1 with registers on the falling edge of the
    // first clock pin.
    const bool shares1 =
        at[1] >= 0 && !classes[std::size_t(at[1])].rising && classes[std::size_t(at[1])].clock_pin == 0;
    std::array<bool, 4> rest{};
    for (const auto& user : users) {
        if (user.clock_class >= 0) {
            const auto& taken   = classes[std::size_t(user.clock_class)];
            const unsigned line = lines[std::size_t(user.clock_class)];
            if (!taken.pin)
                continue;
            if (rest[line] || (line == 3 && rest[2]))
                return false;
            used[line] = true;
            if (line == 3)
                used[2] = true;
            continue;
        }
        if (rest[2] || rest[0] || rest[1] || (used[1] && shares1))
            continue;
        if (!used[2] && !term3) {
            if (at[2] >= 0 || at[3] >= 0)
                return false;
            rest[2] = used[2] = true;
        } else if (!used[0]) {
            if (at[0] >= 0)
                return false;
            rest[0] = used[0] = true;
        } else if (!used[1]) {
            if (at[1] >= 0)
                return false;
            rest[1] = used[1] = true;
        } else {
            return false;
        }
    }
    return true;
}
}  // namespace

std::optional<std::vector<unsigned>> mach5_allocate_clock_lines(const std::vector<Mach5ClockClass>& classes,
                                                                const std::vector<Mach5ClockUser>& users,
                                                                bool latches_rest)
{
    // Lines that the placement gives are checked where its records are
    // read, not here.
    if (std::all_of(classes.begin(), classes.end(), [](const Mach5ClockClass& taken) { return taken.fixed >= 0; })) {
        std::vector<unsigned> lines;
        for (const auto& taken : classes)
            lines.push_back(unsigned(taken.fixed));
        return lines;
    }
    if (classes.size() > 4)
        return std::nullopt;
    const auto cost = [](const Mach5ClockClass& taken, unsigned line) -> int {
        if (taken.fixed >= 0)
            return unsigned(taken.fixed) == line ? 0 : -1;
        if (!taken.pin)
            return line == 3 && taken.rising ? 0 : line == 0 ? 1 : -1;
        if (line == 2)
            return taken.rising ? 0 : -1;
        if (line == 3)
            return taken.rising ? -1 : 0;
        return line == 0 ? 2 : 3;
    };
    std::array<unsigned, 4> order{0, 1, 2, 3};
    std::optional<std::vector<unsigned>> best;
    int best_cost = 0;
    // Every way to give the classes different lines, in ascending order of
    // the lines of the first class, then the second, and so on.
    do {
        std::vector<unsigned> lines(order.begin(), order.begin() + std::ptrdiff_t(classes.size()));
        int total  = 0;
        bool legal = true;
        std::array<const Mach5ClockClass*, 4> at{};
        for (std::size_t n = 0; n < classes.size() && legal; ++n) {
            const int one = cost(classes[n], lines[n]);
            legal         = one >= 0;
            total += one;
            at[lines[n]] = &classes[n];
        }
        if (legal && at[2] && at[3] && (at[2]->fixed < 0 || at[3]->fixed < 0)) {
            // Line 3 as a term leaves line 2 without a clock enable; as a
            // clock pin it is the other edge of the pin of line 2, with the
            // same enable.
            legal =
                at[3]->pin ? at[2]->clock_pin == at[3]->clock_pin && at[2]->enable == at[3]->enable : at[2]->enable < 0;
        }
        if (legal && latches_rest)
            legal = latches_find_lines(classes, lines, users);
        if (legal && (!best || total < best_cost)) {
            best      = lines;
            best_cost = total;
        }
        // Skip the orders that differ only in lines no class takes.
        std::reverse(order.begin() + std::ptrdiff_t(classes.size()), order.end());
    } while (std::next_permutation(order.begin(), order.end()));
    return best;
}

std::optional<std::vector<unsigned>> mach5_allocate_set_reset(const std::vector<Mach5SetResetTerm>& terms, bool idle)
{
    std::vector<unsigned> rows(terms.size(), 0);
    std::array<bool, 3> held{};
    const auto take = [&](std::size_t n, unsigned first) {
        for (unsigned row = first; row < 3; ++row)
            if (!held[row]) {
                held[row] = true;
                rows[n]   = row;
                return true;
            }
        return false;
    };
    // The latch enable, then the complemented terms, then the others.
    for (unsigned first : {2u, 1u, 0u})
        for (std::size_t n = 0; n < terms.size(); ++n) {
            const unsigned lowest = terms[n].latch_enable ? 2 : terms[n].complemented ? 1 : 0;
            if (lowest == first && !take(n, first))
                return std::nullopt;
        }
    if (idle && held[0] && held[1] && held[2])
        return std::nullopt;
    return rows;
}
}  // namespace machxl
