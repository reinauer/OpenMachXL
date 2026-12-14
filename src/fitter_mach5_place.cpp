#include "fitter_mach5_place.hpp"

#include "logic.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace machxl {
namespace {
constexpr unsigned cells         = Mach5DeviceLayout::cells_per_block;
constexpr unsigned per_segment   = Mach5DeviceLayout::blocks_per_segment;
constexpr unsigned block_inputs  = Mach5DeviceLayout::inputs_per_block;
constexpr unsigned segment_lines = Mach5DeviceLayout::segment_lines;
// The signals a block is grown to, in the order they are tried, and the
// orders of growth for each.
constexpr std::array<unsigned, 4> targets{30, 32, 26, 22};
constexpr unsigned variants = 4;
// The best candidates of a block that are put to the block test.
constexpr std::size_t tried = 6;

std::string block_name(unsigned block)
{
    return std::to_string(block / per_segment) + char('A' + block % per_segment);
}

std::string plural(std::size_t count, const std::string& what)
{
    return std::to_string(count) + " " + what + (count == 1 ? "" : "s");
}

const char* limit_name(Mach5BlockLimit limit)
{
    switch (limit) {
    case Mach5BlockLimit::Inputs:
        return "block inputs";
    case Mach5BlockLimit::Cells:
        return "macrocells";
    case Mach5BlockLimit::Pins:
        return "pins";
    case Mach5BlockLimit::Clusters:
        return "clusters";
    case Mach5BlockLimit::ControlTerms:
        return "control terms";
    case Mach5BlockLimit::ClockLines:
        return "clock lines";
    case Mach5BlockLimit::None:
        break;
    }
    return "nothing";
}

// A set of signals.
class Bits
{
   public:
    Bits() = default;
    explicit Bits(std::size_t size) : words_((size + 63) / 64) {}
    void set(unsigned n) { words_[n / 64] |= std::uint64_t(1) << (n % 64); }
    bool test(unsigned n) const { return (words_[n / 64] >> (n % 64)) & 1; }
    void add(const Bits& other)
    {
        for (std::size_t i = 0; i < words_.size(); ++i)
            words_[i] |= other.words_[i];
    }
    bool any() const
    {
        return std::any_of(words_.begin(), words_.end(), [](std::uint64_t word) { return word != 0; });
    }
    unsigned count() const
    {
        unsigned total = 0;
        for (const auto word : words_)
            total += ones(word);
        return total;
    }
    // Members of the union and of the intersection with another set.
    unsigned count_with(const Bits& other) const
    {
        unsigned total = 0;
        for (std::size_t i = 0; i < words_.size(); ++i)
            total += ones(words_[i] | other.words_[i]);
        return total;
    }
    unsigned count_common(const Bits& other) const
    {
        unsigned total = 0;
        for (std::size_t i = 0; i < words_.size(); ++i)
            total += ones(words_[i] & other.words_[i]);
        return total;
    }

   private:
    static unsigned ones(std::uint64_t word)
    {
        word = word - ((word >> 1) & 0x5555555555555555ull);
        word = (word & 0x3333333333333333ull) + ((word >> 2) & 0x3333333333333333ull);
        return unsigned((((word + (word >> 4)) & 0x0f0f0f0f0f0f0f0full) * 0x0101010101010101ull) >> 56);
    }
    std::vector<std::uint64_t> words_;
};

// Place `index` of `count` items spread evenly over `room` places. The
// quotient is a double of its own before the product is taken and the
// product one before it is cut off, so the place is the same everywhere.
std::size_t spread(std::size_t index, std::size_t count, std::size_t room)
{
    volatile double step     = double(room) / double(count);
    volatile double position = double(index) * step;
    return std::size_t(position);
}

// Why a design, or one attempt at it, has no placement.
struct Unplaced
{
    enum Kind
    {
        None,
        FanIn,
        Fixed,
        Blocks,
        Block,
        SegmentLines,
        Pins
    };
    Kind kind = None;
    std::string text;
    std::size_t left = 0;  // Blocks: functions without a block
};
}  // namespace

class Mach5Placer::State
{
   public:
    State(const Mach5DeviceLayout& layout, std::vector<Mach5PlaceSignal> signals, Mach5BlockTest test,
          const Mach5PlaceLimits& limits)
        : layout_(layout), signals_(std::move(signals)), test_(std::move(test)), limits_(limits)
    {
        read_design();
    }

    std::optional<Mach5Placement> next()
    {
        for (;;) {
            if (queued_ < queue_.size()) {
                current_     = std::move(queue_[queued_++]);
                has_current_ = true;
                relieved_    = 0;
                return placement(current_);
            }
            has_current_ = false;
            if (stopped_ || next_target_ == targets.size()) {
                stopped_ = true;
                describe_failure();
                return std::nullopt;
            }
            const unsigned target = targets[next_target_++];
            queue_.clear();
            queued_ = 0;
            for (unsigned variant = 0; variant < variants && !stopped_; ++variant) {
                Partition partition;
                partition.target  = target;
                partition.variant = variant;
                try {
                    place(partition);
                } catch (const Unplaced& why) {
                    if (why.kind == Unplaced::Blocks) {
                        if (blocks_.kind == Unplaced::None || why.left < blocks_.left)
                            blocks_ = why;
                    } else if (why.kind == Unplaced::Block) {
                        block_ = why;
                    } else {
                        // No other order or size changes that.
                        other_   = why;
                        stopped_ = true;
                        queue_.clear();
                    }
                    continue;
                }
                if (partition.crossing > layout_.lines || partition.segment_reads > segment_lines) {
                    lines_.kind = Unplaced::SegmentLines;
                    lines_.text = plural(partition.crossing, "signal") + " between the segments for " +
                                  plural(layout_.lines, "segment-interconnect line") + ", " +
                                  plural(partition.segment_reads, "signal") + " read in one segment for " +
                                  std::to_string(segment_lines) + " lines (blocks grown to " +
                                  plural(target, "signal") + ")";
                    continue;
                }
                queue_.push_back(std::move(partition));
            }
            std::stable_sort(queue_.begin(), queue_.end(), [](const Partition& a, const Partition& b) {
                return std::make_pair(a.crossing, a.variant) < std::make_pair(b.crossing, b.variant);
            });
        }
    }

    std::optional<Mach5Placement> relieve(const std::vector<unsigned>& blocks)
    {
        if (!has_current_ || relieved_ >= limits_.reliefs)
            return std::nullopt;
        for (const unsigned block : blocks) {
            if (block >= layout_.blocks() || !relieve(current_, block))
                continue;
            try {
                finish(current_);
            } catch (const Unplaced& why) {
                other_       = why;
                has_current_ = false;
                return std::nullopt;
            }
            ++relieved_;
            const auto counts      = crossing(current_);
            current_.crossing      = counts.first;
            current_.segment_reads = counts.second;
            return placement(current_);
        }
        return std::nullopt;
    }

    std::string failure_;
    unsigned long block_tests_ = 0;

   private:
    // ---- the design ------------------------------------------------------
    struct Arrangement
    {
        bool fits = false;
        std::array<int, cells> signal_of{};  // the signal in each macrocell, -1 for none
        Mach5BlockLimit limit = Mach5BlockLimit::None;
    };

    // One placement: the functions of each block, in the order they came.
    struct Partition
    {
        unsigned target = 0, variant = 0;
        std::vector<std::vector<unsigned>> members;
        std::vector<unsigned> cap;  // the signals each block may read; lowered when the router is short
        unsigned work = 0;          // block tests that the repair may still spend on exchanges
        std::vector<int> cell;      // by signal: 16 * block + macrocell of its logic
        std::vector<int> pad;       // by signal: 16 * block + pad of an input
        unsigned crossing = 0, segment_reads = 0, moves = 0;
    };

    [[noreturn]] void refuse(const std::string& text) const { throw LogicError(text); }

    void read_design()
    {
        const auto count = signals_.size();
        // Names in the order of their bytes: the last word in every tie.
        std::vector<unsigned> by_name(count);
        for (unsigned s = 0; s < count; ++s)
            by_name[s] = s;
        std::stable_sort(by_name.begin(), by_name.end(),
                         [&](unsigned a, unsigned b) { return signals_[a].name < signals_[b].name; });
        rank_.assign(count, 0);
        for (unsigned n = 0; n < count; ++n)
            rank_[by_name[n]] = n;

        bonded_.assign(layout_.blocks(), {});
        for (unsigned block = 0; block < layout_.blocks(); ++block)
            for (unsigned cell = 0; cell < cells; ++cell)
                if (layout_.pad_pin(block, cell))
                    bonded_[block].push_back(cell);

        fixed_cell_.assign(count, -1);
        fixed_pad_.assign(count, -1);
        clock_of_.assign(count, -1);
        input_pad_.assign(std::size_t(layout_.blocks()) * cells, false);
        std::vector<int> cell_owner(std::size_t(layout_.blocks()) * cells, -1), pin_owner(layout_.pins + 1, -1);
        const auto claim = [&](std::vector<int>& owners, std::size_t place, unsigned s, const std::string& what) {
            if (owners[place] >= 0)
                refuse(signals_[std::size_t(owners[place])].name + " and " + signals_[s].name + " are fixed on " +
                       what);
            owners[place] = int(s);
        };
        for (unsigned s = 0; s < count; ++s) {
            const auto& signal = signals_[s];
            for (const auto* reads : {&signal.reads, &signal.clock_reads})
                for (const unsigned read : *reads)
                    if (read >= count)
                        refuse(signal.name + " reads a signal that the design does not have");
            if (signal.logic)
                functions_.push_back(s);
            else if (signal.pin)
                inputs_.push_back(s);
            if (signal.fixed_cell >= 0) {
                if (signal.pin || !signal.logic)
                    refuse(signal.name + " is no buried function and can have no fixed macrocell");
                if (unsigned(signal.fixed_cell) >= layout_.macrocells)
                    refuse(signal.name + " is fixed on a macrocell that " + layout_.device + " does not have");
                claim(cell_owner, std::size_t(signal.fixed_cell), s, "one macrocell");
                fixed_cell_[s] = signal.fixed_cell;
            }
            if (!signal.fixed_pin)
                continue;
            if (!signal.pin)
                refuse(signal.name + " is a node and can have no fixed pin");
            const auto pin = signal.fixed_pin <= layout_.pins ? layout_.pin(signal.fixed_pin) : Mach5Pin{};
            if (pin.kind == Mach5PinKind::Clock) {
                if (signal.logic)
                    refuse(signal.name + " has logic and cannot be on a clock pin");
                claim(pin_owner, signal.fixed_pin, s, "one pin");
                clock_of_[s]              = int(pin.clock);
                clock_signals_[pin.clock] = int(s);
            } else if (pin.kind == Mach5PinKind::Io) {
                claim(pin_owner, signal.fixed_pin, s, "one pin");
                const auto place = std::size_t(pin.block) * cells + pin.pad;
                if (signal.logic) {
                    claim(cell_owner, place, s, "one macrocell");
                    fixed_cell_[s] = int(place);
                } else {
                    fixed_pad_[s]     = int(place);
                    input_pad_[place] = true;
                }
            } else {
                refuse(signal.name + " is fixed on pin " + std::to_string(signal.fixed_pin) + ", which is no I/O or " +
                       "clock pin of " + layout_.device);
            }
        }
        // The clock pins go to the input signals that clock registers by
        // one literal, the one with the most registers first. An input that
        // is fixed on an I/O pin stays there.
        std::vector<unsigned> clocked(count, 0);
        for (const unsigned f : functions_) {
            const auto& signal = signals_[f];
            if (signal.clock_literal && signal.clock_reads.size() == 1) {
                const auto& clock = signals_[signal.clock_reads.front()];
                if (clock.pin && !clock.logic)
                    ++clocked[signal.clock_reads.front()];
            }
        }
        std::vector<unsigned> candidates;
        for (unsigned s = 0; s < count; ++s)
            if (clocked[s] && !signals_[s].fixed_pin)
                candidates.push_back(s);
        std::sort(candidates.begin(), candidates.end(), [&](unsigned a, unsigned b) {
            return clocked[a] != clocked[b] ? clocked[a] > clocked[b] : rank_[a] < rank_[b];
        });
        for (const unsigned s : candidates) {
            const auto free = std::find(clock_signals_.begin(), clock_signals_.end(), -1);
            if (free == clock_signals_.end())
                break;
            *free        = int(s);
            clock_of_[s] = int(free - clock_signals_.begin());
        }
        // What every function reads through product terms: its clock too,
        // unless a clock pin brings it.
        reads_.assign(count, Bits(count));
        width_.assign(count, 0);
        for (const unsigned f : functions_) {
            const auto& signal = signals_[f];
            for (const unsigned read : signal.reads)
                reads_[f].set(read);
            const bool on_pin =
                signal.clock_literal && signal.clock_reads.size() == 1 && clock_of_[signal.clock_reads.front()] >= 0;
            if (!on_pin)
                for (const unsigned read : signal.clock_reads)
                    reads_[f].set(read);
            width_[f] = reads_[f].count();
        }
    }

    bool output(unsigned s) const { return signals_[s].pin && signals_[s].logic; }
    unsigned clusters(unsigned s) const { return (signals_[s].terms + 3) / 4; }

    Bits fan_in(const std::vector<unsigned>& members) const
    {
        Bits result(signals_.size());
        for (const unsigned s : members)
            result.add(reads_[s]);
        return result;
    }
    static std::vector<unsigned> with(const std::vector<unsigned>& members, unsigned added)
    {
        auto result = members;
        result.push_back(added);
        return result;
    }
    static std::vector<unsigned> without(const std::vector<unsigned>& members, unsigned removed)
    {
        std::vector<unsigned> result;
        for (const unsigned s : members)
            if (s != removed)
                result.push_back(s);
        return result;
    }

    // ---- one block -------------------------------------------------------
    // Whether a block can hold these functions, and in which macrocells.
    // The answer is kept for the set of functions; the order in which they
    // are listed when the set is first asked about decides the macrocells.
    const Arrangement& arrange(unsigned block, const std::vector<unsigned>& members)
    {
        auto key = std::make_pair(block, members);
        std::sort(key.second.begin(), key.second.end());
        const auto found = arranged_.find(key);
        if (found != arranged_.end())
            return found->second;
        return arranged_.emplace(std::move(key), arrangement(block, members)).first->second;
    }

    Arrangement arrangement(unsigned block, const std::vector<unsigned>& members)
    {
        Arrangement result;
        result.signal_of.fill(-1);
        const auto refused = [&](Mach5BlockLimit limit) {
            result.limit = limit;
            return result;
        };
        if (members.size() > cells)
            return refused(Mach5BlockLimit::Cells);
        unsigned needed = 0;
        for (const unsigned s : members)
            needed += clusters(s);
        if (needed > cells)
            return refused(Mach5BlockLimit::Clusters);
        std::array<int, cells> fixed;
        fixed.fill(-1);
        std::vector<unsigned> outputs, nodes;
        for (const unsigned s : members) {
            if (fixed_cell_[s] >= 0)
                fixed[unsigned(fixed_cell_[s]) % cells] = int(s);
            else
                (output(s) ? outputs : nodes).push_back(s);
        }
        // The macrocells with a pin that are free for an output.
        std::vector<unsigned> open;
        for (const unsigned cell : bonded_[block])
            if (fixed[cell] < 0 && !input_pad_[std::size_t(block) * cells + cell])
                open.push_back(cell);
        if (outputs.size() > open.size())
            return refused(Mach5BlockLimit::Pins);
        const auto heavy = [&](std::vector<unsigned> list) {
            std::sort(list.begin(), list.end(), [&](unsigned a, unsigned b) {
                return signals_[a].terms != signals_[b].terms ? signals_[a].terms > signals_[b].terms
                                                              : rank_[a] < rank_[b];
            });
            return list;
        };
        // Four arrangements: the outputs evenly over the open macrocells,
        // as listed, most terms first, heavy and light in turn, fewest
        // terms first; the nodes, most terms first, on the macrocells
        // without a pin, then on those whose pad holds a fixed input, then
        // on the rest, or evenly over all free macrocells.
        auto limit = Mach5BlockLimit::Cells;
        for (unsigned order = 0; order < 4; ++order) {
            auto signal_of = fixed;
            auto placed    = order == 0 ? outputs : heavy(outputs);
            if (order == 2) {
                const auto sorted = placed;
                const auto half   = (sorted.size() + 1) / 2;
                placed.clear();
                for (std::size_t n = 0; n < half; ++n) {
                    placed.push_back(sorted[n]);
                    if (half + n < sorted.size())
                        placed.push_back(sorted[half + n]);
                }
            }
            if (order == 3)
                std::reverse(placed.begin(), placed.end());
            for (std::size_t n = 0; n < placed.size(); ++n)
                signal_of[open[spread(n, placed.size(), open.size())]] = int(placed[n]);
            std::vector<unsigned> unbonded, shared, rest, preferred;
            for (unsigned cell = 0; cell < cells; ++cell) {
                if (signal_of[cell] >= 0)
                    continue;
                if (order >= 2)
                    preferred.push_back(cell);
                else if (!layout_.pad_pin(block, cell))
                    unbonded.push_back(cell);
                else if (input_pad_[std::size_t(block) * cells + cell])
                    shared.push_back(cell);
                else
                    rest.push_back(cell);
            }
            if (order < 2) {
                preferred = std::move(unbonded);
                preferred.insert(preferred.end(), shared.begin(), shared.end());
                preferred.insert(preferred.end(), rest.begin(), rest.end());
            }
            if (nodes.size() > preferred.size())
                return refused(Mach5BlockLimit::Cells);
            const auto buried = heavy(nodes);
            for (std::size_t n = 0; n < buried.size(); ++n)
                signal_of[preferred[order >= 2 ? spread(n, buried.size(), preferred.size()) : n]] = int(buried[n]);
            Mach5BlockContent content;
            content.block = block;
            content.cells = signal_of;
            ++block_tests_;
            limit = test_(content, clock_signals_);
            if (limit == Mach5BlockLimit::None) {
                result.fits      = true;
                result.signal_of = std::move(signal_of);
                return result;
            }
        }
        return refused(limit);
    }

    // ---- the partition ---------------------------------------------------
    // Blocks grown one after the other; gives the functions without a block.
    std::vector<unsigned> grow(Partition& p)
    {
        std::vector<unsigned> open;
        std::size_t wide = 0;
        int widest       = -1;
        for (const unsigned f : functions_) {
            if (fixed_cell_[f] >= 0)
                continue;
            open.push_back(f);
            if (width_[f] > block_inputs) {
                ++wide;
                if (widest < 0)
                    widest = int(f);
            }
        }
        if (wide)
            throw Unplaced{Unplaced::FanIn,
                           signals_[std::size_t(widest)].name + " reads " +
                               std::to_string(width_[std::size_t(widest)]) + " signals, and a block has " +
                               std::to_string(block_inputs) + " array inputs" +
                               (wide > 1 ? "; so it is with " + plural(wide - 1, "other function") : ""),
                           0};
        for (unsigned block = 0; block < layout_.blocks(); ++block)
            if (!p.members[block].empty()) {
                const auto& held = arrange(block, p.members[block]);
                if (!held.fits)
                    throw Unplaced{Unplaced::Fixed,
                                   "block " + block_name(block) +
                                       " cannot hold the functions that the design fixes there: it runs out of " +
                                       limit_name(held.limit),
                                   0};
            }
        if (p.variant == 2)
            return repair(p, best_fit(p, open));
        for (unsigned segment = 0; segment < layout_.segments && !open.empty(); ++segment) {
            // What the segment reads or makes so far.
            Bits near(signals_.size());
            for (unsigned block = segment * per_segment; block < (segment + 1) * per_segment; ++block) {
                near.add(fan_in(p.members[block]));
                for (const unsigned s : p.members[block])
                    near.set(s);
            }
            std::array<unsigned, per_segment> order;
            for (unsigned n = 0; n < per_segment; ++n)
                order[n] = segment * per_segment + n;
            std::stable_sort(order.begin(), order.end(),
                             [&](unsigned a, unsigned b) { return bonded_[a].size() > bonded_[b].size(); });
            for (const unsigned block : order) {
                while (!open.empty() && grow_block(p, block, open, near)) {
                }
                if (open.empty())
                    break;
            }
        }
        return repair(p, std::move(open));
    }

    // One more function for a block: the first of its best candidates that
    // the block can hold.
    bool grow_block(Partition& p, unsigned block, std::vector<unsigned>& open, Bits& near)
    {
        auto& members        = p.members[block];
        const auto read      = fan_in(members);
        const unsigned width = read.count();
        const unsigned limit = std::min(p.target, p.cap[block]);
        Bits inside(signals_.size());
        unsigned outputs = 0, room = 0;
        for (const unsigned s : members) {
            inside.set(s);
            outputs += output(s);
        }
        for (const unsigned cell : bonded_[block])
            room += !input_pad_[std::size_t(block) * cells + cell];
        const bool near_any = near.any();
        using Key           = std::tuple<long, long, long, unsigned>;
        std::vector<std::pair<Key, unsigned>> candidates;
        for (const unsigned f : open) {
            if (output(f) && outputs >= room)
                continue;
            const auto& reads   = reads_[f];
            const long shared   = long(reads.count_common(read));
            const long growth   = long(width_[f]) - shared;
            const long own      = long(width_[f]);
            const long feedback = read.test(f) ? 2 : 0;
            if (width + growth > limit && !(growth == 0 && !members.empty()))
                continue;
            Key key;
            if (!members.empty()) {
                const long linked = long(reads.count_common(inside));
                const long link   = shared + feedback + 2 * linked;
                key               = p.variant == 0   ? Key{growth, -link, -own, rank_[f]}
                                    : p.variant == 1 ? Key{4 * growth - own, -link, 0, rank_[f]}
                                                     : Key{growth - 2 * linked - feedback, -link, 0, rank_[f]};
            } else {
                // The first function of a block: the one closest to the
                // segment, or the widest.
                const long link = long(reads.count_common(near)) + (near.test(f) ? 2 : 0);
                key             = Key{near_any ? -link : 0, -own, 0, rank_[f]};
            }
            candidates.push_back({key, f});
        }
        std::sort(candidates.begin(), candidates.end());
        for (std::size_t n = 0; n < candidates.size() && n < tried; ++n) {
            const unsigned f = candidates[n].second;
            if (!arrange(block, with(members, f)).fits)
                continue;
            members.push_back(f);
            open.erase(std::find(open.begin(), open.end(), f));
            near.add(reads_[f]);
            near.set(f);
            return true;
        }
        return false;
    }

    std::vector<unsigned> widest_first(std::vector<unsigned> list) const
    {
        std::sort(list.begin(), list.end(), [&](unsigned a, unsigned b) {
            return width_[a] != width_[b] ? width_[a] > width_[b] : rank_[a] < rank_[b];
        });
        return list;
    }

    // The functions widest first, each into the block whose read signals
    // grow least; a block with functions before an empty one.
    std::vector<unsigned> best_fit(Partition& p, const std::vector<unsigned>& open)
    {
        std::vector<unsigned> left;
        for (const unsigned f : widest_first(open))
            if (!insert(p, f, std::min(p.target, block_inputs)))
                left.push_back(f);
        return left;
    }

    bool insert(Partition& p, unsigned f, unsigned limit)
    {
        std::vector<std::tuple<unsigned, bool, unsigned>> options;
        for (unsigned block = 0; block < layout_.blocks(); ++block) {
            const auto read      = fan_in(p.members[block]);
            const unsigned after = read.count_with(reads_[f]);
            if (after <= std::min(limit, p.cap[block]))
                options.push_back({after - read.count(), p.members[block].empty(), block});
        }
        std::sort(options.begin(), options.end());
        for (const auto& option : options) {
            const unsigned block = std::get<2>(option);
            if (arrange(block, with(p.members[block], f)).fits) {
                p.members[block].push_back(f);
                return true;
            }
        }
        return false;
    }

    // The functions that found no block: each goes into any block at up to
    // 32 signals, or takes the place of a function that fits elsewhere.
    // Until nothing changes or the work is spent.
    std::vector<unsigned> repair(Partition& p, std::vector<unsigned> open)
    {
        p.work = limits_.repair_tests;
        for (bool progress = true; !open.empty() && progress;) {
            progress = false;
            for (const unsigned f : widest_first(open))
                if (insert(p, f, block_inputs) || exchange(p, f, limits_.chain, {})) {
                    open.erase(std::find(open.begin(), open.end(), f));
                    progress = true;
                }
        }
        return open;
    }

    // `f` takes the place of a function of some block. That one goes to any
    // block, or takes the place of a third one in turn.
    bool exchange(Partition& p, unsigned f, unsigned depth, std::vector<unsigned> banned)
    {
        std::vector<std::pair<unsigned, unsigned>> order;
        for (unsigned block = 0; block < layout_.blocks(); ++block)
            order.push_back({width_[f] - reads_[f].count_common(fan_in(p.members[block])), block});
        std::sort(order.begin(), order.end());
        banned.push_back(f);
        for (const auto& entry : order) {
            const unsigned block = entry.second;
            auto& members        = p.members[block];
            std::vector<unsigned> movable;
            for (const unsigned g : members)
                if (fixed_cell_[g] < 0 && std::find(banned.begin(), banned.end() - 1, g) == banned.end() - 1)
                    movable.push_back(g);
            for (const unsigned g : widest_first(std::move(movable))) {
                const auto rest = without(members, g);
                if (!p.work)
                    return false;
                if (fan_in(rest).count_with(reads_[f]) > std::min(block_inputs, p.cap[block]))
                    continue;
                --p.work;
                auto trial = with(rest, f);
                if (!arrange(block, trial).fits)
                    continue;
                members.swap(trial);
                if (insert(p, g, block_inputs) || (depth > 1 && exchange(p, g, depth - 1, banned)))
                    return true;
                members.swap(trial);
            }
        }
        return false;
    }

    // ---- signals between the segments ------------------------------------
    struct Segments
    {
        // [signal][segment]: the functions of the segment that read it;
        // empty for a signal that nothing reads.
        std::vector<std::vector<unsigned>> readers;
        std::vector<int> home;  // the segment of its source, -1 for an input without a place
    };

    Segments segments(const Partition& p) const
    {
        Segments state;
        state.readers.assign(signals_.size(), {});
        state.home.assign(signals_.size(), -1);
        for (unsigned block = 0; block < layout_.blocks(); ++block)
            for (const unsigned f : p.members[block]) {
                state.home[f] = int(block / per_segment);
                for (unsigned x = 0; x < signals_.size(); ++x)
                    if (reads_[f].test(x)) {
                        if (state.readers[x].empty())
                            state.readers[x].assign(layout_.segments, 0);
                        ++state.readers[x][block / per_segment];
                    }
            }
        for (unsigned s = 0; s < signals_.size(); ++s) {
            if (fixed_pad_[s] >= 0)
                state.home[s] = int(unsigned(fixed_pad_[s]) / cells / per_segment);
            if (clock_of_[s] >= 0)
                state.home[s] = int(layout_.clock_segments[std::size_t(clock_of_[s])]);
        }
        return state;
    }

    // Whether a signal with these readers leaves the segment of its source;
    // an input without a place, whether more than one segment reads it.
    static bool crosses(const std::vector<unsigned>& readers, int home)
    {
        unsigned reading = 0;
        for (std::size_t segment = 0; segment < readers.size(); ++segment)
            if (readers[segment]) {
                if (home >= 0 && int(segment) != home)
                    return true;
                ++reading;
            }
        return home < 0 && reading > 1;
    }

    // Signals read outside their segment; the most signals read in one
    // segment.
    std::pair<unsigned, unsigned> crossing(const Partition& p) const
    {
        const auto state = segments(p);
        unsigned crossed = 0;
        std::vector<unsigned> read(layout_.segments, 0);
        for (unsigned x = 0; x < signals_.size(); ++x) {
            if (state.readers[x].empty())
                continue;
            crossed += crosses(state.readers[x], state.home[x]);
            for (unsigned segment = 0; segment < layout_.segments; ++segment)
                read[segment] += state.readers[x][segment] != 0;
        }
        return {crossed, *std::max_element(read.begin(), read.end())};
    }

    // A function moves to another segment when that lowers the number of
    // signals between the segments and a block there takes it.
    unsigned refine(Partition& p)
    {
        if (layout_.segments < 2)
            return 0;
        auto state = segments(p);
        std::vector<int> where(signals_.size(), -1);
        for (unsigned block = 0; block < layout_.blocks(); ++block)
            for (const unsigned f : p.members[block])
                where[f] = int(block);
        unsigned moves = 0;
        for (unsigned sweep = 0; sweep < limits_.sweeps; ++sweep) {
            bool changed = false;
            std::vector<unsigned> order;
            for (unsigned s = 0; s < signals_.size(); ++s)
                if (where[s] >= 0)
                    order.push_back(s);
            std::sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
                return where[a] != where[b] ? where[a] < where[b] : rank_[a] < rank_[b];
            });
            for (const unsigned f : order) {
                if (fixed_cell_[f] >= 0)
                    continue;
                const unsigned from = unsigned(state.home[f]);
                const auto& reads   = reads_[f];
                std::vector<std::pair<int, unsigned>> gains;
                for (unsigned to = 0; to < layout_.segments; ++to) {
                    if (to == from)
                        continue;
                    int gain = 0;
                    for (unsigned x = 0; x < signals_.size(); ++x) {
                        if (!reads.test(x))
                            continue;
                        auto moved = state.readers[x];
                        --moved[from];
                        ++moved[to];
                        gain +=
                            x == f ? int(crosses(state.readers[x], int(from))) - int(crosses(moved, int(to)))
                                   : int(crosses(state.readers[x], state.home[x])) - int(crosses(moved, state.home[x]));
                    }
                    if (!reads.test(f) && !state.readers[f].empty())
                        gain += int(crosses(state.readers[f], int(from))) - int(crosses(state.readers[f], int(to)));
                    if (gain > 0)
                        gains.push_back({-gain, to});
                }
                std::sort(gains.begin(), gains.end());
                bool done = false;
                for (std::size_t n = 0; n < gains.size() && !done; ++n) {
                    const unsigned to = gains[n].second;
                    std::vector<std::tuple<unsigned, bool, unsigned>> options;
                    for (unsigned block = to * per_segment; block < (to + 1) * per_segment; ++block) {
                        const auto read      = fan_in(p.members[block]);
                        const unsigned after = read.count_with(reads);
                        if (after <= std::min(p.target, p.cap[block]) ||
                            (after == read.count() && !p.members[block].empty()))
                            options.push_back({after - read.count(), p.members[block].empty(), block});
                    }
                    std::sort(options.begin(), options.end());
                    for (const auto& option : options) {
                        const unsigned block = std::get<2>(option);
                        if (!arrange(block, with(p.members[block], f)).fits)
                            continue;
                        p.members[std::size_t(where[f])] = without(p.members[std::size_t(where[f])], f);
                        p.members[block].push_back(f);
                        for (unsigned x = 0; x < signals_.size(); ++x)
                            if (reads.test(x)) {
                                --state.readers[x][from];
                                ++state.readers[x][to];
                            }
                        where[f]      = int(block);
                        state.home[f] = int(to);
                        ++moves;
                        done = changed = true;
                        break;
                    }
                }
            }
            if (!changed)
                break;
        }
        return moves;
    }

    // ---- macrocells and pads ---------------------------------------------
    // The macrocell of every function, then a pad for every input: in the
    // block that reads it in most functions, then in the segment that does,
    // then in the lowest block; a pad whose macrocell is empty first.
    void finish(Partition& p)
    {
        p.cell.assign(signals_.size(), -1);
        std::vector<bool> output_cell(std::size_t(layout_.blocks()) * cells, false), occupied = output_cell;
        for (unsigned block = 0; block < layout_.blocks(); ++block) {
            if (p.members[block].empty())
                continue;
            const auto& held = arrange(block, p.members[block]);
            if (!held.fits)
                throw Unplaced{Unplaced::Block,
                               "block " + block_name(block) + " cannot hold its functions: it runs out of " +
                                   limit_name(held.limit),
                               0};
            for (unsigned cell = 0; cell < cells; ++cell)
                if (held.signal_of[cell] >= 0) {
                    const auto place                          = std::size_t(block) * cells + cell;
                    p.cell[std::size_t(held.signal_of[cell])] = int(place);
                    occupied[place]                           = true;
                    output_cell[place]                        = output(unsigned(held.signal_of[cell]));
                }
        }
        auto used = input_pad_;
        p.pad     = fixed_pad_;
        // [signal][block]: the functions of the block that read it.
        std::vector<std::vector<unsigned>> readers(signals_.size());
        std::vector<unsigned> total(signals_.size(), 0);
        std::vector<unsigned> waiting;
        for (const unsigned x : inputs_)
            if (clock_of_[x] < 0 && p.pad[x] < 0) {
                waiting.push_back(x);
                readers[x].assign(layout_.blocks(), 0);
            }
        for (unsigned block = 0; block < layout_.blocks(); ++block)
            for (const unsigned f : p.members[block])
                for (const unsigned x : waiting)
                    if (reads_[f].test(x)) {
                        ++readers[x][block];
                        ++total[x];
                    }
        std::sort(waiting.begin(), waiting.end(), [&](unsigned a, unsigned b) {
            return total[a] != total[b] ? total[a] > total[b] : rank_[a] < rank_[b];
        });
        for (const unsigned x : waiting) {
            std::vector<unsigned> in_segment(layout_.segments, 0);
            for (unsigned block = 0; block < layout_.blocks(); ++block)
                in_segment[block / per_segment] += readers[x][block];
            std::vector<unsigned> order(layout_.blocks());
            for (unsigned block = 0; block < layout_.blocks(); ++block)
                order[block] = block;
            std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
                if (readers[x][a] != readers[x][b])
                    return readers[x][a] > readers[x][b];
                return in_segment[a / per_segment] > in_segment[b / per_segment];
            });
            for (const unsigned block : order) {
                int chosen = -1;
                for (const unsigned cell : bonded_[block]) {
                    const auto place = std::size_t(block) * cells + cell;
                    if (output_cell[place] || used[place])
                        continue;
                    if (chosen < 0 || (occupied[std::size_t(block) * cells + unsigned(chosen)] && !occupied[place]))
                        chosen = int(cell);
                    if (!occupied[place])
                        break;
                }
                if (chosen < 0)
                    continue;
                p.pad[x]                                            = int(block * cells + unsigned(chosen));
                used[std::size_t(block) * cells + unsigned(chosen)] = true;
                break;
            }
            if (p.pad[x] < 0)
                throw Unplaced{Unplaced::Pins,
                               "no pin is left for the input " + signals_[x].name + ": " + layout_.device + " has " +
                                   plural(pads(), "I/O pin") + " and the design has " +
                                   plural(pin_signals(), "signal") + " for them",
                               0};
        }
    }

    std::size_t pads() const
    {
        std::size_t count = 0;
        for (const auto& block : bonded_)
            count += block.size();
        return count;
    }
    std::size_t pin_signals() const
    {
        std::size_t count = 0;
        for (unsigned s = 0; s < signals_.size(); ++s)
            count += signals_[s].pin && clock_of_[s] < 0;
        return count;
    }

    void place(Partition& p)
    {
        p.members.assign(layout_.blocks(), {});
        p.cap.assign(layout_.blocks(), block_inputs);
        // The functions that the design fixes are in their blocks from the
        // start, in the order of their names.
        std::vector<unsigned> fixed;
        for (const unsigned f : functions_)
            if (fixed_cell_[f] >= 0)
                fixed.push_back(f);
        std::sort(fixed.begin(), fixed.end(), [&](unsigned a, unsigned b) { return rank_[a] < rank_[b]; });
        for (const unsigned f : fixed)
            p.members[unsigned(fixed_cell_[f]) / cells].push_back(f);
        const auto left = grow(p);
        if (!left.empty())
            throw Unplaced{Unplaced::Blocks, describe_left(p, left), left.size()};
        p.moves           = refine(p);
        const auto counts = crossing(p);
        p.crossing        = counts.first;
        p.segment_reads   = counts.second;
        finish(p);
    }

    // ---- router feedback -------------------------------------------------
    bool relieve(Partition& p, unsigned block)
    {
        auto& members = p.members[block];
        std::vector<unsigned> movable;
        for (const unsigned s : members)
            if (fixed_cell_[s] < 0)
                movable.push_back(s);
        if (movable.empty() || members.size() < 2)
            return false;
        // The signals of a function that no other function of the block reads.
        std::vector<unsigned> own(signals_.size(), 0);
        for (const unsigned s : movable)
            own[s] = width_[s] - reads_[s].count_common(fan_in(without(members, s)));
        std::sort(movable.begin(), movable.end(), [&](unsigned a, unsigned b) {
            if (own[a] != own[b])
                return own[a] > own[b];
            if (signals_[a].terms != signals_[b].terms)
                return signals_[a].terms < signals_[b].terms;
            return rank_[a] < rank_[b];
        });
        using Key = std::tuple<unsigned, bool, bool, unsigned>;
        for (const unsigned f : movable) {
            bool found = false;
            Key best;
            for (unsigned other = 0; other < layout_.blocks(); ++other) {
                if (other == block)
                    continue;
                const auto& there    = p.members[other];
                const auto read      = fan_in(there);
                const unsigned after = read.count_with(reads_[f]);
                const unsigned slack = there.empty() ? 0 : 2;
                if (after + slack > std::min(p.cap[other], p.target))
                    continue;
                if (!arrange(other, with(there, f)).fits)
                    continue;
                const Key key{after - read.count(), other / per_segment != block / per_segment, there.empty(), other};
                if (!found || key < best) {
                    found = true;
                    best  = key;
                }
            }
            if (!found)
                continue;
            const unsigned other = std::get<3>(best);
            members              = without(members, f);
            p.members[other].push_back(f);
            p.cap[block] = std::min(p.cap[block], std::max(fan_in(members).count(), 1u));
            p.cap[other] = std::min(p.cap[other], fan_in(p.members[other]).count());
            return true;
        }
        return false;
    }

    // ---- results ---------------------------------------------------------
    Mach5Placement placement(const Partition& p) const
    {
        Mach5Placement result;
        result.pins.assign(signals_.size(), 0);
        result.cells         = p.cell;
        result.clock_signals = clock_signals_;
        for (unsigned s = 0; s < signals_.size(); ++s) {
            if (!signals_[s].pin)
                continue;
            const int place = signals_[s].logic ? p.cell[s] : p.pad[s];
            if (clock_of_[s] >= 0)
                result.pins[s] = layout_.clock_pins[std::size_t(clock_of_[s])];
            else if (place >= 0)
                result.pins[s] = layout_.pad_pin(unsigned(place) / cells, unsigned(place) % cells);
        }
        result.target        = p.target;
        result.variant       = p.variant;
        result.crossing      = p.crossing;
        result.segment_reads = p.segment_reads;
        result.moves         = p.moves;
        for (const auto& members : p.members)
            result.blocks += !members.empty();
        return result;
    }

    // The functions that found no block, and what the blocks ran out of
    // when each of them was tried in each block.
    std::string describe_left(Partition& p, const std::vector<unsigned>& left)
    {
        constexpr std::size_t shown = 8;
        auto names                  = left;
        std::sort(names.begin(), names.end(), [&](unsigned a, unsigned b) { return rank_[a] < rank_[b]; });
        std::string text = std::to_string(left.size()) + " of " + plural(functions_.size(), "function") +
                           " found no block with blocks grown to " + plural(p.target, "signal") + ":";
        for (std::size_t n = 0; n < names.size() && n < shown; ++n)
            text += std::string(n ? "," : "") + " " + signals_[names[n]].name;
        if (names.size() > shown)
            text += " and " + std::to_string(names.size() - shown) + " more";
        std::array<std::size_t, 7> counts{};
        for (const unsigned f : left)
            for (unsigned block = 0; block < layout_.blocks(); ++block) {
                // The answers are at hand: the repair asked all of them.
                auto limit = Mach5BlockLimit::Inputs;
                if (fan_in(p.members[block]).count_with(reads_[f]) <= std::min(block_inputs, p.cap[block])) {
                    auto key = std::make_pair(block, with(p.members[block], f));
                    std::sort(key.second.begin(), key.second.end());
                    const auto found = arranged_.find(key);
                    if (found == arranged_.end() || found->second.fits)
                        continue;
                    limit = found->second.limit;
                }
                ++counts[std::size_t(limit)];
            }
        text += ". The blocks ran out of";
        bool any = false;
        for (std::size_t limit = 1; limit < counts.size(); ++limit)
            if (counts[limit]) {
                text += std::string(any ? ", " : " ") + limit_name(Mach5BlockLimit(limit)) + " (" +
                        std::to_string(counts[limit]) + " of " + std::to_string(left.size() * layout_.blocks()) +
                        " tries)";
                any = true;
            }
        return text + (any ? "" : " nothing that a single block shows");
    }

    void describe_failure()
    {
        const auto& why = other_.kind != Unplaced::None    ? other_
                          : blocks_.kind != Unplaced::None ? blocks_
                          : block_.kind != Unplaced::None  ? block_
                                                           : lines_;
        if (why.kind == Unplaced::None)
            failure_ = "no placement is left to try";
        else if (why.kind == Unplaced::SegmentLines)
            failure_ = "the design needs more lines than " + layout_.device + " has: " + why.text;
        else
            failure_ = why.text;
    }

    const Mach5DeviceLayout& layout_;
    std::vector<Mach5PlaceSignal> signals_;
    Mach5BlockTest test_;
    Mach5PlaceLimits limits_;
    std::vector<unsigned> rank_;                 // the place of each name among all names
    std::vector<unsigned> functions_, inputs_;   // in the order of the design
    std::vector<Bits> reads_;                    // by function: the signals its product terms read
    std::vector<unsigned> width_;                // their number
    std::vector<std::vector<unsigned>> bonded_;  // by block: the macrocells whose pad has a pin
    std::vector<int> fixed_cell_;                // by signal: the fixed macrocell of a function
    std::vector<int> fixed_pad_;                 // by signal: the fixed pad of an input
    std::vector<bool> input_pad_;                // pads that fixed inputs hold
    std::vector<int> clock_of_;                  // by signal: its clock pin
    std::array<int, 4> clock_signals_{-1, -1, -1, -1};
    std::map<std::pair<unsigned, std::vector<unsigned>>, Arrangement> arranged_;
    // The placements of the size in work, and the one that was given last.
    std::vector<Partition> queue_;
    std::size_t queued_      = 0;
    std::size_t next_target_ = 0;
    Partition current_;
    bool has_current_  = false;
    unsigned relieved_ = 0;
    bool stopped_      = false;
    Unplaced blocks_, block_, lines_, other_;
};

Mach5Placer::Mach5Placer(const Mach5DeviceLayout& layout, std::vector<Mach5PlaceSignal> signals, Mach5BlockTest test,
                         const Mach5PlaceLimits& limits)
    : state_(std::make_unique<State>(layout, std::move(signals), std::move(test), limits))
{
}

Mach5Placer::~Mach5Placer() = default;

std::optional<Mach5Placement> Mach5Placer::next()
{
    return state_->next();
}

std::optional<Mach5Placement> Mach5Placer::relieve(const std::vector<unsigned>& blocks)
{
    return state_->relieve(blocks);
}

const std::string& Mach5Placer::failure() const
{
    return state_->failure_;
}

unsigned long Mach5Placer::block_tests() const
{
    return state_->block_tests_;
}

Mach5Placement place_mach5(const Mach5DeviceLayout& layout, std::vector<Mach5PlaceSignal> signals, Mach5BlockTest test,
                           const Mach5PlaceLimits& limits)
{
    Mach5Placer placer(layout, std::move(signals), std::move(test), limits);
    if (auto placement = placer.next())
        return *placement;
    throw LogicError("the design cannot be placed: " + placer.failure());
}

}  // namespace machxl
