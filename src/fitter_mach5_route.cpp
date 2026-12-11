#include "fitter_mach5_route.hpp"

#include "logic.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace machxl {
namespace {
constexpr unsigned per_segment   = Mach5DeviceLayout::blocks_per_segment;
constexpr unsigned cells         = Mach5DeviceLayout::cells_per_block;
constexpr unsigned array_inputs  = Mach5DeviceLayout::inputs_per_block;
constexpr unsigned segment_lines = Mach5DeviceLayout::segment_lines;

std::string block_name(unsigned block)
{
    return std::to_string(block / per_segment) + char('A' + block % per_segment);
}

// A product as a double of its own. Where a product is added to, a compiler
// may fuse the two operations into one that rounds once; costs would then
// differ in their last bit between machines, and with them the routes.
double rounded(double value)
{
    volatile double stored = value;
    return stored;
}

// The numbers that perturb the costs of a restart: the same everywhere.
class Sequence
{
   public:
    explicit Sequence(unsigned seed) : state_(seed * 2654435761u + 1u)
    {
        if (!state_)
            state_ = 1;
    }
    // In [0, 1).
    double next()
    {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return double(state_ >> 8) / 16777216.0;
    }

   private:
    std::uint32_t state_;
};

struct Source
{
    unsigned segment = 0;
    std::array<unsigned, 3> lines{};
    int local_block      = -1;  // the block whose array input `local_input` reads it Local
    unsigned local_input = 0;
    bool second          = false;
};

struct Read
{
    unsigned block, input;
    int line;  // -1: Local
};
// The way of a signal into another segment.
struct Hop
{
    unsigned segment, long_line;
    unsigned from;  // the line of the home segment that drives the segment-interconnect line
    unsigned line;  // the line that listens
};
struct Route
{
    std::vector<std::pair<unsigned, unsigned>> feeds;  // (source, line)
    std::vector<Read> reads;
    std::vector<Hop> hops;
};

struct Net
{
    unsigned signal = 0;  // in the caller's list
    const std::string* name;
    std::vector<Source> sources;
    unsigned segment = 0;
    std::vector<unsigned> home;                                      // reading blocks of its own segment
    std::vector<std::pair<unsigned, std::vector<unsigned>>> remote;  // (segment, its reading blocks)
    unsigned readers = 0;
    bool routed      = false;
    Route route;
};

// A resource that more than one signal uses.
struct Shared
{
    enum Kind
    {
        Line,
        Long,
        Input
    };
    Kind kind;
    unsigned index;  // 128 * segment + line; segment-interconnect line; 32 * block + array input
};

class Router
{
   public:
    Router(const Mach5DeviceLayout& layout, std::vector<Net>& nets, const std::vector<unsigned>& order, bool local_pads,
           unsigned seed)
        : layout_(layout),
          nets_(nets),
          order_(order),
          local_pads_(local_pads),
          line_users_(std::size_t(layout.segments) * segment_lines),
          long_users_(layout.lines),
          input_users_(std::size_t(layout.blocks()) * array_inputs),
          line_history_(line_users_.size()),
          long_history_(long_users_.size()),
          input_history_(input_users_.size()),
          hear_(std::size_t(per_segment) * segment_lines),
          long_lines_(line_users_.size()),
          block_nets_(layout.blocks())
    {
        for (unsigned block = 0; block < per_segment; ++block)
            for (unsigned input = 0; input < array_inputs; ++input)
                for (unsigned choice = 0; choice < Mach5DeviceLayout::level1_choices; ++choice)
                    hear_[std::size_t(block) * segment_lines + layout.level1_line(block, input, choice)].push_back(
                        input);
        for (unsigned g = 0; g < layout.lines; ++g)
            for (unsigned segment = 0; segment < layout.segments; ++segment)
                for (unsigned choice = 0; choice < Mach5DeviceLayout::level3_choices; ++choice) {
                    const unsigned line = layout.level3_line(segment, g, choice);
                    if (line >= segment_lines)
                        continue;
                    auto& list = long_lines_[std::size_t(segment) * segment_lines + line];
                    if (list.empty() || list.back() != g)
                        list.push_back(g);
                }
        if (seed) {
            // Other costs at the start, so that equal routes are told apart
            // in another way.
            Sequence sequence(seed);
            for (auto& history : line_history_)
                history = rounded(0.3 * sequence.next());
            for (auto& history : input_history_)
                history = rounded(0.3 * sequence.next());
        }
        for (unsigned n = 0; n < nets_.size(); ++n) {
            nets_[n].routed = false;
            nets_[n].route  = {};
            for (const unsigned block : nets_[n].home)
                block_nets_[block].push_back(n);
            for (const auto& remote : nets_[n].remote)
                for (const unsigned block : remote.second)
                    block_nets_[block].push_back(n);
        }
    }

    // True when every signal has a route and no resource is shared.
    bool run(unsigned limit)
    {
        for (iterations = 1; iterations <= limit; ++iterations) {
            for (const unsigned n : order_) {
                auto& net = nets_[n];
                if (net.routed) {
                    if (iterations > 1 && !contested(net))
                        continue;
                    occupy(net, -1);
                }
                net.route  = route(net);
                net.routed = true;
                occupy(net, 1);
            }
            shared = find_shared();
            if (shared.empty())
                return true;
            const bool inputs_only =
                std::all_of(shared.begin(), shared.end(), [](const Shared& use) { return use.kind == Shared::Input; });
            if (inputs_only && match()) {
                matched = true;
                shared.clear();
                return true;
            }
            for (const auto& use : shared) {
                if (use.kind == Shared::Line)
                    line_history_[use.index] += double(line_users_[use.index] - 1);
                else if (use.kind == Shared::Long)
                    long_history_[use.index] += double(long_users_[use.index] - 1);
                else
                    input_history_[use.index] += double(input_users_[use.index] - 1);
            }
            pressure_ = rounded(pressure_ * 1.05);
        }
        iterations = limit;
        return false;
    }

    // The blocks of the shared resources, the most contested first: four
    // for a shared array input of the block, one for a shared line of its
    // segment.
    std::vector<unsigned> blocked_blocks() const
    {
        std::vector<unsigned> weight(layout_.blocks(), 0);
        for (const auto& use : shared) {
            if (use.kind == Shared::Input)
                weight[use.index / array_inputs] += 4;
            else if (use.kind == Shared::Line)
                for (unsigned n = 0; n < Mach5DeviceLayout::blocks_per_segment; ++n)
                    weight[use.index / segment_lines * Mach5DeviceLayout::blocks_per_segment + n] += 1;
        }
        std::vector<unsigned> blocks;
        for (unsigned block = 0; block < weight.size(); ++block)
            if (weight[block])
                blocks.push_back(block);
        std::stable_sort(blocks.begin(), blocks.end(), [&](unsigned a, unsigned b) { return weight[a] > weight[b]; });
        return blocks;
    }

    // The signals of every shared resource, for the message of a failure.
    std::vector<std::string> blocked() const
    {
        std::vector<std::string> result;
        const auto users = [&](Shared::Kind kind, unsigned index) {
            std::vector<const std::string*> names;
            for (const unsigned n : order_) {
                const auto& net = nets_[n];
                bool uses       = false;
                if (kind == Shared::Input) {
                    for (const auto& read : net.route.reads)
                        uses = uses || read.block * array_inputs + read.input == index;
                } else if (kind == Shared::Long) {
                    for (const auto& hop : net.route.hops)
                        uses = uses || hop.long_line == index;
                } else {
                    for (const auto& feed : net.route.feeds)
                        uses = uses || net.segment * segment_lines + feed.second == index;
                    for (const auto& hop : net.route.hops)
                        uses = uses || hop.segment * segment_lines + hop.line == index;
                }
                if (uses)
                    names.push_back(net.name);
            }
            std::sort(names.begin(), names.end(), [](const std::string* a, const std::string* b) { return *a < *b; });
            std::string text;
            for (std::size_t n = 0; n < names.size(); ++n)
                text += (n == 0 ? "" : n + 1 == names.size() ? " and " : ", ") + *names[n];
            return text;
        };
        for (const auto& use : shared) {
            if (use.kind == Shared::Input) {
                const unsigned block = use.index / array_inputs;
                result.push_back("block " + block_name(block) + ", which reads " +
                                 std::to_string(block_nets_[block].size()) + " signals: array input " +
                                 std::to_string(use.index % array_inputs) + " is wanted by " +
                                 users(use.kind, use.index));
            } else if (use.kind == Shared::Line) {
                result.push_back("segment " + std::to_string(use.index / segment_lines) + ": block-interconnect line " +
                                 std::to_string(use.index % segment_lines) + " is wanted by " +
                                 users(use.kind, use.index));
            } else {
                result.push_back("segment-interconnect line " + std::to_string(use.index) + " is wanted by " +
                                 users(use.kind, use.index));
            }
        }
        return result;
    }

    unsigned iterations = 0;
    bool matched        = false;
    std::vector<Shared> shared;

   private:
    // ---- costs -----------------------------------------------------------
    // A resource costs 1 plus its history, times 1 plus the pressure for
    // every signal on it. The signal that is being routed is not on it.
    double cost(double history, unsigned users) const
    {
        return rounded((1.0 + history) * (1.0 + rounded(pressure_ * double(users))));
    }
    double line_cost(unsigned segment, unsigned line) const
    {
        const auto index = std::size_t(segment) * segment_lines + line;
        return cost(line_history_[index], line_users_[index]);
    }
    double long_cost(unsigned g) const { return cost(long_history_[g], long_users_[g]); }
    double input_cost(unsigned block, unsigned input) const
    {
        const auto index = std::size_t(block) * array_inputs + input;
        return cost(input_history_[index], input_users_[index]);
    }
    const std::vector<unsigned>& hear(unsigned block, unsigned line) const
    {
        return hear_[std::size_t(block % per_segment) * segment_lines + line];
    }

    struct Choice
    {
        bool found = false;
        double cost{};
        unsigned input = 0;
        int line       = -1;
    };
    // The cheapest array input of a block for a signal on one of `lines`,
    // or one of the inputs `local` that read it without a line. The first
    // one of equal cost wins, a local one first.
    Choice cheapest_input(unsigned block, const unsigned* lines, std::size_t count,
                          const std::vector<unsigned>* local) const
    {
        Choice best;
        if (local)
            for (const unsigned input : *local) {
                // A Local read wins a tie: it needs no line.
                const double c = rounded(input_cost(block, input) * 0.999);
                if (!best.found || c < best.cost)
                    best = {true, c, input, -1};
            }
        for (std::size_t n = 0; n < count; ++n)
            for (const unsigned input : hear(block, lines[n])) {
                const double c = input_cost(block, input);
                if (!best.found || c < best.cost)
                    best = {true, c, input, int(lines[n])};
            }
        return best;
    }

    // The array inputs that read a source of the signal Local, all in the
    // block of its place.
    std::vector<unsigned> local_inputs(const Net& net, int& block) const
    {
        std::vector<unsigned> inputs;
        block = -1;
        for (const auto& source : net.sources)
            if (source.local_block >= 0 && (!source.second || local_pads_)) {
                block = source.local_block;
                inputs.push_back(source.local_input);
            }
        return inputs;
    }

    // ---- one signal ------------------------------------------------------
    // Where a segment-interconnect line lands in another segment: the line
    // that listens and the array inputs of the reading blocks there.
    struct Landing
    {
        bool found = false;
        double cost{};
        unsigned line = 0;
        std::vector<unsigned> inputs;  // of the reading blocks, in their order
    };
    struct Candidate
    {
        unsigned g = 0;
        double cost{};
        unsigned from = 0;
        std::vector<Landing> landings;  // by remote segment
    };

    // The cheapest complete route of a signal, every choice tried: no line
    // at all, one line of one source, or one line of each of two sources;
    // for the readers of other segments the segment-interconnect lines that
    // these lines reach.
    Route route(const Net& net) const
    {
        int local_block  = -1;
        const auto local = local_inputs(net, local_block);
        using Feeds      = std::vector<std::pair<unsigned, unsigned>>;
        std::vector<Feeds> choices;
        if (net.remote.empty() &&
            std::all_of(net.home.begin(), net.home.end(), [&](unsigned block) { return int(block) == local_block; }))
            choices.push_back({});
        for (unsigned k = 0; k < net.sources.size(); ++k)
            for (const unsigned line : net.sources[k].lines)
                choices.push_back({{k, line}});
        if (net.sources.size() == 2)
            for (const unsigned first : net.sources[0].lines)
                for (const unsigned second : net.sources[1].lines)
                    if (first != second)
                        choices.push_back({{0, first}, {1, second}});

        bool found = false;
        double best_cost{};
        Route best;
        for (const auto& feeds : choices) {
            std::array<unsigned, 2> lines{};
            double total = 0.0;
            for (std::size_t n = 0; n < feeds.size(); ++n) {
                lines[n] = feeds[n].second;
                total += line_cost(net.segment, lines[n]);
            }
            if (feeds.size() == 2)
                total += 0.5;  // a second source is a last resort
            if (found && total >= best_cost)
                continue;
            Route candidate;
            candidate.feeds = feeds;
            bool complete   = true;
            for (const unsigned block : net.home) {
                const auto input =
                    cheapest_input(block, lines.data(), feeds.size(), int(block) == local_block ? &local : nullptr);
                if (!input.found) {
                    complete = false;
                    break;
                }
                total += input.cost;
                candidate.reads.push_back({block, input.input, input.line});
            }
            if (!complete || (found && total >= best_cost))
                continue;
            if (!net.remote.empty()) {
                double far{};
                if (!cross(net, lines.data(), feeds.size(), candidate, far))
                    continue;
                total += far;
            }
            if (!found || total < best_cost) {
                found     = true;
                best_cost = total;
                best      = std::move(candidate);
            }
        }
        if (!found)
            throw LogicError(*net.name + " cannot be routed: no line reaches every block that reads it");
        best.feeds.erase(std::remove_if(best.feeds.begin(), best.feeds.end(),
                                        [&](const std::pair<unsigned, unsigned>& feed) {
                                            return !uses(best, net.segment, feed.second);
                                        }),
                         best.feeds.end());
        return best;
    }

    // Whether a route reads or forwards a line of the home segment.
    static bool uses(const Route& route, unsigned segment, unsigned line)
    {
        for (const auto& read : route.reads)
            if (read.block / per_segment == segment && read.line == int(line))
                return true;
        for (const auto& hop : route.hops)
            if (hop.from == line)
                return true;
        return false;
    }

    // The readers of the other segments, from the fed lines `lines`: adds
    // hops and reads to `route` and gives their cost. One
    // segment-interconnect line serves all segments at first; a further one
    // is added as long as that lowers the cost.
    bool cross(const Net& net, const unsigned* lines, std::size_t count, Route& route, double& total) const
    {
        std::vector<Candidate> candidates;
        for (std::size_t n = 0; n < count; ++n)
            for (const unsigned g : long_lines_[std::size_t(net.segment) * segment_lines + lines[n]]) {
                if (std::any_of(candidates.begin(), candidates.end(),
                                [&](const Candidate& held) { return held.g == g; }))
                    continue;
                Candidate candidate;
                candidate.g    = g;
                candidate.cost = long_cost(g);
                candidate.from = lines[n];
                bool lands     = true;
                for (const auto& remote : net.remote) {
                    Landing landing;
                    for (unsigned choice = 0; choice < Mach5DeviceLayout::level3_choices; ++choice) {
                        const unsigned line = layout_.level3_line(remote.first, g, choice);
                        if (line >= segment_lines)
                            continue;
                        double c = line_cost(remote.first, line);
                        std::vector<unsigned> inputs;
                        bool heard = true;
                        for (const unsigned block : remote.second) {
                            const auto input = cheapest_input(block, &line, 1, nullptr);
                            if (!input.found) {
                                heard = false;
                                break;
                            }
                            c += input.cost;
                            inputs.push_back(input.input);
                        }
                        if (heard && (!landing.found || c < landing.cost)) {
                            landing.found  = true;
                            landing.cost   = c;
                            landing.line   = line;
                            landing.inputs = std::move(inputs);
                        }
                    }
                    lands = lands && landing.found;
                    candidate.landings.push_back(std::move(landing));
                }
                if (lands)
                    candidates.push_back(std::move(candidate));
            }
        if (candidates.empty())
            return false;
        const std::size_t segments = net.remote.size();
        std::vector<std::size_t> chosen(segments, 0);
        bool any = false;
        for (std::size_t c = 0; c < candidates.size(); ++c) {
            double landings = 0.0;
            for (std::size_t s = 0; s < segments; ++s)
                landings += candidates[c].landings[s].cost;
            const double sum = candidates[c].cost + landings;
            if (!any || sum < total) {
                any   = true;
                total = sum;
                chosen.assign(segments, c);
            }
        }
        for (bool improved = segments > 1; improved;) {
            improved = false;
            for (std::size_t c = 0; c < candidates.size() && !improved; ++c) {
                if (std::find(chosen.begin(), chosen.end(), c) != chosen.end())
                    continue;
                auto next = chosen;
                for (std::size_t s = 0; s < segments; ++s)
                    if (candidates[c].landings[s].cost < candidates[next[s]].landings[s].cost)
                        next[s] = c;
                if (std::find(next.begin(), next.end(), c) == next.end())
                    continue;
                // Every segment-interconnect line once, in the order of
                // their numbers.
                auto distinct = next;
                std::sort(distinct.begin(), distinct.end(),
                          [&](std::size_t a, std::size_t b) { return candidates[a].g < candidates[b].g; });
                distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
                double long_lines = 0.0, landings = 0.0;
                for (const auto index : distinct)
                    long_lines += candidates[index].cost;
                for (std::size_t s = 0; s < segments; ++s)
                    landings += candidates[next[s]].landings[s].cost;
                const double sum = long_lines + landings;
                if (sum < total - 1e-9) {
                    total    = sum;
                    chosen   = std::move(next);
                    improved = true;
                }
            }
        }
        for (std::size_t s = 0; s < segments; ++s) {
            const auto& candidate = candidates[chosen[s]];
            const auto& landing   = candidate.landings[s];
            route.hops.push_back({net.remote[s].first, candidate.g, candidate.from, landing.line});
            for (std::size_t n = 0; n < landing.inputs.size(); ++n)
                route.reads.push_back({net.remote[s].second[n], landing.inputs[n], int(landing.line)});
        }
        return true;
    }

    // ---- bookkeeping -----------------------------------------------------
    void occupy(const Net& net, int sign)
    {
        const auto add = [sign](unsigned& users) { users = unsigned(int(users) + sign); };
        for (const auto& feed : net.route.feeds)
            add(line_users_[std::size_t(net.segment) * segment_lines + feed.second]);
        for (const auto& read : net.route.reads)
            add(input_users_[std::size_t(read.block) * array_inputs + read.input]);
        // A segment-interconnect line counts once, however many segments
        // listen to it.
        for (std::size_t n = 0; n < net.route.hops.size(); ++n) {
            const auto& hop = net.route.hops[n];
            add(line_users_[std::size_t(hop.segment) * segment_lines + hop.line]);
            bool counted = false;
            for (std::size_t earlier = 0; earlier < n; ++earlier)
                counted = counted || net.route.hops[earlier].long_line == hop.long_line;
            if (!counted)
                add(long_users_[hop.long_line]);
        }
    }

    bool contested(const Net& net) const
    {
        for (const auto& feed : net.route.feeds)
            if (line_users_[std::size_t(net.segment) * segment_lines + feed.second] > 1)
                return true;
        for (const auto& read : net.route.reads)
            if (input_users_[std::size_t(read.block) * array_inputs + read.input] > 1)
                return true;
        for (const auto& hop : net.route.hops)
            if (long_users_[hop.long_line] > 1 || line_users_[std::size_t(hop.segment) * segment_lines + hop.line] > 1)
                return true;
        return false;
    }

    std::vector<Shared> find_shared() const
    {
        std::vector<Shared> result;
        for (unsigned index = 0; index < line_users_.size(); ++index)
            if (line_users_[index] > 1)
                result.push_back({Shared::Line, index});
        for (unsigned index = 0; index < long_users_.size(); ++index)
            if (long_users_[index] > 1)
                result.push_back({Shared::Long, index});
        for (unsigned index = 0; index < input_users_.size(); ++index)
            if (input_users_[index] > 1)
                result.push_back({Shared::Input, index});
        return result;
    }

    // ---- array inputs by matching ----------------------------------------
    // The array inputs of a block that can read a signal from the lines its
    // route holds: (array input, line or -1 for Local).
    std::vector<std::pair<unsigned, int>> candidates(const Net& net, unsigned block) const
    {
        std::vector<std::pair<unsigned, int>> result;
        std::vector<unsigned> lines;
        if (block / per_segment == net.segment) {
            for (const auto& source : net.sources)
                if (source.local_block == int(block) && (!source.second || local_pads_))
                    result.push_back({source.local_input, -1});
            for (const auto& feed : net.route.feeds)
                lines.push_back(feed.second);
        } else {
            for (const auto& hop : net.route.hops)
                if (hop.segment == block / per_segment)
                    lines.push_back(hop.line);
        }
        for (const unsigned line : lines)
            for (const unsigned input : hear(block, line))
                result.push_back({input, int(line)});
        return result;
    }

    // A maximum matching of the signals of every block to its array inputs,
    // with the lines as they are. When every signal of every block gets an
    // input, the routes take their array inputs from the matching.
    bool match()
    {
        // [block][its signal]: (array input, line)
        std::vector<std::vector<std::pair<unsigned, int>>> got(block_nets_.size());
        for (unsigned block = 0; block < block_nets_.size(); ++block) {
            const auto& nets = block_nets_[block];
            std::vector<std::vector<std::pair<unsigned, int>>> offers;
            for (const unsigned n : nets)
                offers.push_back(candidates(nets_[n], block));
            std::array<int, array_inputs> owner;
            owner.fill(-1);
            got[block].assign(nets.size(), {0, -1});
            // The signals with the fewest candidates first.
            std::vector<unsigned> order(nets.size());
            for (unsigned k = 0; k < order.size(); ++k)
                order[k] = k;
            std::stable_sort(order.begin(), order.end(),
                             [&](unsigned a, unsigned b) { return offers[a].size() < offers[b].size(); });
            for (const unsigned k : order) {
                std::array<bool, array_inputs> seen{};
                if (!augment(k, offers, owner, got[block], seen))
                    return false;
            }
        }
        for (auto& net : nets_) {
            occupy(net, -1);
            net.route.reads.clear();
        }
        for (unsigned block = 0; block < block_nets_.size(); ++block)
            for (std::size_t k = 0; k < block_nets_[block].size(); ++k)
                nets_[block_nets_[block][k]].route.reads.push_back({block, got[block][k].first, got[block][k].second});
        for (auto& net : nets_) {
            auto& route = net.route;
            route.feeds.erase(std::remove_if(route.feeds.begin(), route.feeds.end(),
                                             [&](const std::pair<unsigned, unsigned>& feed) {
                                                 return !uses(route, net.segment, feed.second);
                                             }),
                              route.feeds.end());
            occupy(net, 1);
        }
        return true;
    }

    static bool augment(unsigned k, const std::vector<std::vector<std::pair<unsigned, int>>>& offers,
                        std::array<int, array_inputs>& owner, std::vector<std::pair<unsigned, int>>& got,
                        std::array<bool, array_inputs>& seen)
    {
        for (const auto& offer : offers[k]) {
            if (seen[offer.first])
                continue;
            seen[offer.first] = true;
            if (owner[offer.first] < 0 || augment(unsigned(owner[offer.first]), offers, owner, got, seen)) {
                owner[offer.first] = int(k);
                got[k]             = offer;
                return true;
            }
        }
        return false;
    }

    const Mach5DeviceLayout& layout_;
    std::vector<Net>& nets_;
    const std::vector<unsigned>& order_;
    bool local_pads_;
    double pressure_ = 0.2;
    // Signals on, and history of, every line [128 * segment + line], every
    // segment-interconnect line and every array input [32 * block + input].
    std::vector<unsigned> line_users_, long_users_, input_users_;
    std::vector<double> line_history_, long_history_, input_history_;
    // [128 * block of the segment + line]: the array inputs that offer the line.
    std::vector<std::vector<unsigned>> hear_;
    // [128 * segment + line]: the segment-interconnect lines the line connects to.
    std::vector<std::vector<unsigned>> long_lines_;
    std::vector<std::vector<unsigned>> block_nets_;  // the signals each block reads
};

std::string plural(std::size_t count, const std::string& what)
{
    return std::to_string(count) + " " + what + (count == 1 ? "" : "s");
}

// What no routing can satisfy: more signals than a block has array inputs,
// a segment has lines or the device has segment-interconnect lines.
void check_capacity(const Mach5DeviceLayout& layout, const std::vector<Net>& nets)
{
    std::vector<std::vector<const std::string*>> read(layout.blocks());
    std::vector<unsigned> lines(layout.segments);
    unsigned crossing = 0;
    for (const auto& net : nets) {
        int local_block = -1;
        for (const auto& source : net.sources)
            if (source.local_block >= 0)
                local_block = source.local_block;
        bool line = !net.remote.empty();
        for (const unsigned block : net.home) {
            read[block].push_back(net.name);
            line = line || int(block) != local_block;
        }
        lines[net.segment] += line;
        for (const auto& remote : net.remote) {
            ++lines[remote.first];
            for (const unsigned block : remote.second)
                read[block].push_back(net.name);
        }
        crossing += !net.remote.empty();
    }
    for (unsigned block = 0; block < layout.blocks(); ++block)
        if (read[block].size() > array_inputs) {
            std::sort(read[block].begin(), read[block].end(),
                      [](const std::string* a, const std::string* b) { return *a < *b; });
            std::string names;
            for (const auto* name : read[block])
                names += " " + *name;
            throw Mach5RouteError("block " + block_name(block) + " reads " + plural(read[block].size(), "signal") +
                                      ", and a block has " + std::to_string(array_inputs) + " array inputs:" + names,
                                  {});
        }
    for (unsigned segment = 0; segment < layout.segments; ++segment)
        if (lines[segment] > segment_lines)
            throw Mach5RouteError(
                "segment " + std::to_string(segment) + " needs " + plural(lines[segment], "block-interconnect line") +
                    " for its own signals and for the signals it reads from other segments, and a segment has " +
                    std::to_string(segment_lines),
                {});
    if (crossing > layout.lines)
        throw Mach5RouteError(plural(crossing, "signal") + " are read outside their own segment, and " + layout.device +
                                  " has " + std::to_string(layout.lines) + " segment-interconnect lines",
                              {});
}

std::vector<Net> make_nets(const Mach5DeviceLayout& layout, const std::vector<Mach5RouteSignal>& signals)
{
    std::vector<Net> nets;
    for (unsigned index = 0; index < signals.size(); ++index) {
        const auto& signal = signals[index];
        if (signal.readers.empty())
            continue;
        Net net;
        net.signal = index;
        net.name   = &signal.name;
        if (signal.sources.empty() || signal.sources.size() > 2)
            throw LogicError(signal.name + " is read but has no place to be read from");
        for (const auto& given : signal.sources) {
            Source source;
            source.second = given.second;
            if (given.kind == Mach5RouteSource::Kind::Clock) {
                if (given.index >= 4)
                    throw LogicError(signal.name + ": no such clock pin");
                source.segment = layout.clock_segments[given.index];
                for (unsigned n = 0; n < Mach5DeviceLayout::clock_choices; ++n)
                    source.lines[n] = layout.clock_line(given.index, n);
            } else {
                if (given.block >= layout.blocks() || given.index >= cells)
                    throw LogicError(signal.name + ": no such macrocell or pad");
                const unsigned element = given.index + (given.kind == Mach5RouteSource::Kind::Pad ? cells : 0);
                source.segment         = given.block / per_segment;
                for (unsigned n = 0; n < Mach5DeviceLayout::level2_choices; ++n)
                    source.lines[n] = layout.level2_line(given.block, element, n);
                source.local_block = int(given.block);
                source.local_input = element;
            }
            if (!net.sources.empty() && (source.segment != net.sources.front().segment ||
                                         source.local_block != net.sources.front().local_block))
                throw LogicError(signal.name +
                                 ": the two sources of a signal are the macrocell and the pad of one place");
            net.sources.push_back(source);
        }
        net.segment  = net.sources.front().segment;
        auto readers = signal.readers;
        std::sort(readers.begin(), readers.end());
        readers.erase(std::unique(readers.begin(), readers.end()), readers.end());
        for (const unsigned block : readers) {
            if (block >= layout.blocks())
                throw LogicError(signal.name + ": no such block");
            const unsigned segment = block / per_segment;
            if (segment == net.segment) {
                net.home.push_back(block);
            } else {
                if (net.remote.empty() || net.remote.back().first != segment)
                    net.remote.push_back({segment, {}});
                net.remote.back().second.push_back(block);
            }
        }
        net.readers = unsigned(readers.size());
        nets.push_back(std::move(net));
    }
    return nets;
}

Mach5Routing collect(const std::vector<Net>& nets)
{
    Mach5Routing routing;
    for (const auto& net : nets) {
        for (const auto& feed : net.route.feeds)
            routing.feeds.push_back({net.signal, feed.first, net.segment, feed.second});
        for (std::size_t n = 0; n < net.route.hops.size(); ++n) {
            const auto& hop = net.route.hops[n];
            routing.listens.push_back({net.signal, hop.segment, hop.line, hop.long_line});
            bool driven = false;
            for (std::size_t earlier = 0; earlier < n; ++earlier)
                driven = driven || net.route.hops[earlier].long_line == hop.long_line;
            if (!driven)
                routing.drives.push_back({net.signal, hop.long_line, net.segment, hop.from});
        }
        for (const auto& read : net.route.reads)
            routing.inputs.push_back({net.signal, read.block, read.input, read.line});
    }
    using Feed   = Mach5Routing::Feed;
    using Drive  = Mach5Routing::Drive;
    using Listen = Mach5Routing::Listen;
    using Input  = Mach5Routing::Input;
    std::sort(routing.feeds.begin(), routing.feeds.end(), [](const Feed& a, const Feed& b) {
        return std::make_pair(a.segment, a.line) < std::make_pair(b.segment, b.line);
    });
    std::sort(routing.drives.begin(), routing.drives.end(),
              [](const Drive& a, const Drive& b) { return a.long_line < b.long_line; });
    std::sort(routing.listens.begin(), routing.listens.end(), [](const Listen& a, const Listen& b) {
        return std::make_pair(a.segment, a.line) < std::make_pair(b.segment, b.line);
    });
    std::sort(routing.inputs.begin(), routing.inputs.end(), [](const Input& a, const Input& b) {
        return std::make_pair(a.block, a.input) < std::make_pair(b.block, b.input);
    });
    return routing;
}
}  // namespace

Mach5Routing route_mach5(const Mach5DeviceLayout& layout, const std::vector<Mach5RouteSignal>& signals,
                         const Mach5RouteLimits& limits)
{
    auto nets = make_nets(layout, signals);
    check_capacity(layout, nets);
    // The signals with the most readers first, then by name.
    std::vector<unsigned> order(nets.size());
    for (unsigned n = 0; n < order.size(); ++n)
        order[n] = n;
    std::sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
        if (nets[a].readers != nets[b].readers)
            return nets[a].readers > nets[b].readers;
        if (*nets[a].name != *nets[b].name)
            return *nets[a].name < *nets[b].name;
        return a < b;
    });
    unsigned starts = 0;
    std::vector<std::string> blocked;
    std::vector<unsigned> blocks;
    bool failed = false;
    // Without a second-source pad the second rule for Local reads is the
    // first one.
    const bool second = std::any_of(signals.begin(), signals.end(), [](const Mach5RouteSignal& signal) {
        return std::any_of(signal.sources.begin(), signal.sources.end(),
                           [](const Mach5RouteSource& source) { return source.second; });
    });
    for (const bool local_pads : {false, true})
        for (unsigned seed = 0; seed < std::max(limits.starts, 1u) && (second || !local_pads); ++seed) {
            Router router(layout, nets, order, local_pads, seed);
            ++starts;
            if (router.run(std::max(limits.iterations, 1u))) {
                auto routing       = collect(nets);
                routing.signals    = unsigned(nets.size());
                routing.starts     = starts;
                routing.iterations = router.iterations;
                routing.matched    = router.matched;
                routing.local_pads = local_pads;
                return routing;
            }
            // The attempt that came closest tells what is in the way.
            auto left = router.blocked();
            if (!failed || left.size() < blocked.size()) {
                blocked = std::move(left);
                blocks  = router.blocked_blocks();
            }
            failed = true;
        }
    constexpr std::size_t shown = 8;
    std::string message         = "the design cannot be routed: ";
    for (std::size_t n = 0; n < blocked.size() && n < shown; ++n)
        message += (n ? "; " : "") + blocked[n];
    if (blocked.size() > shown)
        message += "; and " + plural(blocked.size() - shown, "more shared resource");
    throw Mach5RouteError(message + " (" + plural(starts, "attempt") + " of " +
                              plural(std::max(limits.iterations, 1u), "iteration") +
                              "). Move a signal out of a named block or segment.",
                          std::move(blocks));
}

}  // namespace machxl
