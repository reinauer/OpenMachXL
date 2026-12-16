#include "fitter_lc4k.hpp"
#include "logic.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <exception>
#include <functional>
#include <iomanip>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <sstream>

namespace machxl {
namespace lc4k {
namespace {
constexpr int mcs        = LC4K_MCS;
constexpr int max_inputs = LC4K_GIS;
constexpr int max_sum    = 20;  // product terms the clusters of four neighbours give a macrocell

// The I/O supply (VCCIO, in tenths of a volt) an output of an I/O
// standard needs at its bank, or 0 for an unknown standard.
int supply_of(const std::string& io_type)
{
    std::string type;
    for (char c : io_type)
        if (c != ' ')
            type += char(std::toupper(static_cast<unsigned char>(c)));
    for (const char* suffix : {"_5V", "_OD"})
        if (const auto at = type.find(suffix); at != std::string::npos)
            type.erase(at, std::string(suffix).size());
    if (type == "LVTTL" || type == "LVCMOS33" || type == "PCI")
        return 33;
    if (type == "LVCMOS25")
        return 25;
    if (type == "LVCMOS18")
        return 18;
    if (type == "LVCMOS15")
        return 15;
    return 0;
}

int popcount(unsigned bits)
{
    int n = 0;
    for (; bits; bits &= bits - 1)
        ++n;
    return n;
}

// One product term with a polarity: the value is !product when negated.
// No literals: the constant true, or false when negated.
struct Term
{
    Product product;
    bool negated = false;
    bool operator==(const Term& other) const { return negated == other.negated && product == other.product; }
    bool operator<(const Term& other) const
    {
        return negated != other.negated ? negated < other.negated : product < other.product;
    }
    bool is_true() const { return product.empty() && !negated; }
    bool is_false() const { return product.empty() && negated; }
};

std::optional<Term> single_term_raw(const Cover& cover);

// The function of a cover as one product term, if it is one: a product,
// its complement, or a sum of single literals (the complement of the
// product of their complements), or its complement. A complemented single
// literal becomes the literal of the other polarity.
std::optional<Term> single_term(const Cover& cover)
{
    auto term = single_term_raw(cover);
    if (term && term->negated && term->product.size() == 1) {
        term->product[0].negated = !term->product[0].negated;
        term->negated            = false;
    }
    return term;
}

std::optional<Term> single_term_raw(const Cover& cover)
{
    // Constant false or true: the empty product, negated or not.
    if (cover.products.empty())
        return Term{{}, !cover.inverted};
    if (cover.products.size() == 1)
        return Term{cover.products[0], cover.inverted};
    Product product;
    for (const auto& p : cover.products) {
        if (p.size() != 1)
            return std::nullopt;
        product.push_back({p[0].net, !p[0].negated});
    }
    std::sort(product.begin(), product.end());
    product.erase(std::unique(product.begin(), product.end()), product.end());
    for (std::size_t i = 1; i < product.size(); ++i)
        if (product[i].net == product[i - 1].net)
            return Term{{}, cover.inverted};  // x + !x
    return Term{std::move(product), !cover.inverted};
}

enum class ClockKind
{
    Block,
    Term,
    Shared,
    Ground
};
enum class EnableKind
{
    Always,
    Term,
    Shared
};
enum class InitKind
{
    SharedZero,  // the shared init term of the GLB, which is false
    Shared,
    Pt3,
    Pt3Zero
};

// The macrocell of a signal and how its logic uses it.
struct Cell
{
    int signal      = -1;
    Storage storage = Storage::Combinatorial;
    std::vector<Product> sum;
    std::optional<Product> pt0;  // the XOR term
    bool invert = false;
    std::optional<Term> clock, enable, reset, preset, output_enable;
    // The clock is the pin of this input signal alone, or its complement.
    int clock_input      = -1;
    bool clock_input_low = false;
    bool output          = false;  // drives a pin
    bool added           = false;  // a node the fit made
    int fixed_glb        = -1;
    int fixed_slot       = -1;
    int fixed_io         = -1;  // the I/O cell of a pin the design fixes
    int power_up         = -1;  // the state the design asks for at power-up, -1 any
    int goe              = -1;  // the global output enable of an output, or -1: term 4
    int fast_path        = -1;  // the design's 5-PT fast path: 1 the pin takes it, 0 not, -1 any
    // 0 or 1: the macrocell of the oscillator or of the timer (ZE), whose
    // output drives DYNOSCDIS or TIMERRES and whose feedback carries
    // OSCOUT or TIMEROUT; the cell of an unused input has no logic.
    int oscillator = -1;
    // An input register: the register takes its data from the pad of
    // the I/O cell of its own macrocell, the pin of this input.
    int input_register = -1;
    // Choices of the fit.
    int glb = -1, slot = -1, io = -1;
    ClockKind clock_kind   = ClockKind::Ground;
    int block_clock        = -1;
    EnableKind enable_kind = EnableKind::Always;
    InitKind init_kind     = InitKind::SharedZero;
    bool init_set          = false;
    std::optional<Term> init_term, async_term;
    unsigned controls = 0;  // the terms 0-4 of its cluster that serve controls
    std::array<std::optional<Term>, 5> control_terms;
    int index() const { return 16 * glb + slot; }
};

struct GlbPlan
{
    std::vector<int> cells;
    int bclk[2] = {3, 3};  // GLB fields BCLK01, BCLK23
    std::optional<Term> shared_clock, shared_init;
    std::optional<Product> shared_oe;  // the shared output enable term
    unsigned oe_bus = 0;               // the OE bus lines it drives
    // For every cluster: the macrocell (slot) its sum goes to; whether
    // the allocator passes on to slot + 4.
    std::array<int, mcs> steer{};
    std::array<bool, mcs> wide{};
    // The product terms of the GLB: 83, nullopt for a cleared term.
    std::array<std::optional<Product>, LC4K_PTS> terms;
    std::array<int, mcs> at{};  // the cell in each slot, -1 for none
    // Routing: per GLB input the net it carries and the source.
    std::array<int, max_inputs> gi_net{}, gi_source{};
};

// A global output enable: outputs that share an enable read one of the
// four global enables instead of a term 4 each. GOE n is a pin (the GOE0
// and GOE1 pins; GOE2 and GOE3 on the LC4032) or OE bus line n, which the
// shared output enable term of one GLB drives.
struct Enable
{
    Term term;
    std::vector<int> cells;
    int line   = -1;  // GOE 0-3
    int signal = -1;  // the input at the GOE pin, or -1: the OE bus
    int host   = -1;  // the GLB whose shared term drives the bus line
};

class Fitter
{
   public:
    // With `share_controls` the partition counts the control terms a GLB
    // needs once its shared terms serve the registers that can use them,
    // and moves registers that share controls into one GLB. With
    // `for_speed` the placement favours short paths: outputs that can take
    // the 5-PT fast path go to the macrocells of free I/O cells and keep
    // their clusters, other outputs take the macrocell of their I/O cell
    // where they can.
    //
    // `critical`, the criticality of the nets in an earlier fit of the
    // design, lets the partition for speed keep the readers of the nets on
    // the longest paths in fewer GLBs: every further GLB that reads a net
    // adds tBLA to the paths through it. The terms of each sum then go to
    // the allocators of a SuperWIDE chain by the time they settle.
    //
    // With `spread` GLBs (for speed only) the partition spreads the logic
    // over that many GLBs by its product terms, whatever GLB inputs that
    // takes. With `spread` or `settle` (for speed only) the allocation of
    // each GLB keeps the placement whose sums settle first.
    Fitter(const Design& design, const Part& part, const FitOptions& options, bool share_controls,
           bool for_speed = false, const Criticality* critical = nullptr, const Netlist* earlier = nullptr,
           int spread = 0, bool settle = false)
        : design_(design),
          part_(part),
          die_(part.die()),
          options_(options),
          share_controls_(share_controls),
          for_speed_(for_speed),
          spread_(for_speed ? spread : 0),
          settle_(for_speed && (spread > 0 || settle)),
          critical_(critical),
          earlier_(earlier)
    {
    }

    FitResult run()
    {
        check_part();
        map_cells();
        prune();
        weigh_nets();
        order_terms();
        lock_pins();
        pair_inputs();
        plan_enables();
        check_fast_paths();
        std::string failure;
        bool fitted = false;
        for (int attempt = 0; attempt < 40 && !fitted; ++attempt) {
            try {
                if (!partition(attempt)) {
                    failure = partition_failure_;
                    continue;
                }
                if (!allocate_all()) {
                    ++squeeze_;
                    continue;
                }
                if (!route_all()) {
                    failure = route_failure_;
                    ++squeeze_;
                    continue;
                }
                fitted = true;
            } catch (const LogicError& error) {
                failure = error.what();
                if (attempt == 0 && failure.find("does not fit") == std::string::npos)
                    throw;
                break;
            }
        }
        if (!fitted)
            throw LogicError(failure.empty() ? "the design does not fit " + part_.part_name() : failure);
        FitResult result;
        result.image   = encode();
        result.stats   = stats();
        result.report  = report(result.stats);
        result.netlist = netlist();
        return result;
    }

    // Whether the fit uses an input register.
    bool paired() const
    {
        return std::any_of(cells_.begin(), cells_.end(), [](const Cell& c) { return c.input_register >= 0; });
    }

   private:
    const Design design_;
    Design work_;
    Part part_;
    const Lc4kDie& die_;
    FitOptions options_;
    const bool share_controls_;
    const bool for_speed_;
    const int spread_;  // for speed: the GLBs to spread the logic over, 0: no spreading
    const bool settle_;  // for speed: each GLB keeps the placement whose sums settle first
    const Criticality* critical_;
    const Netlist* earlier_;   // the fit `critical_` comes from
    std::vector<int> weight_;  // per net: how critical it is, 0 (not) to 8 (on the longest path)
    std::vector<std::vector<int>> term_arrival_;  // per cell: when each term of its sum settles
    std::vector<Cell> cells_;
    std::vector<int> cell_of_;  // per signal: its cell or -1
    std::vector<int> pin_of_;   // per signal: its package pin or -1
    std::vector<int> pin_signal_;
    std::vector<int> io_signal_;    // per I/O cell: the signal of its pin
    std::vector<int> bank_supply_;  // per I/O bank: the supply its outputs need
    std::vector<int> locked_inputs_;
    std::vector<GlbPlan> plans_;
    std::vector<Enable> enables_;
    std::map<std::pair<std::vector<Product>, bool>, Literal> nodes_of_;  // added nodes by function
    std::vector<std::set<int>> forbidden_;  // per cell: GLBs it does not fit
    std::string partition_failure_, route_failure_;
    int control_failure_ = -1;  // the cell whose controls a GLB could not give
    int squeeze_         = 0;   // partitions that did not allocate or route: leave more room
    std::mt19937 random_{1};

    int glbs() const { return die_.n_glbs; }
    int cells_total() const { return die_.n_glbs * mcs; }
    const Lc4kPin& pin(int index) const { return part_.package->pins[index]; }
    const Signal& signal(int s) const { return work_.signals[std::size_t(s)]; }

    std::string cell_name(int cell) const
    {
        char text[16];
        lc4k_cell_name(cell, text, sizeof text);
        return text;
    }

    // "A", "AX"
    std::string glb_name(int g) const
    {
        auto name = cell_name(mcs * g);
        return name.substr(0, name.find_first_of("0123456789"));
    }

    void check_part()
    {
        work_ = design_;
        cell_of_.assign(work_.signals.size(), -1);
        pin_of_.assign(work_.signals.size(), -1);
        pin_signal_.assign(std::size_t(part_.package->n_pins), -1);
        io_signal_.assign(std::size_t(cells_total()), -1);
        check_sources(work_);
        if (work_.oscillator.used() && die_.osc_cell < 0)
            throw LogicError(part_.part_name() + " has no oscillator; the ispMACH 4000ZE parts have one");
    }

    // ---- oscillator ---------------------------------------------------
    // The signal of output k of the oscillator (0 OSCOUT, 1 TIMEROUT) and
    // of input k (0 DYNOSCDIS, 1 TIMERRES), -1 for none. Without an
    // output in use the oscillator is off and its inputs are plain logic.
    int oscillator_output(int k) const { return k ? work_.oscillator.timerout : work_.oscillator.oscout; }

    int oscillator_input(int k) const
    {
        if (!work_.oscillator.used())
            return -1;
        return k ? work_.oscillator.reset : work_.oscillator.disable;
    }

    // The macrocell of the oscillator or timer.
    int oscillator_cell(int k) const { return k ? die_.timer_cell : die_.osc_cell; }

    // The cells of the oscillator and the timer: the logic of the input,
    // else a cell without logic, when the output is in use.
    void map_oscillator()
    {
        for (int k = 0; k < 2 && work_.oscillator.used(); ++k) {
            const int out = oscillator_output(k), in = oscillator_input(k);
            int c = in >= 0 ? cell_of_[std::size_t(in)] : -1;
            if (c < 0 && out >= 0) {
                Cell cell;
                cell.signal                = out;
                cell_of_[std::size_t(out)] = c = int(cells_.size());
                cells_.push_back(std::move(cell));
            }
            if (c < 0)
                continue;
            cells_[std::size_t(c)].oscillator = k;
            if (out < 0 || in < 0)
                continue;
            // The output takes the feedback of the macrocell: the logic
            // may read the input only at its pin.
            for (const auto& net : work_.nets)
                if (net.signal == in && net.kind == NetKind::Feedback)
                    throw LogicError(signal(in).name + ": the logic reads it, but " + signal(out).name +
                                     " takes the feedback of its macrocell; read it at its pin or from a copy");
        }
    }

    // After prune: an output of the oscillator reads the feedback of the
    // cell that drives the input.
    void alias_oscillator()
    {
        for (int c = 0; c < int(cells_.size()); ++c) {
            const int k = cells_[std::size_t(c)].oscillator;
            if (k >= 0 && oscillator_output(k) >= 0)
                cell_of_[std::size_t(oscillator_output(k))] = c;
        }
    }

    // ---- logic --------------------------------------------------------
    // A node that computes `cover`, for a control that one term cannot
    // give; its output is the literal returned.
    Literal add_node(const Cover& cover, const std::string& base)
    {
        // A node of the same function serves again.
        const auto key = std::make_pair(cover.products, cover.inverted);
        if (auto found = nodes_of_.find(key); found != nodes_of_.end())
            return found->second;
        std::string name = base;
        for (int n = 2; work_.find(name) >= 0; ++n)
            name = base + "_" + std::to_string(n);
        const int s       = work_.add(name, false);
        auto& node        = work_.signals[std::size_t(s)];
        node.storage      = Storage::Combinatorial;
        node.data         = cover;
        node.data.present = true;
        cell_of_.push_back(-1);
        pin_of_.push_back(-1);
        Cell cell;
        cell.signal = s;
        cell.added  = true;
        map_data(cell, node.data, Cover{});
        cell_of_[std::size_t(s)] = int(cells_.size());
        cells_.push_back(std::move(cell));
        const Literal literal{work_.net(s, NetKind::Feedback), false};
        nodes_of_[key] = literal;
        return literal;
    }

    Term control(const Cover& cover, const std::string& name, const std::string& what)
    {
        if (auto term = single_term(cover))
            return *term;
        return Term{{add_node(cover, name + "_" + what)}, false};
    }

    void map_data(Cell& cell, const Cover& data, const Cover& exclusive)
    {
        if (exclusive.present) {
            cell.invert = data.inverted != exclusive.inverted;
            auto plain  = [](const Cover& c) {
                Cover p    = c;
                p.inverted = false;
                return p;
            };
            const auto other = single_term(plain(exclusive));
            const auto first = single_term(plain(data));
            if (other && !other->negated) {
                cell.pt0 = other->product;
                cell.sum = data.products;
            } else if (first && !first->negated) {
                cell.pt0 = first->product;
                cell.sum = exclusive.products;
            } else {
                // Neither half is one product term: the smaller one becomes
                // a node, read by the XOR term.
                const bool left = data.products.size() <= exclusive.products.size();
                cell.pt0        = Product{add_node(plain(left ? data : exclusive), signal(cell.signal).name + "_X")};
                cell.sum        = (left ? exclusive : data).products;
            }
            return;
        }
        cell.invert = data.inverted;
        if (std::any_of(data.products.begin(), data.products.end(), [](const Product& p) { return p.empty(); })) {
            // A constant true sum needs no term: the empty sum inverted.
            cell.invert = !cell.invert;
            return;
        }
        if (data.products.size() == 1)
            cell.pt0 = data.products[0];
        else
            cell.sum = data.products;
    }

    void map_cells()
    {
        const auto count = work_.signals.size();
        for (std::size_t s = 0; s < count; ++s) {
            if (!work_.signals[s].has_logic())
                continue;
            Cell cell;
            cell.signal  = int(s);
            cell.storage = work_.signals[s].storage;
            cell.output  = work_.signals[s].pin;
            cell.power_up = work_.signals[s].power_up;
            cell.fast_path = work_.signals[s].fast_path;
            cell_of_[s]  = int(cells_.size());
            cells_.push_back(std::move(cell));
        }
        for (std::size_t i = 0; i < cells_.size(); ++i) {
            if (cells_[i].added)
                continue;
            const int s      = cells_[i].signal;
            const Signal sig = signal(s);  // a copy: adding nodes grows the list
            Cell cell        = cells_[i];
            const auto& name = sig.name;
            map_data(cell, sig.data, sig.exclusive);
            if (sig.clock.present) {
                auto term = control(sig.clock, name, "C");
                if (term.product.size() == 1) {
                    const auto& net = work_.nets[std::size_t(term.product[0].net)];
                    if (net.kind == NetKind::Pad && !signal(net.signal).has_logic()) {
                        cell.clock_input     = net.signal;
                        cell.clock_input_low = term.product[0].negated != term.negated;
                    }
                }
                cell.clock = term;
            }
            auto optional_control = [&](const Cover& cover, const char* what) -> std::optional<Term> {
                if (!cover.present)
                    return std::nullopt;
                return control(cover, name, what);
            };
            cell.enable = optional_control(sig.enable, "CE");
            // Term 3 and term 2 have no polarity of their own: a
            // complemented product becomes a node.
            auto init_control = [&](const Cover& cover, const char* what) -> std::optional<Term> {
                auto term = optional_control(cover, what);
                if (term && term->negated && !term->product.empty())
                    term = Term{{add_node(cover, name + "_" + what)}, false};
                return term;
            };
            cell.reset         = init_control(sig.reset, "AR");
            cell.preset        = init_control(sig.preset, "AP");
            cell.output_enable = optional_control(sig.output_enable, "OE");
            if (cell.enable && cell.enable->is_true())
                cell.enable.reset();
            if (cell.reset && cell.reset->is_false())
                cell.reset.reset();
            if (cell.preset && cell.preset->is_false())
                cell.preset.reset();
            if (cell.output_enable && cell.output_enable->is_true())
                cell.output_enable.reset();
            cells_[i] = std::move(cell);
        }
        map_oscillator();
    }

    // The nets a cell reads.
    std::set<int> reads(const Cell& cell, bool global_enable = true) const
    {
        std::set<int> nets;
        auto add = [&](const Product& p) {
            for (const auto& l : p)
                nets.insert(l.net);
        };
        for (const auto& p : cell.sum)
            add(p);
        if (cell.pt0)
            add(*cell.pt0);
        for (const auto* t : {&cell.clock, &cell.enable, &cell.reset, &cell.preset})
            if (*t)
                add((*t)->product);
        if (cell.output_enable && (global_enable || cell.goe < 0))
            add(cell.output_enable->product);
        return nets;
    }

    // Nodes that nothing reads and that drive no pin take no macrocell.
    void prune()
    {
        for (bool changed = true; changed;) {
            changed = false;
            std::set<int> read;
            for (const auto& cell : cells_)
                if (cell.signal >= 0)
                    for (int net : reads(cell))
                        read.insert(work_.nets[std::size_t(net)].signal);
            for (auto& cell : cells_) {
                if (cell.signal < 0 || cell.output || read.count(cell.signal) || cell.oscillator >= 0)
                    continue;
                cell_of_[std::size_t(cell.signal)] = -1;
                cell.signal                        = -1;
                changed                            = true;
            }
        }
        std::vector<Cell> kept;
        for (auto& cell : cells_)
            if (cell.signal >= 0) {
                cell_of_[std::size_t(cell.signal)] = int(kept.size());
                kept.push_back(std::move(cell));
            }
        cells_ = std::move(kept);
        alias_oscillator();
        if (int(cells_.size()) > cells_total())
            throw LogicError("the design needs " + std::to_string(cells_.size()) + " macrocells, " + part_.part_name() +
                             " has " + std::to_string(cells_total()) + ": the design does not fit");
    }

    // The weight of each net for a partition for speed: 8 for a net on the
    // longest path of the earlier fit, one less for every 0.25 ns of
    // slack, 0 for a net with 2 ns or more or on no path.
    void weigh_nets()
    {
        weight_.assign(work_.nets.size(), 0);
        if (!for_speed_ || !critical_ || critical_->slack.size() != work_.nets.size())
            return;
        for (std::size_t i = 0; i < weight_.size(); ++i) {
            const int slack = critical_->slack[i];
            if (slack < Criticality::no_path)
                weight_[i] = std::clamp(8 - std::max(slack, 0) / 25, 0, 8);
        }
    }

    // For speed, the terms of each sum by the time they settle in the
    // earlier fit, the latest first: a sum fills the allocator of its own
    // macrocell first, so its latest terms do not take the tEXP of the
    // helpers of a SuperWIDE chain.
    void order_terms()
    {
        term_arrival_.clear();
        if (!for_speed_ || !critical_ || critical_->arrival.size() != work_.nets.size())
            return;
        auto arrival = [&](const Product& p) {
            int latest = -1;
            for (const auto& l : p)
                latest = std::max(latest, critical_->arrival[std::size_t(l.net)]);
            return latest;
        };
        term_arrival_.resize(cells_.size());
        for (std::size_t c = 0; c < cells_.size(); ++c) {
            auto& cell = cells_[c];
            std::stable_sort(cell.sum.begin(), cell.sum.end(),
                             [&](const Product& a, const Product& b) { return arrival(a) > arrival(b); });
            for (const auto& p : cell.sum)
                term_arrival_[c].push_back(arrival(p));
        }
    }

    // When the sum of cell c settles at its macrocell if its terms take the
    // allocators of a SuperWIDE chain as `split` says: the terms in their
    // order, the own allocator first; each step adds tEXP.
    int split_delay(int c, const std::vector<int>& split) const
    {
        if (term_arrival_.size() <= std::size_t(c) || !options_.speed)
            return 0;
        const auto& arrival = term_arrival_[std::size_t(c)];
        int latest          = 0;
        std::size_t first   = 0;
        for (std::size_t step = 0; step < split.size() && first < arrival.size(); first += std::size_t(split[step++]))
            latest = std::max(latest, std::max(arrival[first], 0) + int(step) * options_.speed->t[T_EXP]);
        return latest;
    }

    // Whether the partition can start from that of the earlier fit: it has
    // the same macrocells, and each in a GLB the design allows.
    bool earlier_partition() const
    {
        if (!for_speed_ || spread_ || !critical_ || !earlier_ || earlier_->cells.size() != cells_.size())
            return false;
        for (std::size_t c = 0; c < cells_.size(); ++c) {
            const int g = earlier_->cells[c].cell / mcs;
            if (earlier_->cells[c].signal != cells_[c].signal || g < 0 || g >= glbs() ||
                (cells_[c].fixed_glb >= 0 && cells_[c].fixed_glb != g))
                return false;
        }
        return true;
    }

    // ---- pins ---------------------------------------------------------
    bool read_as_input(int s) const
    {
        for (const auto& cell : cells_)
            for (int net : reads(cell))
                if (work_.nets[std::size_t(net)].signal == s && work_.nets[std::size_t(net)].kind == NetKind::Pad)
                    return true;
        return false;
    }

    void take_pin(int s, int index)
    {
        const auto& p   = pin(index);
        const auto& sig = signal(s);
        if (pin_signal_[std::size_t(index)] >= 0)
            throw LogicError(sig.name + ": pin " + p.name + " is taken by " +
                             signal(pin_signal_[std::size_t(index)]).name);
        pin_signal_[std::size_t(index)] = s;
        pin_of_[std::size_t(s)]         = index;
        if (p.kind == LC4K_PAD_IO)
            io_signal_[p.index] = s;
    }

    void lock_pins()
    {
        for (std::size_t s = 0; s < work_.signals.size(); ++s) {
            const auto& sig = work_.signals[s];
            if (!sig.pin || sig.location.empty())
                continue;
            const int index = find_pin(part_, sig.location);
            if (index < 0)
                throw LogicError(sig.name + ": " + part_.part_name() + " has no pin " + sig.location);
            const auto& p    = pin(index);
            const bool logic = sig.has_logic();
            if (p.kind != LC4K_PAD_IO && (logic || (p.kind != LC4K_PAD_CLK && p.kind != LC4K_PAD_IN)))
                throw LogicError(sig.name + ": pin " + std::string(p.name) + " is no " +
                                 (logic ? "I/O pin" : "input pin"));
            if (logic && p.input_only)
                throw LogicError(sig.name + ": pin " + std::string(p.name) + " is an input only");
            take_pin(int(s), index);
            if (logic) {
                auto& cell     = cells_[std::size_t(cell_of_[s])];
                cell.fixed_io  = p.index;
                cell.fixed_glb = p.index / mcs;
            }
        }
        for (auto& cell : cells_) {
            const auto& sig = signal(cell.signal);
            if (sig.cell >= 0) {
                if (sig.cell >= cells_total())
                    throw LogicError(sig.name + ": " + part_.part_name() + " has no macrocell " + cell_name(sig.cell));
                if (cell.fixed_glb >= 0 && cell.fixed_glb != sig.cell / mcs)
                    throw LogicError(sig.name + ": its pin and its macrocell lie in different GLBs");
                cell.fixed_glb  = sig.cell / mcs;
                cell.fixed_slot = sig.cell % mcs;
            }
            if (sig.glb >= 0 && !sig.pin) {
                if (sig.glb >= glbs())
                    throw LogicError(sig.name + ": " + part_.part_name() + " has no GLB " + std::to_string(sig.glb));
                if (cell.fixed_glb >= 0 && cell.fixed_glb != sig.glb)
                    throw LogicError(sig.name + ": two GLBs");
                cell.fixed_glb = sig.glb;
            }
        }
        // The cells of the oscillator and the timer have their macrocells.
        for (auto& cell : cells_) {
            if (cell.oscillator < 0)
                continue;
            const int at = oscillator_cell(cell.oscillator);
            if ((cell.fixed_glb >= 0 && cell.fixed_glb != at / mcs) ||
                (cell.fixed_slot >= 0 && cell.fixed_slot != at % mcs))
                throw LogicError(signal(cell.signal).name + ": the " + (cell.oscillator ? "timer" : "oscillator") +
                                 " takes it from macrocell " + cell_name(at));
            cell.fixed_glb  = at / mcs;
            cell.fixed_slot = at % mcs;
        }
        plan_banks();
        // Inputs that clock registers alone get the clock pins first.
        std::map<int, int> clocks;
        for (const auto& cell : cells_)
            if (cell.clock_input >= 0)
                ++clocks[cell.clock_input];
        std::vector<std::pair<int, int>> order;
        for (const auto& [s, n] : clocks)
            if (pin_of_[std::size_t(s)] < 0)
                order.emplace_back(-n, s);
        std::sort(order.begin(), order.end());
        for (const auto& entry : order) {
            const int s = entry.second;
            for (int i = 0; i < part_.package->n_pins; ++i)
                if (pin(i).kind == LC4K_PAD_CLK && pin_signal_[std::size_t(i)] < 0 && bank_fits(s, i)) {
                    take_pin(s, i);
                    break;
                }
        }
    }

    // The supply a pin signal needs at its I/O bank: the one of its I/O
    // standard for an output that drives its pin high (not open drain),
    // 3.3 V for a 5 V tolerant pin, else none (0).
    int supply_need(int s) const
    {
        const auto& sig = signal(s);
        if (!sig.pin)
            return 0;
        const auto& type = sig.io_type.empty() ? work_.default_io_type : sig.io_type;
        std::string upper_type;
        for (char ch : type)
            upper_type += char(std::toupper(static_cast<unsigned char>(ch)));
        if (upper_type.find("_5V") != std::string::npos)
            return 33;
        const int c = cell_of_[std::size_t(s)];
        if (c < 0 || !cells_[std::size_t(c)].output || upper_type.find("_OD") != std::string::npos)
            return 0;
        return supply_of(type.empty() ? "LVCMOS18" : type);
    }

    // Whether signal s may take package pin `index`: its bank has the
    // supply it needs.
    bool bank_fits(int s, int index) const
    {
        const int need = supply_need(s);
        return !need || bank_supply_[pin(index).bank] == need;
    }

    // Whether an output may take I/O cell io.
    bool io_fits(int s, int io) const
    {
        const int index = pin_of_io(io);
        return index < 0 || bank_fits(s, index);
    }

    // The supply of every I/O bank: the outputs of a bank must all need
    // the same one. Pins the design fixes set the supply of their bank;
    // the other supplies take the free banks, the one most pins need
    // first, in the bank with the most free I/O cells. A free bank left
    // over takes the supply most pins need.
    void plan_banks()
    {
        int banks = 0;
        for (int i = 0; i < part_.package->n_pins; ++i)
            banks = std::max(banks, int(pin(i).bank) + 1);
        bank_supply_.assign(std::size_t(banks), 0);
        std::vector<int> setter(std::size_t(banks), -1);
        std::map<int, int> open;  // supply -> pins that need it and are not fixed
        for (std::size_t s = 0; s < work_.signals.size(); ++s) {
            const int need = supply_need(int(s));
            if (!need)
                continue;
            const int index = pin_of_[s];
            if (index < 0) {
                ++open[need];
                continue;
            }
            const int bank = pin(index).bank;
            auto& supply   = bank_supply_[std::size_t(bank)];
            if (supply && supply != need)
                throw LogicError(signal(int(s)).name + ": pin " + pin(index).name + " needs an I/O supply of " +
                                 volts(need) + ", " + signal(setter[std::size_t(bank)]).name + " in its bank " +
                                 volts(supply));
            supply                    = need;
            setter[std::size_t(bank)] = int(s);
        }
        std::vector<std::pair<int, int>> wanted;  // (-pins, supply)
        for (const auto& [need, n] : open)
            if (std::find(bank_supply_.begin(), bank_supply_.end(), need) == bank_supply_.end())
                wanted.emplace_back(-n, need);
        std::sort(wanted.begin(), wanted.end());
        auto free_cells = [&](int bank) {
            int n = 0;
            for (int i = 0; i < part_.package->n_pins; ++i)
                n += pin(i).kind == LC4K_PAD_IO && !pin(i).input_only && pin(i).bank == bank &&
                     pin_signal_[std::size_t(i)] < 0;
            return n;
        };
        for (const auto& [n, need] : wanted) {
            int best = -1;
            for (int b = 0; b < banks; ++b)
                if (!bank_supply_[std::size_t(b)] && (best < 0 || free_cells(b) > free_cells(best)))
                    best = b;
            if (best < 0) {
                std::set<int> all(bank_supply_.begin(), bank_supply_.end());
                for (const auto& entry : open)
                    all.insert(entry.first);
                std::string list;
                for (auto it = all.rbegin(); it != all.rend(); ++it)
                    list += (list.empty() ? "" : ", ") + volts(*it);
                throw LogicError("the pins need " + std::to_string(all.size()) + " I/O supplies (" + list + ") where " +
                                 part_.part_name() + " has " + std::to_string(banks) +
                                 " I/O banks: the design does not fit");
            }
            bank_supply_[std::size_t(best)] = need;
        }
        int most = 0, common = 0;
        for (const auto& [need, n] : open)
            if (n > most) {
                most   = n;
                common = need;
            }
        for (auto& supply : bank_supply_)
            if (!supply)
                supply = common;
    }

    static std::string volts(int tenths)
    {
        return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " V";
    }

    // A register or latch whose data is an input pin takes its data
    // straight from the pad of the pin, when the pin is fixed and the
    // macrocell of its I/O cell is free for it: the input register of the
    // I/O cell. Its clock, clock enable and initialization are those of
    // any macrocell. It needs no product term and no GLB input for the
    // data, and its setup time at the pin is shorter. One register per
    // pin.
    void pair_inputs()
    {
        if (!options_.input_registers)
            return;
        std::set<int> taken;  // macrocells fixed to a cell
        for (const auto& cell : cells_)
            if (cell.fixed_glb >= 0 && cell.fixed_slot >= 0)
                taken.insert(cell.fixed_glb * mcs + cell.fixed_slot);
        for (auto& cell : cells_) {
            const bool stores = cell.storage == Storage::DRegister || cell.storage == Storage::TRegister ||
                                cell.storage == Storage::Latch;
            if (!stores || cell.invert || !cell.sum.empty() || !cell.pt0 || cell.pt0->size() != 1 ||
                (*cell.pt0)[0].negated)
                continue;
            const auto& net = work_.nets[std::size_t((*cell.pt0)[0].net)];
            const int index = pin_of_[std::size_t(net.signal)];
            if (net.kind != NetKind::Pad || signal(net.signal).has_logic() || index < 0 ||
                pin(index).kind != LC4K_PAD_IO)
                continue;
            const int at = int(pin(index).index), g = at / mcs, slot = at % mcs;
            if (taken.count(at) || (cell.fixed_glb >= 0 && cell.fixed_glb != g) ||
                (cell.fixed_slot >= 0 && cell.fixed_slot != slot) ||
                (cell.fixed_io >= 0 && !reaches(slot, cell.fixed_io)))
                continue;
            taken.insert(at);
            cell.input_register = net.signal;
            cell.pt0.reset();
            cell.fixed_glb  = g;
            cell.fixed_slot = slot;
        }
    }

    // The package pin of an I/O cell, or -1.
    int pin_of_io(int io) const
    {
        for (int i = 0; i < part_.package->n_pins; ++i)
            if (pin(i).kind == LC4K_PAD_IO && int(pin(i).index) == io)
                return i;
        return -1;
    }

    // Outputs that share an output enable read a global enable: an input
    // at a GOE pin, else a line of the OE bus. The enables of the most
    // outputs come first; the others keep term 4.
    void plan_enables()
    {
        enables_.clear();
        std::map<Term, int> group;
        for (int c = 0; c < int(cells_.size()); ++c) {
            auto& cell = cells_[std::size_t(c)];
            cell.goe   = -1;
            if (!cell.output || !cell.output_enable || cell.output_enable->is_false())
                continue;
            const auto found = group.emplace(*cell.output_enable, int(enables_.size()));
            if (found.second)
                enables_.push_back(Enable{*cell.output_enable, {}, -1, -1, -1});
            enables_[std::size_t(found.first->second)].cells.push_back(c);
        }
        std::vector<int> order(enables_.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return enables_[std::size_t(a)].cells.size() > enables_[std::size_t(b)].cells.size();
        });
        // The LC4032 has GOE2 and GOE3 at its pins and two bus lines; the
        // others can take GOE0 and GOE1 from their pins or the bus.
        const bool two = die_.n_glbs == 2;
        const std::vector<std::pair<int, int>> pin_lines =
            two ? std::vector<std::pair<int, int>>{{2, die_.goe_cell[0]}, {3, die_.goe_cell[1]}}
                : std::vector<std::pair<int, int>>{{0, die_.goe_cell[0]}, {1, die_.goe_cell[1]}};
        const std::vector<int> bus_lines = two ? std::vector<int>{0, 1} : std::vector<int>{0, 1, 2, 3};
        unsigned used                    = 0;
        for (int e : order) {
            auto& enable = enables_[std::size_t(e)];
            if (enable.term.negated || enable.term.product.size() != 1)
                continue;
            const auto& net = work_.nets[std::size_t(enable.term.product[0].net)];
            const int s     = net.signal;
            if (net.kind != NetKind::Pad || signal(s).has_logic())
                continue;
            for (const auto& [line, io] : pin_lines) {
                const int index = pin_of_io(io);
                if ((used & (1u << line)) || index < 0)
                    continue;
                if (pin_of_[std::size_t(s)] >= 0 && pin_of_[std::size_t(s)] != index)
                    continue;
                if (pin_signal_[std::size_t(index)] >= 0 && pin_signal_[std::size_t(index)] != s)
                    continue;
                if (pin_of_[std::size_t(s)] < 0)
                    take_pin(s, index);
                enable.line   = line;
                enable.signal = s;
                used |= 1u << line;
                break;
            }
        }
        for (int e : order) {
            auto& enable = enables_[std::size_t(e)];
            for (int line : bus_lines)
                if (enable.line < 0 && !(used & (1u << line))) {
                    enable.line = line;
                    used |= 1u << line;
                }
        }
        for (const auto& enable : enables_)
            for (int c : enable.cells)
                cells_[std::size_t(c)].goe = enable.line;
    }

    // ---- 5-PT fast path -----------------------------------------------
    // The pin of a combinatorial output can take the sum of the cluster of
    // its I/O cell's own macrocell directly, true or inverted, past the
    // logic allocator, the macrocell and the output routing. The macrocell
    // keeps the same function for the feedback.
    //
    // Outputs the design forces onto the fast path must be able to take it.
    void check_fast_paths() const
    {
        for (const auto& cell : cells_) {
            if (cell.fast_path != 1)
                continue;
            const auto& name = signal(cell.signal).name;
            std::string why;
            if (die_.ze)
                why = std::string("the ") + part_.device->name + " has none";
            else if (!cell.output)
                why = "it drives no pin";
            else if (cell.storage != Storage::Combinatorial)
                why = "it is not combinatorial";
            else if (cell.pt0 && !cell.sum.empty())
                why = "its function needs the XOR term";
            else if (int(cell.sum.size()) +
                         (cell.output_enable && !cell.output_enable->is_false() && cell.goe < 0 ? 1 : 0) >
                     5)
                why = "its terms do not fit in one cluster of 5";
            if (!why.empty())
                throw LogicError(name + " cannot take the 5-PT fast path: " + why);
        }
    }

    // Whether a fit lets the pin of a cell take the fast path: the cell
    // is an output in the macrocell of its I/O cell and its sum (or its
    // XOR term alone, which then joins the sum) lies in its own cluster,
    // which no other macrocell takes terms from.
    bool fast_path(const Cell& cell) const
    {
        if (die_.ze || !cell.output || cell.fast_path == 0 || cell.storage != Storage::Combinatorial || cell.glb < 0 ||
            cell.io != cell.index() || (cell.pt0 && !cell.sum.empty()))
            return false;
        const auto& plan = plans_[std::size_t(cell.glb)];
        return plan.steer[std::size_t(cell.slot)] == cell.slot && !plan.wide[std::size_t(cell.slot)] &&
               int(cell.sum.size()) <= 5 - popcount(cell.controls);
    }

    // Whether an output could take the fast path in a suitable place: the
    // terms of its function and of its output enable fit in one cluster.
    bool fast_candidate(const Cell& cell) const
    {
        if (die_.ze || !cell.output || cell.fast_path == 0 || cell.storage != Storage::Combinatorial ||
            (cell.pt0 && !cell.sum.empty()))
            return false;
        const bool oe = cell.output_enable && !cell.output_enable->is_false() && cell.goe < 0;
        return int(cell.sum.size()) + (cell.pt0 ? 1 : 0) + (oe ? 1 : 0) <= 5;
    }

    // Outputs that go to the macrocell of their I/O cell and keep their
    // cluster for the fast path: those the design forces onto it, and
    // for speed all that can take it.
    bool wants_fast_path(const Cell& cell) const { return cell.fast_path == 1 || (for_speed_ && fast_candidate(cell)); }

    // The clusters steered to the allocator of macrocell `slot`: its own
    // first, then the others in order. A sum fills them in this order, so
    // a sum that fits in its own cluster stays there.
    static std::vector<int> clusters_to(const GlbPlan& plan, int slot)
    {
        std::vector<int> clusters;
        if (plan.steer[std::size_t(slot)] == slot)
            clusters.push_back(slot);
        for (int k = 0; k < mcs; ++k)
            if (k != slot && plan.steer[std::size_t(k)] == slot)
                clusters.push_back(k);
        return clusters;
    }

    // The clock pin of an input, or -1.
    int clock_pin_of(int s) const
    {
        const int index = pin_of_[std::size_t(s)];
        return index >= 0 && pin(index).kind == LC4K_PAD_CLK ? pin(index).index : -1;
    }

    // ---- partition ----------------------------------------------------
    // The product terms a cell takes at most, its controls in its own
    // cluster included.
    int term_estimate(const Cell& cell) const
    {
        int n = int(cell.sum.size()) + (cell.pt0 ? 1 : 0);
        if (cell.clock && !(cell.clock_input >= 0 && clock_pin_of(cell.clock_input) >= 0))
            ++n;
        if (cell.enable || asynchronous(cell))
            ++n;
        if (cell.output_enable && cell.goe < 0)
            ++n;
        return n;
    }

    // The nets a cell needs as GLB inputs.
    std::set<int> inputs_of(const Cell& cell) const
    {
        auto nets = reads(cell, false);
        if (cell.clock_input >= 0 && clock_pin_of(cell.clock_input) >= 0 && cell.clock &&
            cell.clock->product.size() == 1) {
            const int net = cell.clock->product[0].net;
            bool other    = false;
            for (const auto* t : {&cell.enable, &cell.reset, &cell.preset, &cell.output_enable})
                if (*t && (t != &cell.output_enable || cell.goe < 0))
                    for (const auto& l : (*t)->product)
                        other |= l.net == net;
            for (const auto& p : cell.sum)
                for (const auto& l : p)
                    other |= l.net == net;
            if (cell.pt0)
                for (const auto& l : *cell.pt0)
                    other |= l.net == net;
            if (!other)
                nets.erase(net);
        }
        return nets;
    }

    // I/O cells of a GLB an output can use.
    int output_capacity(int g) const
    {
        int n = 0;
        for (int i = 0; i < part_.package->n_pins; ++i) {
            const auto& p = pin(i);
            if (p.kind == LC4K_PAD_IO && !p.input_only && int(p.index) / mcs == g) {
                const int s = pin_signal_[std::size_t(i)];
                if (s < 0 || signal(s).has_logic())
                    ++n;
            }
        }
        return n;
    }

    bool partition(int attempt)
    {
        const int n = int(cells_.size());
        forbidden_.resize(std::size_t(n));
        std::vector<std::vector<int>> needs(cells_.size());
        std::vector<int> terms(cells_.size()), clusters(cells_.size());
        // The controls of a register that a shared term of its GLB can
        // give: its clock and clock enable terms (one shared clock term),
        // its reset and preset (one shared init term). Each is a key; the
        // cells of a key in one GLB need one term for all of them.
        std::map<Term, int> key_of;
        std::vector<std::vector<int>> clock_keys(cells_.size()), init_keys(cells_.size());
        auto key = [&](const Term& term) { return key_of.emplace(term, int(key_of.size())).first->second; };
        for (int c = 0; c < n; ++c) {
            const auto& cell      = cells_[std::size_t(c)];
            const auto nets       = inputs_of(cell);
            needs[std::size_t(c)] = std::vector<int>(nets.begin(), nets.end());
            terms[std::size_t(c)] = term_estimate(cell);
            // A sum takes whole clusters of five terms.
            clusters[std::size_t(c)] = (int(cell.sum.size()) + 4) / 5;
            if (cell.storage == Storage::Combinatorial)
                continue;
            auto& ck = clock_keys[std::size_t(c)];
            if (cell.clock && !cell.clock->is_false() && !cell.clock->product.empty() &&
                !(cell.clock_input >= 0 && clock_pin_of(cell.clock_input) >= 0))
                ck.push_back(key(*cell.clock));
            if (cell.enable && !cell.enable->product.empty())
                ck.push_back(key(*cell.enable));
            auto& ik = init_keys[std::size_t(c)];
            for (const auto* t : {&cell.reset, &cell.preset})
                if (*t && !(*t)->product.empty())
                    ik.push_back(key(**t));
            std::sort(ck.begin(), ck.end());
            ck.erase(std::unique(ck.begin(), ck.end()), ck.end());
            std::sort(ik.begin(), ik.end());
            ik.erase(std::unique(ik.begin(), ik.end()), ik.end());
        }
        // The cells of each key, for the moves of whole groups.
        std::vector<std::vector<int>> key_cells(key_of.size());
        for (int c = 0; c < n; ++c) {
            for (int k : clock_keys[std::size_t(c)])
                key_cells[std::size_t(k)].push_back(c);
            for (int k : init_keys[std::size_t(c)])
                if (key_cells[std::size_t(k)].empty() || key_cells[std::size_t(k)].back() != c)
                    key_cells[std::size_t(k)].push_back(c);
        }
        struct Load
        {
            int cells = 0, outputs = 0, terms = 0, clusters = 0;
            int inputs = 0;          // nets with a reader
            std::vector<int> count;  // per net: the cells that read it
            std::vector<int> members;
            int controls = 0;  // control terms before sharing
            int weight   = 0;  // the weights of the nets with a reader
            std::map<int, int> clock_uses, init_uses;  // per key: its cells
            // The most cells one shared clock term serves, with the clock
            // keys `more` of one more cell.
            int shared_clock(const std::vector<int>& more = {}) const
            {
                int best = 0;
                for (const auto& [k, uses] : clock_uses)
                    best = std::max(best, uses);
                for (int k : more) {
                    const auto found = clock_uses.find(k);
                    best             = std::max(best, found == clock_uses.end() ? 1 : found->second + 1);
                }
                return best;
            }
            // The control terms of the GLB: one shared term serves all the
            // cells of its key.
            int control_terms() const
            {
                int best_init = 0;
                for (const auto& [k, uses] : init_uses)
                    best_init = std::max(best_init, uses);
                return controls - std::max(0, shared_clock() - 1) - std::max(0, best_init - 1);
            }
        };
        std::vector<Load> loads(static_cast<std::size_t>(glbs()));
        for (auto& load : loads)
            load.count.assign(work_.nets.size(), 0);
        std::vector<int> capacity(static_cast<std::size_t>(glbs()));
        int open_glbs = 0;  // GLBs with cells
        for (int g = 0; g < glbs(); ++g)
            capacity[std::size_t(g)] = output_capacity(g);
        const int term_limit    = 80 - 2 * std::min(squeeze_, 10);
        const int cluster_limit = mcs - std::min(squeeze_ / 4, 3);
        const int input_limit   = max_inputs - (squeeze_ > 3 ? 2 : 0);
        // The supplies of the banks of the free I/O cells of each GLB, and
        // the supply each output needs.
        std::vector<std::set<int>> glb_supplies(static_cast<std::size_t>(glbs()));
        for (int i = 0; i < part_.package->n_pins; ++i) {
            const auto& p = pin(i);
            if (p.kind == LC4K_PAD_IO && !p.input_only && pin_signal_[std::size_t(i)] < 0)
                glb_supplies[p.index / mcs].insert(bank_supply_[p.bank]);
        }
        std::vector<int> supply(cells_.size());
        for (std::size_t c = 0; c < cells_.size(); ++c)
            supply[c] = cells_[c].output ? supply_need(cells_[c].signal) : 0;
        // Room for a cell in a GLB, the inputs aside.
        auto room = [&](int c, int g) {
            const auto& cell = cells_[std::size_t(c)];
            const auto& load = loads[std::size_t(g)];
            if (forbidden_[std::size_t(c)].count(g) || (cell.fixed_glb >= 0 && cell.fixed_glb != g))
                return false;
            const int need = supply[std::size_t(c)];
            if (cell.fixed_io < 0 && need && !glb_supplies[std::size_t(g)].count(need))
                return false;
            if (load.cells >= mcs || (cell.output && load.outputs >= capacity[std::size_t(g)]))
                return false;
            // Spreading over `spread_` GLBs: no cell opens one more.
            if (spread_ && !load.cells && open_glbs >= spread_ && cell.fixed_glb != g)
                return false;
            // The registers the shared clock term serves take no term of
            // their own.
            const int shared = share_controls_ ? load.shared_clock(clock_keys[std::size_t(c)]) : 0;
            return load.terms + terms[std::size_t(c)] - shared <= term_limit &&
                   load.clusters + clusters[std::size_t(c)] <= cluster_limit;
        };
        auto added_inputs = [&](int c, int g) {
            int added = 0;
            for (int net : needs[std::size_t(c)])
                added += !loads[std::size_t(g)].count[std::size_t(net)];
            return added;
        };
        auto place = [&](int c, int g, int sign) {
            auto& load       = loads[std::size_t(g)];
            const auto& cell = cells_[std::size_t(c)];
            open_glbs += (sign > 0 && load.cells == 0) - (sign < 0 && load.cells == 1);
            load.cells += sign;
            load.outputs += cell.output ? sign : 0;
            load.terms += sign * terms[std::size_t(c)];
            load.clusters += sign * clusters[std::size_t(c)];
            for (int net : needs[std::size_t(c)]) {
                auto& count = load.count[std::size_t(net)];
                if (sign > 0 && count++ == 0) {
                    ++load.inputs;
                    load.weight += weight_[std::size_t(net)];
                } else if (sign < 0 && --count == 0) {
                    --load.inputs;
                    load.weight -= weight_[std::size_t(net)];
                }
            }
            auto uses = [&](std::map<int, int>& map, const std::vector<int>& keys) {
                for (int k : keys) {
                    load.controls += sign;
                    if ((map[k] += sign) == 0)
                        map.erase(k);
                }
            };
            uses(load.clock_uses, clock_keys[std::size_t(c)]);
            uses(load.init_uses, init_keys[std::size_t(c)]);
            if (sign > 0)
                load.members.push_back(c);
            else
                load.members.erase(std::find(load.members.begin(), load.members.end(), c));
            cells_[std::size_t(c)].glb = sign > 0 ? g : -1;
        };
        std::vector<int> order;
        for (int c = 0; c < n; ++c) {
            cells_[std::size_t(c)].glb = -1;
            if (cells_[std::size_t(c)].fixed_glb >= 0)
                place(c, cells_[std::size_t(c)].fixed_glb, 1);
            else
                order.push_back(c);
        }
        for (int g = 0; g < glbs(); ++g) {
            const auto& load = loads[std::size_t(g)];
            if (load.cells > mcs || load.outputs > capacity[std::size_t(g)])
                throw LogicError("the pins and nodes fixed in GLB " + glb_name(g) +
                                 " need more macrocells than it has: the design does not fit");
            if (load.inputs > max_inputs)
                throw LogicError("the pins and nodes fixed in GLB " + glb_name(g) + " read " +
                                 std::to_string(load.inputs) + " signals, more than its " +
                                 std::to_string(max_inputs) + " inputs: the design does not fit");
        }
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return needs[std::size_t(a)].size() + std::size_t(terms[std::size_t(a)]) >
                   needs[std::size_t(b)].size() + std::size_t(terms[std::size_t(b)]);
        });
        if (attempt > 0) {
            // Later attempts: another order, so that another partition comes up.
            std::shuffle(order.begin() + std::min<std::ptrdiff_t>(order.size(), attempt % 3), order.end(), random_);
        }
        const bool spread = options_.spread || spread_ || attempt % 2 == 1;
        // Inputs beyond what a GLB has cost far more than inputs.
        auto overflow = [&](int g) { return std::max(0, loads[std::size_t(g)].inputs - input_limit); };
        // How full the product terms of a GLB are, and what a cell adds:
        // its terms, and its sum again in whole clusters.
        auto fill_of     = [&](int c) { return terms[std::size_t(c)] + 5 * clusters[std::size_t(c)]; };
        auto fill        = [&](int g) { return loads[std::size_t(g)].terms + 5 * loads[std::size_t(g)].clusters; };
        int outputs_left = 0;
        for (int c : order)
            outputs_left += cells_[std::size_t(c)].output;
        auto cost = [&](int c, int g) {
            const auto& load = loads[std::size_t(g)];
            const int added  = added_inputs(c, g);
            const int over   = std::max(0, load.inputs + added - input_limit) - overflow(g);
            // A cell that is no output should leave the macrocells of a GLB
            // whose free pins outputs still need.
            const bool steals = !cells_[std::size_t(c)].output && outputs_left > 0 &&
                                mcs - load.cells <= capacity[std::size_t(g)] - load.outputs;
            // Packing: new inputs first, then the fuller GLB; spreading:
            // the emptier GLB, then new inputs.
            // Spreading for speed: the GLB whose product terms, counted
            // in whole clusters for the sums, stay fewest.
            const int base = spread_  ? (fill(g) + fill_of(c)) * 100 + load.cells * 10 + added
                             : spread ? (load.cells * 4 + load.terms / 4) * 100 + added
                                      : added * 1000 - (load.cells ? 50 : 0) + load.terms + load.cells;
            return over * 10000000 + (steals ? 1000000 : 0) + base;
        };
        // For speed with the criticality of an earlier fit, the first
        // attempt starts from the partition of that fit: the moves below
        // then only take what lowers the cost, the inputs first.
        if (attempt == 0 && earlier_partition()) {
            for (int c : order)
                place(c, earlier_->cells[std::size_t(c)].cell / mcs, 1);
            order.clear();
        }
        // Each cell in turn to the GLB that suits it best; inputs may run
        // over, the moves below repair that.
        for (int c : order) {
            int best = -1, best_cost = 0;
            for (int g = 0; g < glbs(); ++g) {
                if (!room(c, g))
                    continue;
                const int k = cost(c, g);
                if (best < 0 || k < best_cost) {
                    best      = g;
                    best_cost = k;
                }
            }
            if (best < 0 && !forbidden_[std::size_t(c)].empty()) {
                // The GLBs earlier fits kept it out of are all it has left.
                forbidden_[std::size_t(c)].clear();
                for (int g = 0; g < glbs(); ++g)
                    if (room(c, g) && (best < 0 || cost(c, g) < best_cost)) {
                        best      = g;
                        best_cost = cost(c, g);
                    }
            }
            if (best < 0 && share_controls_) {
                // No GLB has room: a cell placed before moves on to another
                // GLB to make room, the move that costs least.
                int evict = -1, evict_to = -1;
                long evict_cost = 0;
                for (int g = 0; g < glbs(); ++g) {
                    const std::vector<int> members = loads[std::size_t(g)].members;  // a copy: place() edits it
                    for (int d : members) {
                        if (cells_[std::size_t(d)].fixed_glb >= 0)
                            continue;
                        place(d, g, -1);
                        if (room(c, g)) {
                            const long k = cost(c, g);
                            for (int h = 0; h < glbs(); ++h)
                                if (h != g && room(d, h) && (evict < 0 || k + cost(d, h) < evict_cost)) {
                                    evict      = d;
                                    evict_to   = h;
                                    best       = g;
                                    evict_cost = k + cost(d, h);
                                }
                        }
                        place(d, g, 1);
                    }
                }
                if (evict >= 0) {
                    place(evict, best, -1);
                    place(evict, evict_to, 1);
                }
            }
            if (best < 0) {
                partition_failure_ = signal(cells_[std::size_t(c)].signal).name +
                                     " finds no GLB with room for it: the design does not fit " + part_.part_name();
                return false;
            }
            place(c, best, 1);
            outputs_left -= cells_[std::size_t(c)].output;
        }
        // Moves and swaps of cells between GLBs that lower the inputs beyond
        // what the GLBs have, then the inputs in use and the control terms.
        // For speed, at the same cost, the GLBs read the critical nets: the
        // fewer GLBs read a critical net, the shorter its paths. The sum of
        // the weights of all GLBs counts every reader GLB of every net.
        auto glb_cost = [&](int g) {
            const auto& load = loads[std::size_t(g)];
            const long long controls = share_controls_ ? load.control_terms() : 0;
            // Spreading for speed: the terms as even as they go, then the
            // control terms and the inputs.
            if (spread_)
                return overflow(g) * (1LL << 30) + (fill(g) * 1LL * fill(g)) * 64 + controls * 32 + load.inputs;
            return (overflow(g) * 1000LL + load.inputs + controls) * 1024 + load.weight;
        };
        auto try_move = [&](int c, int to) {
            const int from   = cells_[std::size_t(c)].glb;
            const long long before = glb_cost(from) + glb_cost(to);
            place(c, from, -1);
            long long gain = 0;
            if (room(c, to)) {
                place(c, to, 1);
                gain = before - glb_cost(from) - glb_cost(to);
                place(c, to, -1);
            }
            place(c, from, 1);
            return gain;
        };
        auto try_swap = [&](int c, int d) {
            const int a = cells_[std::size_t(c)].glb, b = cells_[std::size_t(d)].glb;
            const long long before = glb_cost(a) + glb_cost(b);
            place(c, a, -1);
            place(d, b, -1);
            long long gain = 0;
            if (room(c, b) && room(d, a)) {
                place(c, b, 1);
                place(d, a, 1);
                gain = before - glb_cost(a) - glb_cost(b);
                place(c, b, -1);
                place(d, a, -1);
            }
            place(c, a, 1);
            place(d, b, 1);
            return gain;
        };
        long budget = 4000000;  // evaluations, to bound the time on the largest parts
        // A group: the cells of a control key that the design does not fix
        // to a GLB. Moving all those of GLB `from` (or of every GLB but
        // `to`, when `from` is -1) to `to` lets one shared term serve them.
        auto try_group = [&](const std::vector<int>& group, int from, int to) {
            std::vector<int> moving;
            std::set<int> touched{to};
            for (int c : group) {
                const int g = cells_[std::size_t(c)].glb;
                if (g != to && (from < 0 || g == from) && cells_[std::size_t(c)].fixed_glb < 0) {
                    moving.push_back(c);
                    touched.insert(g);
                }
            }
            if (moving.empty())
                return std::make_pair(0LL, moving);
            long long before = 0;
            for (int g : touched)
                before += glb_cost(g);
            std::vector<int> origin;
            for (int c : moving) {
                origin.push_back(cells_[std::size_t(c)].glb);
                place(c, origin.back(), -1);
            }
            std::size_t placed = 0;
            while (placed < moving.size() && room(moving[placed], to))
                place(moving[placed++], to, 1);
            long long gain = 0;
            if (placed == moving.size()) {
                long long after = 0;
                for (int g : touched)
                    after += glb_cost(g);
                gain = before - after;
            }
            while (placed > 0)
                place(moving[--placed], to, -1);
            for (std::size_t i = 0; i < moving.size(); ++i)
                place(moving[i], origin[i], 1);
            return std::make_pair(gain, moving);
        };
        auto group_moves = [&]() {
            bool improved = false;
            for (const auto& group : key_cells) {
                if (group.size() < 2)
                    continue;
                std::set<int> held;
                for (int c : group)
                    held.insert(cells_[std::size_t(c)].glb);
                if (held.size() < 2)
                    continue;
                long long best_gain = 0;
                int best_from = -1, best_to = -1;
                for (int to = 0; to < glbs(); ++to)
                    for (int from = -1; from < glbs(); ++from) {
                        if (from == to || (from >= 0 && !held.count(from)) || budget-- <= 0)
                            continue;
                        const long long gain = try_group(group, from, to).first;
                        if (gain > best_gain) {
                            best_gain = gain;
                            best_from = from;
                            best_to   = to;
                        }
                    }
                if (best_to < 0)
                    continue;
                const auto moving = try_group(group, best_from, best_to).second;
                for (int c : moving) {
                    place(c, cells_[std::size_t(c)].glb, -1);
                    place(c, best_to, 1);
                }
                improved = true;
            }
            return improved;
        };
        std::vector<int> movable = std::move(order);
        if (movable.empty())
            for (int c = 0; c < n; ++c)
                if (cells_[std::size_t(c)].fixed_glb < 0)
                    movable.push_back(c);
        for (int pass = 0; pass < 12 && budget > 0; ++pass) {
            bool improved = share_controls_ && group_moves();
            for (int c : movable) {
                const int from = cells_[std::size_t(c)].glb;
                // Only a cell that reads a net no other cell of its GLB reads,
                // or that has controls, can lower the cost by leaving.
                int unique = 0;
                for (int net : needs[std::size_t(c)])
                    unique += loads[std::size_t(from)].count[std::size_t(net)] == 1;
                if (!unique && !overflow(from) && !spread_ &&
                    (!share_controls_ || (clock_keys[std::size_t(c)].empty() && init_keys[std::size_t(c)].empty())))
                    continue;
                long long best_gain = 0;
                int best_g = -1, best_d = -1;
                for (int g = 0; g < glbs(); ++g) {
                    if (g == from || (!spread && loads[std::size_t(g)].cells == 0))
                        continue;
                    --budget;
                    const long long gain = try_move(c, g);
                    if (gain > best_gain) {
                        best_gain = gain;
                        best_g    = g;
                        best_d    = -1;
                    }
                    for (int d : loads[std::size_t(g)].members) {
                        if (cells_[std::size_t(d)].fixed_glb >= 0)
                            continue;
                        --budget;
                        const long long swap_gain = try_swap(c, d);
                        if (swap_gain > best_gain) {
                            best_gain = swap_gain;
                            best_g    = g;
                            best_d    = d;
                        }
                    }
                }
                if (best_g < 0)
                    continue;
                place(c, from, -1);
                if (best_d >= 0) {
                    place(best_d, best_g, -1);
                    place(best_d, from, 1);
                }
                place(c, best_g, 1);
                improved = true;
            }
            if (!improved)
                break;
        }
        for (int g = 0; g < glbs(); ++g)
            if (overflow(g)) {
                partition_failure_ = "GLB " + glb_name(g) + " needs " +
                                     std::to_string(loads[std::size_t(g)].inputs) + " inputs where " +
                                     std::to_string(input_limit) + " route: the design does not fit " +
                                     part_.part_name();
                return false;
            }
        // The GLBs whose shared output enable terms drive the OE bus: each
        // where its term adds the fewest inputs. An enable no GLB has the
        // inputs for goes back to term 4 of its outputs.
        std::vector<char> hosting(static_cast<std::size_t>(glbs()));
        for (auto& enable : enables_) {
            enable.host = -1;
            if (enable.line < 0 || enable.signal >= 0)
                continue;
            int best = -1, best_added = 0;
            for (int g = 0; g < glbs(); ++g) {
                if (hosting[std::size_t(g)])
                    continue;
                int added = 0;
                for (const auto& l : enable.term.product)
                    added += !loads[std::size_t(g)].count[std::size_t(l.net)];
                if (loads[std::size_t(g)].inputs + added > input_limit)
                    continue;
                if (best < 0 || added < best_added) {
                    best       = g;
                    best_added = added;
                }
            }
            if (best < 0) {
                enable.line = -1;
                for (int c : enable.cells)
                    cells_[std::size_t(c)].goe = -1;
                partition_failure_ = "no GLB has the inputs for the output enable of " +
                                     signal(cells_[std::size_t(enable.cells[0])].signal).name +
                                     ": the design does not fit " + part_.part_name();
                return false;
            }
            enable.host                 = best;
            hosting[std::size_t(best)] = 1;
            for (const auto& l : enable.term.product)
                if (loads[std::size_t(best)].count[std::size_t(l.net)]++ == 0)
                    ++loads[std::size_t(best)].inputs;
        }
        return true;
    }

    // ---- GLB allocation -----------------------------------------------
    // Steering of the clusters: for every cluster the macrocell its sum
    // goes to, -2, 0, +1 or -1 off, such that every allocator gets the
    // terms `need` asks for, from clusters with `avail` terms each. The
    // clusters `own` names stay with their own macrocell.
    static std::optional<std::array<int, mcs>> steer(const std::array<int, mcs>& need,
                                                     const std::array<int, mcs>& avail,
                                                     const std::array<bool, mcs>& own)
    {
        for (int n : need)
            if (n > max_sum)
                return std::nullopt;
        // seen[c][a][b][d]: no solution from cluster c with the allocators
        // c - 2, c - 1, c still needing a, b, d.
        std::vector<char> seen(std::size_t(mcs) * 21 * 21 * 21);
        std::array<int, mcs> choice{};
        static const int offsets[4]                   = {0, 1, -1, -2};
        std::function<bool(int, int, int, int)> solve = [&](int c, int a, int b, int d) -> bool {
            if (c == mcs)
                return a == 0 && b == 0 && d == 0;
            const std::size_t key =
                ((std::size_t(c) * 21 + std::size_t(a)) * 21 + std::size_t(b)) * 21 + std::size_t(d);
            if (seen[key])
                return false;
            int rem[4] = {a, b, d, c + 1 < mcs ? need[std::size_t(c + 1)] : 0};
            for (int offset : offsets) {
                const int target = c + offset;
                if (target < 0 || target >= mcs || (offset != 0 && own[std::size_t(c)]))
                    continue;
                int r[4]   = {rem[0], rem[1], rem[2], rem[3]};
                auto& slot = r[target - (c - 2)];
                slot       = std::max(0, slot - avail[std::size_t(c)]);
                if (r[0] != 0)
                    continue;
                choice[std::size_t(c)] = target;
                if (solve(c + 1, r[1], r[2], r[3]))
                    return true;
            }
            seen[key] = 1;
            return false;
        };
        if (!solve(0, 0, 0, need[0]))
            return std::nullopt;
        return choice;
    }

    // The controls of a cell once the shared terms of its GLB are known:
    // which of its terms 0-4 they take.
    bool assign_controls(Cell& cell, const GlbPlan& plan) const
    {
        cell.controls = 0;
        cell.control_terms.fill(std::nullopt);
        auto use = [&](int k, const Term& term) {
            if (cell.controls & (1u << k))
                return false;
            cell.controls |= 1u << k;
            cell.control_terms[std::size_t(k)] = term;
            return true;
        };
        if (cell.pt0)
            use(0, Term{*cell.pt0, false});
        cell.clock_kind  = ClockKind::Ground;
        cell.enable_kind = EnableKind::Always;
        cell.init_kind   = InitKind::SharedZero;
        cell.init_set    = false;
        cell.init_term.reset();
        cell.async_term.reset();
        const bool storage = cell.storage != Storage::Combinatorial;
        if (storage) {
            const int clk    = cell.clock_input >= 0 ? clock_pin_of(cell.clock_input) : -1;
            cell.block_clock = -1;
            if (clk >= 0)
                for (int b = 0; b < 4; ++b)
                    if (block_clock_value(plan, b) == std::make_pair(clk, cell.clock_input_low))
                        cell.block_clock = b;
            if (cell.block_clock >= 0)
                cell.clock_kind = ClockKind::Block;
            else if (cell.clock->is_false())
                cell.clock_kind = ClockKind::Ground;
            else if (plan.shared_clock && *plan.shared_clock == *cell.clock)
                cell.clock_kind = ClockKind::Shared;
            else {
                cell.clock_kind = ClockKind::Term;
                use(1, Term{cell.clock->product, false});
            }
            // Set and reset: one by term 3 or the shared term, the other
            // by term 2, which drives the complement of the init state.
            std::optional<Term> init, other;
            bool set = false;
            if (cell.power_up >= 0) {
                // The power-up state is the initialization state: its
                // control initializes, the other one is asynchronous.
                set   = cell.power_up == 1;
                init  = set ? cell.preset : cell.reset;
                other = set ? cell.reset : cell.preset;
                if (init && plan.shared_init && *plan.shared_init == *init)
                    cell.init_kind = InitKind::Shared;
                else if (init)
                    cell.init_kind = InitKind::Pt3;
                else
                    cell.init_kind = plan.shared_init ? InitKind::Pt3Zero : InitKind::SharedZero;
            } else if (cell.reset && plan.shared_init && *plan.shared_init == *cell.reset) {
                cell.init_kind = InitKind::Shared;
                other          = cell.preset;
            } else if (cell.preset && plan.shared_init && *plan.shared_init == *cell.preset) {
                cell.init_kind = InitKind::Shared;
                set            = true;
                other          = cell.reset;
            } else if (cell.reset || cell.preset) {
                cell.init_kind = InitKind::Pt3;
                set            = !cell.reset;
                init           = cell.reset ? cell.reset : cell.preset;
                other          = cell.reset ? cell.preset : std::nullopt;
            } else {
                cell.init_kind = plan.shared_init ? InitKind::Pt3Zero : InitKind::SharedZero;
            }
            cell.init_set = set;
            if (cell.init_kind == InitKind::Pt3) {
                if (init->negated) {
                    // Term 3 has no polarity: a complemented term needs the
                    // shared term or a node.
                    return false;
                }
                cell.init_term = init;
                use(3, *init);
            } else if (cell.init_kind == InitKind::Pt3Zero) {
                use(3, Term{{}, true});
            }
            if (other) {
                if (other->negated)
                    return false;
                cell.async_term = other;
                if (!use(2, *other))
                    return false;
            }
            if (cell.enable) {
                if (plan.shared_clock && *plan.shared_clock == *cell.enable)
                    cell.enable_kind = EnableKind::Shared;
                else {
                    cell.enable_kind = EnableKind::Term;
                    if (!use(2, Term{cell.enable->product, false}))
                        return false;
                }
            }
        }
        if (cell.output_enable && !cell.output_enable->is_false() && cell.goe < 0)
            use(4, Term{cell.output_enable->product, false});
        return true;
    }

    // Whether a register has an asynchronous control in term 2 besides its
    // initialization.
    static bool asynchronous(const Cell& cell)
    {
        if (cell.power_up >= 0)
            return bool(cell.power_up ? cell.reset : cell.preset);
        return cell.reset && cell.preset;
    }

    // Block clock b of a plan as (clock pin, complemented).
    static std::pair<int, bool> block_clock_value(const GlbPlan& plan, int b)
    {
        const int pair = b / 2, v = plan.bclk[pair];
        const int a = 2 * pair, c = 2 * pair + 1;
        if (b % 2 == 0)
            return v & 1 ? std::make_pair(a, false) : std::make_pair(c, true);
        return v & 2 ? std::make_pair(c, false) : std::make_pair(a, true);
    }

    // The shared terms and block clocks of a GLB.
    void plan_controls(GlbPlan& plan)
    {
        // Block clocks: for each pair of clock pins the setting that serves
        // the most registers.
        std::map<std::pair<int, bool>, int> wanted;
        for (int c : plan.cells) {
            const auto& cell = cells_[std::size_t(c)];
            if (cell.storage == Storage::Combinatorial || cell.clock_input < 0)
                continue;
            const int clk = clock_pin_of(cell.clock_input);
            if (clk >= 0)
                ++wanted[{clk, cell.clock_input_low}];
        }
        for (int pair = 0; pair < 2; ++pair) {
            int best = 3, best_count = -1;
            for (int v = 3; v >= 0; --v) {
                GlbPlan probe;
                probe.bclk[pair] = v;
                std::set<std::pair<int, bool>> served;
                for (int b = 2 * pair; b < 2 * pair + 2; ++b)
                    served.insert(block_clock_value(probe, b));
                int count = 0;
                for (const auto& value : served)
                    if (auto f = wanted.find(value); f != wanted.end())
                        count += f->second;
                if (count > best_count) {
                    best       = v;
                    best_count = count;
                }
            }
            plan.bclk[pair] = best;
        }
        // The shared clock term: the clock or clock enable term most cells
        // use, among those the block clocks do not give.
        std::map<Term, int> clocks;
        for (int c : plan.cells) {
            const auto& cell = cells_[std::size_t(c)];
            if (cell.storage == Storage::Combinatorial)
                continue;
            const int clk = cell.clock_input >= 0 ? clock_pin_of(cell.clock_input) : -1;
            bool block    = false;
            for (int b = 0; b < 4 && clk >= 0; ++b)
                block |= block_clock_value(plan, b) == std::make_pair(clk, cell.clock_input_low);
            if (!block && cell.clock && !cell.clock->is_false())
                ++clocks[*cell.clock];
            // A register with both a reset and a preset has term 2 for one
            // of them: its clock enable must be the shared term.
            if (cell.enable)
                clocks[*cell.enable] += asynchronous(cell) ? 1000 : 1;
        }
        plan.shared_clock.reset();
        int best = 0;
        for (const auto& [term, count] : clocks)
            if (count > best) {
                best              = count;
                plan.shared_clock = term;
            }
        // The shared init term: the reset or preset most registers use, when
        // that saves more terms than the registers without one lose.
        std::map<Term, int> inits;
        int bare = 0;
        for (int c : plan.cells) {
            const auto& cell = cells_[std::size_t(c)];
            if (cell.storage == Storage::Combinatorial)
                continue;
            if (cell.power_up >= 0) {
                // Only the control of its power-up state can initialize it.
                if (const auto& init = cell.power_up ? cell.preset : cell.reset)
                    ++inits[*init];
                else
                    ++bare;
                continue;
            }
            if (!cell.reset && !cell.preset)
                ++bare;
            if (cell.reset)
                ++inits[*cell.reset];
            if (cell.preset && !(cell.reset && *cell.reset == *cell.preset))
                ++inits[*cell.preset];
        }
        plan.shared_init.reset();
        best        = 0;
        bool needed = false;  // a register whose term 3 cannot take its init
        for (int c : plan.cells) {
            const auto& cell = cells_[std::size_t(c)];
            needed |= cell.storage != Storage::Combinatorial &&
                      ((cell.reset && cell.reset->negated) || (cell.preset && cell.preset->negated));
        }
        for (const auto& [term, count] : inits)
            if (count > best && (count > bare || needed || term.negated)) {
                best             = count;
                plan.shared_init = term;
            }
    }

    // The I/O cells that outputs of GLB g may take: those of pins the
    // design leaves open.
    std::vector<int> free_io_of(int g) const
    {
        std::vector<int> free_io;
        for (int i = 0; i < part_.package->n_pins; ++i) {
            const auto& p = pin(i);
            if (p.kind == LC4K_PAD_IO && !p.input_only && int(p.index) / mcs == g && pin_signal_[std::size_t(i)] < 0)
                free_io.push_back(int(p.index));
        }
        return free_io;
    }

    // Whether the output routing of macrocell `slot` reaches I/O cell `io`.
    bool reaches(int slot, int io) const { return (slot - int(die_.orp_base[io % mcs]) + 2 * mcs) % mcs < 8; }

    // The SuperWIDE step of each term of the sum of a placed cell: the
    // terms fill the allocator of its macrocell first, then those of its
    // helpers.
    std::vector<int> term_steps(const GlbPlan& plan, const Cell& cell) const
    {
        std::vector<int> steps;
        std::vector<int> allocators{cell.slot};
        for (int h = (cell.slot + mcs - 4) % mcs; plan.wide[std::size_t(h)] && h != cell.slot; h = (h + mcs - 4) % mcs)
            allocators.push_back(h);
        for (std::size_t step = 0; step < allocators.size(); ++step)
            for (int k : clusters_to(plan, allocators[step])) {
                const int owner         = plan.at[std::size_t(k)];
                const unsigned controls = owner >= 0 ? cells_[std::size_t(owner)].controls : 0;
                for (int term = 0; term < 5 && steps.size() < cell.sum.size(); ++term)
                    if (!(controls & (1u << term)))
                        steps.push_back(int(step));
            }
        return steps;
    }

    // When the data of a placed cell settles at its output, roughly: the
    // terms of its sum with their SuperWIDE steps, then the fast path, or
    // the macrocell and, off its own I/O cell, the output routing.
    int cell_delay(const GlbPlan& plan, std::size_t c) const
    {
        const auto& cell = cells_[c];
        const auto& t    = options_.speed->t;
        const auto steps = term_steps(plan, cell);
        int latest       = 0;
        for (std::size_t i = 0; i < steps.size(); ++i) {
            const int arrival = term_arrival_.size() > c && i < term_arrival_[c].size() ? term_arrival_[c][i] : 0;
            latest            = std::max(latest, std::max(arrival, 0) + steps[i] * t[T_EXP]);
        }
        if (fast_path(cell))
            return latest + t[T_PDB];
        int delay = latest + t[T_MCELL] + t[T_PDI];
        if (cell.output && cell.io != cell.index())
            delay += t[T_ORP];
        return delay;
    }

    // The latest a cell of a placed GLB settles, and the sum over them.
    std::pair<int, int> glb_delay(const GlbPlan& plan) const
    {
        std::pair<int, int> delay{0, 0};
        for (int c : plan.cells) {
            const int d = cell_delay(plan, std::size_t(c));
            delay.first = std::max(delay.first, d);
            delay.second += d;
        }
        return delay;
    }

    // A bound below glb_delay: every sum in as few SuperWIDE steps as its
    // terms allow, every output in the macrocell of its I/O cell.
    int glb_bound(const GlbPlan& plan) const
    {
        const auto& t = options_.speed->t;
        int bound     = 0;
        for (int c : plan.cells) {
            const auto& cell = cells_[std::size_t(c)];
            int latest       = 0;
            for (std::size_t i = 0; i < cell.sum.size(); ++i) {
                const int arrival = term_arrival_.size() > std::size_t(c) && i < term_arrival_[std::size_t(c)].size()
                                        ? term_arrival_[std::size_t(c)][i]
                                        : 0;
                latest            = std::max(latest, std::max(arrival, 0) + int(i / max_sum) * t[T_EXP]);
            }
            bound = std::max(bound, latest + (wants_fast_path(cell) ? std::min(t[T_PDB], t[T_MCELL] + t[T_PDI])
                                                                    : t[T_MCELL] + t[T_PDI]));
        }
        return bound;
    }

    // Places the cells of a GLB in its macrocells and steers the clusters.
    bool allocate(int g, int attempts)
    {
        auto& plan = plans_[std::size_t(g)];
        plan.cells.clear();
        for (int c = 0; c < int(cells_.size()); ++c)
            if (cells_[std::size_t(c)].glb == g)
                plan.cells.push_back(c);
        plan.at.fill(-1);
        plan.wide.fill(false);
        plan_controls(plan);
        plan.shared_oe.reset();
        plan.oe_bus = 0;
        for (const auto& enable : enables_)
            if (enable.host == g) {
                plan.shared_oe = enable.term.product;
                plan.oe_bus |= 1u << enable.line;
            }
        for (int c : plan.cells)
            if (!assign_controls(cells_[std::size_t(c)], plan)) {
                control_failure_ = c;
                return false;
            }
        const auto free_io     = free_io_of(g);
        std::vector<int> order = plan.cells;
        auto need_of           = [&](int c) { return int(cells_[std::size_t(c)].sum.size()); };
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            const auto& x = cells_[std::size_t(a)];
            const auto& y = cells_[std::size_t(b)];
            if ((x.fixed_slot >= 0) != (y.fixed_slot >= 0))
                return x.fixed_slot >= 0;
            if ((x.fixed_io >= 0) != (y.fixed_io >= 0))
                return x.fixed_io >= 0;
            return need_of(a) > need_of(b);
        });
        auto reaches = [&](int slot, int io) { return this->reaches(slot, io); };
        struct Best
        {
            std::pair<int, int> delay;
            GlbPlan plan;
            std::vector<std::pair<int, int>> places;  // per cell of the plan: slot and I/O cell
        };
        std::optional<Best> best;
        int found = 0;
        for (int attempt = 0; attempt < attempts; ++attempt) {
            // How many SuperWIDE helpers a sum gets: the terms its own
            // allocator keeps, and the terms a helper gives, vary between
            // attempts.
            static const int keeps[3] = {20, 15, 10};
            const int keep            = keeps[attempt % 3];
            const int give            = attempt % 2 ? 15 : 20;
            auto helpers_for          = [&](int c) {
                const int need = need_of(c);
                if (need <= keep)
                    return 0;
                return std::min(3, (need - keep + give - 1) / give);
            };
            std::array<int, mcs> at;
            at.fill(-1);
            std::array<int, mcs> reserved;  // slots whose allocator helps the cell in that slot
            reserved.fill(-1);
            std::vector<int> ranked = order;
            std::stable_sort(ranked.begin(), ranked.end(), [&](int a, int b) {
                // Fixed cells, then sums with helpers, then the rest; cells
                // without a sum last, for the helper slots.
                auto rank = [&](int c) {
                    const auto& cell = cells_[std::size_t(c)];
                    if (cell.fixed_slot >= 0)
                        return 0;
                    if (wants_fast_path(cell))
                        return 1;
                    if (helpers_for(c))
                        return 2;
                    if (cell.fixed_io >= 0)
                        return 3;
                    return need_of(c) ? 4 : 5;
                };
                return rank(a) < rank(b);
            });
            bool placed = true;
            for (int c : ranked) {
                auto& cell        = cells_[std::size_t(c)];
                const int h       = helpers_for(c);
                const bool no_sum = need_of(c) == 0;
                // A helper slot holds nothing or a cell without a sum.
                auto helper_ok = [&](int slot) {
                    if (reserved[std::size_t(slot)] >= 0)
                        return false;
                    return at[std::size_t(slot)] < 0 || need_of(at[std::size_t(slot)]) == 0;
                };
                // The fast path takes the macrocell of the output's I/O cell.
                auto fast_slot = [&](int s) {
                    const int io = mcs * g + s;
                    return cell.fixed_io >= 0 ? io == cell.fixed_io
                                              : std::find(free_io.begin(), free_io.end(), io) != free_io.end();
                };
                std::vector<int> slots;
                for (int s = 0; s < mcs; ++s) {
                    if (at[std::size_t(s)] >= 0)
                        continue;
                    if (cell.fixed_slot >= 0 && s != cell.fixed_slot)
                        continue;
                    if (cell.fixed_io >= 0 && !reaches(s, cell.fixed_io))
                        continue;
                    if (cell.fast_path == 1 && !fast_slot(s))
                        continue;
                    if (reserved[std::size_t(s)] >= 0 && !no_sum)
                        continue;
                    bool ok = true;
                    for (int k = 1; k <= h && ok; ++k)
                        ok = helper_ok((s - 4 * k + 2 * mcs) % mcs);
                    if (ok)
                        slots.push_back(s);
                }
                if (slots.empty() && h > 0) {
                    // No room for the helpers: place it without them.
                    for (int s = 0; s < mcs; ++s)
                        if (at[std::size_t(s)] < 0 && reserved[std::size_t(s)] < 0 &&
                            (cell.fixed_slot < 0 || s == cell.fixed_slot) &&
                            (cell.fixed_io < 0 || reaches(s, cell.fixed_io)) && (cell.fast_path != 1 || fast_slot(s)))
                            slots.push_back(s);
                }
                if (slots.empty()) {
                    placed = false;
                    break;
                }
                // Room for a sum: free neighbours whose clusters it can take.
                auto room = [&](int s) {
                    int r = 0;
                    for (int k = s - 1; k <= s + 2; ++k)
                        if (k >= 0 && k < mcs && k != s && at[std::size_t(k)] < 0)
                            r += 5;
                    if (s == 0 || s == 14)
                        r -= 5;
                    if (s == 15)
                        r -= 10;
                    return r;
                };
                int pick = slots[0];
                if (attempt < 3) {
                    int best = -100000;
                    for (int s : slots) {
                        int score = need_of(c) > 4 ? room(s) * 10 : -room(s);
                        if (no_sum && reserved[std::size_t(s)] >= 0)
                            score += 1000;
                        if (cell.fixed_io >= 0 && s == cell.fixed_io % mcs)
                            score += 3;
                        // For speed: the macrocell of a free I/O cell for an
                        // output, which then needs no output routing; for
                        // one that can take the fast path above all.
                        if (for_speed_ && cell.output && fast_slot(s))
                            score += wants_fast_path(cell) ? 1000 : 20;
                        if (score > best) {
                            best = score;
                            pick = s;
                        }
                    }
                } else {
                    // For speed, an output still takes the macrocell of a
                    // free I/O cell where there is one, in half of the tries.
                    std::vector<int> own;
                    if (for_speed_ && cell.output && attempt % 2 == 0)
                        std::copy_if(slots.begin(), slots.end(), std::back_inserter(own), fast_slot);
                    const auto& from = own.empty() ? slots : own;
                    pick             = from[std::size_t(random_() % from.size())];
                }
                at[std::size_t(pick)] = c;
                for (int k = 1; k <= h; ++k) {
                    const int slot = (pick - 4 * k + 2 * mcs) % mcs;
                    if (!helper_ok(slot))
                        break;
                    reserved[std::size_t(slot)] = pick;
                }
            }
            if (!placed)
                continue;
            for (int s = 0; s < mcs; ++s)
                if (at[std::size_t(s)] >= 0)
                    cells_[std::size_t(at[std::size_t(s)])].slot = s;
            if (!assign_outputs(plan, at, free_io, reaches))
                continue;
            if (!steer_glb(plan, at, reserved))
                continue;
            if (std::any_of(plan.cells.begin(), plan.cells.end(), [&](int c) {
                    const auto& cell = cells_[std::size_t(c)];
                    return cell.fast_path == 1 && !fast_path(cell);
                }))
                continue;
            plan.at = at;
            if (!settle_)
                return true;
            // For speed: the placement whose sums settle first, of those
            // found until one takes the fewest steps it can.
            const auto delay = glb_delay(plan);
            if (!best || delay < best->delay) {
                best = Best{delay, plan, {}};
                for (int c : plan.cells)
                    best->places.emplace_back(cells_[std::size_t(c)].slot, cells_[std::size_t(c)].io);
            }
            if (delay.first <= glb_bound(plan) || ++found > 60)
                break;
        }
        if (!best)
            return false;
        plan = best->plan;
        for (std::size_t i = 0; i < plan.cells.size(); ++i) {
            auto& cell                   = cells_[std::size_t(plan.cells[i])];
            std::tie(cell.slot, cell.io) = best->places[i];
        }
        return true;
    }

    // The I/O cells of the outputs of a GLB whose pins the design leaves
    // open: a matching of outputs and the I/O cells their macrocells reach.
    template <typename Reaches>
    bool assign_outputs(GlbPlan& plan, const std::array<int, mcs>& at, const std::vector<int>& free_io, Reaches reaches)
    {
        std::vector<int> outputs;
        for (int c : plan.cells) {
            auto& cell = cells_[std::size_t(c)];
            if (!cell.output)
                continue;
            if (cell.fixed_io >= 0) {
                // A cell moved to another slot must still reach its pin.
                if (!reaches(cell.slot, cell.fixed_io))
                    return false;
                cell.io = cell.fixed_io;
            } else
                outputs.push_back(c);
        }
        (void)at;
        std::map<int, int> owner;  // I/O cell -> output
        std::function<bool(int, std::set<int>&)> augment = [&](int c, std::set<int>& seen) -> bool {
            const auto& cell = cells_[std::size_t(c)];
            // The I/O cell of its own number first: it needs no routing.
            // An output on the fast path takes no other.
            std::vector<int> options;
            for (int io : free_io)
                if (reaches(cell.slot, io) && (cell.fast_path != 1 || io == cell.index()) && io_fits(cell.signal, io))
                    options.push_back(io);
            std::stable_sort(options.begin(), options.end(),
                             [&](int a, int b) { return (a % mcs == cell.slot) > (b % mcs == cell.slot); });
            for (int io : options) {
                if (!seen.insert(io).second)
                    continue;
                auto found = owner.find(io);
                if (found == owner.end() || augment(found->second, seen)) {
                    owner[io] = c;
                    return true;
                }
            }
            return false;
        };
        for (int c : outputs) {
            std::set<int> seen;
            if (!augment(c, seen))
                return false;
        }
        for (const auto& [io, c] : owner)
            cells_[std::size_t(c)].io = io;
        return true;
    }

    // Steering and SuperWIDE chains for the cells in their slots, and the
    // product terms of every cluster. `reserved` names, per slot, the cell
    // slot whose sum the allocator of that slot may help with.
    bool steer_glb(GlbPlan& plan, const std::array<int, mcs>& at, const std::array<int, mcs>& reserved)
    {
        // Outputs the design forces onto the fast path keep their own
        // cluster; for speed, so do the others in the macrocell of their
        // I/O cell that can take it, where the steering allows.
        std::array<bool, mcs> forced{}, wanted{};
        for (int s = 0; s < mcs; ++s) {
            const int c = at[std::size_t(s)];
            if (c < 0)
                continue;
            const auto& cell       = cells_[std::size_t(c)];
            forced[std::size_t(s)] = cell.fast_path == 1;
            wanted[std::size_t(s)] = wants_fast_path(cell) && cell.io == cell.index();
        }
        return (wanted != forced && steer_glb(plan, at, reserved, wanted)) || steer_glb(plan, at, reserved, forced);
    }

    bool steer_glb(GlbPlan& plan, const std::array<int, mcs>& at, const std::array<int, mcs>& reserved,
                   const std::array<bool, mcs>& own)
    {
        std::array<int, mcs> need{}, avail{};
        for (int s = 0; s < mcs; ++s) {
            const int c           = at[std::size_t(s)];
            avail[std::size_t(s)] = 5;
            if (c < 0)
                continue;
            const auto& cell      = cells_[std::size_t(c)];
            need[std::size_t(s)]  = int(cell.sum.size());
            avail[std::size_t(s)] = 5 - popcount(cell.controls);
        }
        std::array<bool, mcs> wide{};
        auto direct = steer(need, avail, own);
        if (!direct) {
            // SuperWIDE: an allocator whose macrocell has no sum passes its
            // terms on to the macrocell four on. Every sum with helper slots
            // splits its terms between its own allocator and its helpers;
            // the splits are tried, most even first, until the steering
            // works.
            struct Chain
            {
                int slot;
                std::vector<int> helpers;              // s - 4, s - 8, s - 12 in order
                std::vector<std::vector<int>> splits;  // own share, then the helpers'
            };
            std::vector<Chain> chains;
            for (int s = 0; s < mcs; ++s) {
                Chain chain{s, {}, {}};
                for (int k = 1; k <= 3; ++k) {
                    const int h = (s - 4 * k + 2 * mcs) % mcs;
                    if (reserved[std::size_t(h)] != s)
                        break;
                    chain.helpers.push_back(h);
                }
                if (chain.helpers.empty() || need[std::size_t(s)] == 0)
                    continue;
                const int total = need[std::size_t(s)];
                std::vector<int> split;
                std::function<void(std::size_t, int)> enumerate = [&](std::size_t k, int left) {
                    if (left <= max_sum) {
                        auto candidate = split;
                        candidate.insert(candidate.begin(), left);
                        chain.splits.push_back(std::move(candidate));
                    }
                    if (k == chain.helpers.size())
                        return;
                    for (int part = 5; part <= max_sum && part <= left; part += 5) {
                        split.push_back(part);
                        enumerate(k + 1, left - part);
                        split.pop_back();
                    }
                };
                enumerate(0, total);
                std::stable_sort(chain.splits.begin(), chain.splits.end(), [](const auto& a, const auto& b) {
                    return *std::max_element(a.begin(), a.end()) < *std::max_element(b.begin(), b.end());
                });
                // For speed, the split whose terms settle at the macrocell
                // first: the terms of each further step wait tEXP longer.
                if (!term_arrival_.empty()) {
                    const int c = at[std::size_t(s)];
                    std::stable_sort(chain.splits.begin(), chain.splits.end(), [&](const auto& a, const auto& b) {
                        return split_delay(c, a) < split_delay(c, b);
                    });
                }
                if (chain.splits.empty())
                    return false;
                chains.push_back(std::move(chain));
            }
            if (chains.empty())
                return false;
            int budget                              = 400;
            std::array<int, mcs> want               = need;
            std::function<bool(std::size_t)> search = [&](std::size_t k) -> bool {
                if (k == chains.size()) {
                    if (--budget < 0)
                        return false;
                    direct = steer(want, avail, own);
                    return direct.has_value();
                }
                const auto& chain = chains[k];
                for (const auto& split : chain.splits) {
                    want[std::size_t(chain.slot)] = split[0];
                    for (std::size_t i = 1; i < split.size(); ++i) {
                        want[std::size_t(chain.helpers[i - 1])] = split[i];
                        wide[std::size_t(chain.helpers[i - 1])] = true;
                    }
                    if (search(k + 1))
                        return true;
                    for (std::size_t i = 1; i < split.size(); ++i) {
                        want[std::size_t(chain.helpers[i - 1])] = 0;
                        wide[std::size_t(chain.helpers[i - 1])] = false;
                    }
                    if (budget < 0)
                        return false;
                }
                want[std::size_t(chain.slot)] = need[std::size_t(chain.slot)];
                return false;
            };
            if (!search(0))
                return false;
            need = want;
        }
        plan.steer = *direct;
        plan.wide  = wide;
        // The product terms: controls in their own cluster; the sum of each
        // macrocell in the clusters steered to it and to its helpers.
        plan.terms.fill(std::nullopt);
        for (int s = 0; s < mcs; ++s) {
            const int c = at[std::size_t(s)];
            if (c < 0)
                continue;
            const auto& cell = cells_[std::size_t(c)];
            for (int k = 0; k < 5; ++k)
                if (cell.controls & (1u << k)) {
                    const auto& t = *cell.control_terms[std::size_t(k)];
                    // A constant false term is a cleared one.
                    if (!t.is_false())
                        plan.terms[std::size_t(5 * s + k)] = t.product;
                }
        }
        for (int s = 0; s < mcs; ++s) {
            const int c = at[std::size_t(s)];
            if (c < 0 || cells_[std::size_t(c)].sum.empty())
                continue;
            const auto& sum = cells_[std::size_t(c)].sum;
            // The allocators that feed macrocell s: s, and helpers behind it.
            std::vector<int> allocators{s};
            for (int h = (s + mcs - 4) % mcs; wide[std::size_t(h)] && h != s; h = (h + mcs - 4) % mcs)
                allocators.push_back(h);
            std::size_t next = 0;
            for (int a : allocators)
                for (int k : clusters_to(plan, a)) {
                    const int owner         = at[std::size_t(k)];
                    const unsigned controls = owner >= 0 ? cells_[std::size_t(owner)].controls : 0;
                    for (int t = 0; t < 5 && next < sum.size(); ++t)
                        if (!(controls & (1u << t)))
                            plan.terms[std::size_t(5 * k + t)] = sum[next++];
                }
            if (next < sum.size())
                return false;
        }
        if (plan.shared_clock && !plan.shared_clock->product.empty())
            plan.terms[LC4K_PT_CLOCK] = plan.shared_clock->product;
        else
            plan.terms[LC4K_PT_CLOCK].reset();
        if (plan.shared_init && !plan.shared_init->product.empty())
            plan.terms[LC4K_PT_INIT] = plan.shared_init->product;
        else
            plan.terms[LC4K_PT_INIT].reset();
        plan.terms[LC4K_PT_OE] = plan.shared_oe;
        return true;
    }

    bool allocate_all()
    {
        plans_.assign(std::size_t(glbs()), GlbPlan{});
        for (auto& cell : cells_)
            cell.slot = cell.io = -1;
        bool ok = true;
        for (int g = 0; g < glbs(); ++g) {
            control_failure_ = -1;
            if (allocate(g, 400))
                continue;
            ok = false;
            // A cell whose controls the GLB cannot give, else the cell with
            // the largest sum that the design does not fix, goes elsewhere
            // next time.
            int worst = -1;
            if (control_failure_ >= 0 && cells_[std::size_t(control_failure_)].fixed_glb < 0)
                worst = control_failure_;
            // A cell already kept out of every other GLB goes only when no
            // other cell can.
            for (int pass = 0; pass < 2 && worst < 0; ++pass)
                for (int c : plans_[std::size_t(g)].cells) {
                    const auto& cell = cells_[std::size_t(c)];
                    if (cell.fixed_glb >= 0 || (worst >= 0 && worst == control_failure_) ||
                        (pass == 0 && int(forbidden_[std::size_t(c)].size()) >= glbs() - 1))
                        continue;
                    if (worst < 0 || term_estimate(cell) > term_estimate(cells_[std::size_t(worst)]))
                        worst = c;
                }
            if (worst < 0)
                throw LogicError("the logic fixed in GLB " + glb_name(g) +
                                 " does not fit its product terms: the design does not fit");
            forbidden_[std::size_t(worst)].insert(g);
        }
        return ok;
    }

    // ---- routing ------------------------------------------------------
    // The sources a net can take in the switch matrix.
    std::vector<int> sources(int net) const
    {
        const auto& n = work_.nets[std::size_t(net)];
        std::vector<int> result;
        const int s = n.signal;
        if (n.kind == NetKind::Feedback) {
            const auto& cell = cells_[std::size_t(cell_of_[std::size_t(s)])];
            result.push_back(LC4K_SRC_MC | cell.index());
            // An output always enabled, not open drain, also gives its value
            // at its pin.
            const auto& sig = signal(s);
            if (cell.output && !cell.output_enable && sig.open_drain != 1 && cell.io >= 0 && cell.signal == s)
                result.push_back(LC4K_SRC_IO | cell.io);
            return result;
        }
        const int index = pin_of_[std::size_t(s)];
        if (index < 0) {
            const auto& cell_index = cell_of_[std::size_t(s)];
            if (cell_index >= 0 && cells_[std::size_t(cell_index)].io >= 0)
                result.push_back(LC4K_SRC_IO | cells_[std::size_t(cell_index)].io);
            return result;
        }
        const auto& p = pin(index);
        if (p.kind == LC4K_PAD_IO)
            result.push_back(LC4K_SRC_IO | p.index);
        else if (p.kind == LC4K_PAD_CLK)
            result.push_back(LC4K_SRC_CLK | p.index);
        else if (p.kind == LC4K_PAD_IN)
            result.push_back(LC4K_SRC_IN | p.index);
        return result;
    }

    // The nets a GLB reads, from its product terms.
    std::set<int> glb_nets(const GlbPlan& plan) const
    {
        std::set<int> nets;
        for (const auto& t : plan.terms)
            if (t)
                for (const auto& l : *t)
                    nets.insert(l.net);
        return nets;
    }

    // Matches the nets of a GLB to its inputs. `fixed` gives each net its
    // sources; returns the nets left without an input.
    std::vector<int> match(int g, const std::vector<int>& nets, const std::map<int, std::vector<int>>& source_of,
                           std::array<int, max_inputs>& gi_net, std::array<int, max_inputs>& gi_source) const
    {
        std::map<int, std::vector<std::pair<int, int>>> options;  // net -> (gi, source)
        for (int net : nets)
            for (int gi = 0; gi < max_inputs; ++gi) {
                const auto* o = lc4k_gi_options(&die_, g, gi);
                for (int k = 0; k < die_.gi_mux; ++k)
                    for (int src : source_of.at(net))
                        if (o[k].src == src)
                            options[net].emplace_back(gi, src);
            }
        gi_net.fill(-1);
        gi_source.fill(LC4K_SRC_NONE);
        std::function<bool(int, std::vector<char>&)> augment = [&](int net, std::vector<char>& seen) -> bool {
            for (const auto& [gi, src] : options[net]) {
                if (seen[std::size_t(gi)])
                    continue;
                seen[std::size_t(gi)] = 1;
                if (gi_net[std::size_t(gi)] < 0 || augment(gi_net[std::size_t(gi)], seen)) {
                    gi_net[std::size_t(gi)]    = net;
                    gi_source[std::size_t(gi)] = src;
                    return true;
                }
            }
            return false;
        };
        // The nets with the fewest options first.
        std::vector<int> order = nets;
        std::stable_sort(order.begin(), order.end(),
                         [&](int a, int b) { return options[a].size() < options[b].size(); });
        std::vector<int> failed;
        for (int net : order) {
            std::vector<char> seen(max_inputs);
            if (!augment(net, seen))
                failed.push_back(net);
        }
        return failed;
    }

    // The package pins an input could take, in the order of preference:
    // dedicated inputs, clock pins, then free I/O pins.
    std::vector<int> free_input_pins() const
    {
        std::vector<int> result;
        for (int kind : {LC4K_PAD_IN, LC4K_PAD_CLK, LC4K_PAD_IO})
            for (int i = 0; i < part_.package->n_pins; ++i) {
                const auto& p = pin(i);
                if (p.kind != kind || pin_signal_[std::size_t(i)] >= 0)
                    continue;
                if (kind == LC4K_PAD_IO && io_used(int(p.index)))
                    continue;
                result.push_back(i);
            }
        return result;
    }

    bool io_used(int io) const
    {
        if (io_signal_[std::size_t(io)] >= 0)
            return true;
        for (const auto& cell : cells_)
            if (cell.io == io)
                return true;
        return false;
    }

    bool route_all()
    {
        // Pins of the outputs placed without one.
        for (auto& cell : cells_) {
            if (!cell.output || cell.io < 0)
                continue;
            if (pin_of_[std::size_t(cell.signal)] >= 0)
                continue;
            for (int i = 0; i < part_.package->n_pins; ++i)
                if (pin(i).kind == LC4K_PAD_IO && int(pin(i).index) == cell.io && !pin(i).input_only) {
                    pin_of_[std::size_t(cell.signal)] = i;
                    break;
                }
        }
        // Inputs without a pin: placed one by one where every GLB that reads
        // them can still route all its inputs.
        std::vector<std::set<int>> wanted(static_cast<std::size_t>(glbs()));
        for (int g = 0; g < glbs(); ++g)
            wanted[std::size_t(g)] = glb_nets(plans_[std::size_t(g)]);
        std::map<int, std::vector<int>> source_of;
        std::vector<int> floating;  // input signals without a pin
        std::set<int> floating_seen;
        for (int g = 0; g < glbs(); ++g)
            for (int net : wanted[std::size_t(g)]) {
                const auto& n = work_.nets[std::size_t(net)];
                if (n.kind == NetKind::Pad && pin_of_[std::size_t(n.signal)] < 0 && !signal(n.signal).has_logic()) {
                    if (floating_seen.insert(n.signal).second)
                        floating.push_back(n.signal);
                    continue;
                }
                source_of[net] = sources(net);
                if (source_of[net].empty()) {
                    route_failure_ = signal(n.signal).name + " has no source in the switch matrix";
                    return false;
                }
            }
        // Inputs that only clock through block clocks need a pin too.
        for (const auto& cell : cells_)
            if (cell.clock_input >= 0 && pin_of_[std::size_t(cell.clock_input)] < 0 &&
                floating_seen.insert(cell.clock_input).second)
                floating.push_back(cell.clock_input);
        auto nets_of = [&](int g) {
            std::vector<int> nets;
            for (int net : wanted[std::size_t(g)])
                if (source_of.count(net))
                    nets.push_back(net);
            return nets;
        };
        // Signals read by the most GLBs first.
        auto readers = [&](int s) {
            std::vector<int> result;
            for (int g = 0; g < glbs(); ++g)
                for (int net : wanted[std::size_t(g)])
                    if (work_.nets[std::size_t(net)].signal == s && work_.nets[std::size_t(net)].kind == NetKind::Pad) {
                        result.push_back(g);
                        break;
                    }
            return result;
        };
        std::stable_sort(floating.begin(), floating.end(),
                         [&](int a, int b) { return readers(a).size() > readers(b).size(); });
        for (int g = 0, repairs = 0; g < glbs(); ++g) {
            auto& plan        = plans_[std::size_t(g)];
            const auto failed = match(g, nets_of(g), source_of, plan.gi_net, plan.gi_source);
            if (failed.empty())
                continue;
            // A macrocell in another slot is another source in the switch
            // matrix: move the source of a net that found no input.
            // The sources of the nets that found no input first, then
            // those of the other nets of the GLB: a moved source can free
            // the input another net needs.
            auto movable = failed;
            for (int net : nets_of(g))
                if (std::find(failed.begin(), failed.end(), net) == failed.end())
                    movable.push_back(net);
            if (repairs < 64 && move_source(movable, source_of)) {
                ++repairs;
                g = -1;
                continue;
            }
            route_failure_ = "GLB " + glb_name(g) + " cannot route " +
                             signal(work_.nets[std::size_t(failed[0])].signal).name + ": the design does not fit " +
                             part_.part_name();
            blame(g, failed);
            return false;
        }
        std::vector<int> placed;
        for (int s : floating) {
            const int net    = work_.net(s, NetKind::Pad);
            const auto users = readers(s);
            bool done        = false;
            for (int index : free_input_pins()) {
                if (!bank_fits(s, index))
                    continue;
                const auto& p  = pin(index);
                const int src  = p.kind == LC4K_PAD_IO    ? (LC4K_SRC_IO | p.index)
                                 : p.kind == LC4K_PAD_CLK ? (LC4K_SRC_CLK | p.index)
                                                          : (LC4K_SRC_IN | p.index);
                source_of[net] = {src};
                bool ok        = true;
                std::vector<std::pair<std::array<int, max_inputs>, std::array<int, max_inputs>>> trial;
                for (int g : users) {
                    std::array<int, max_inputs> gn, gs;
                    auto nets = nets_of(g);
                    if (!match(g, nets, source_of, gn, gs).empty()) {
                        ok = false;
                        break;
                    }
                    trial.emplace_back(gn, gs);
                }
                if (!ok)
                    continue;
                for (std::size_t k = 0; k < users.size(); ++k) {
                    plans_[std::size_t(users[k])].gi_net    = trial[k].first;
                    plans_[std::size_t(users[k])].gi_source = trial[k].second;
                }
                take_pin(s, index);
                placed.push_back(s);
                done = true;
                break;
            }
            if (!done) {
                source_of.erase(net);
                for (int t : placed)
                    release_pin(t);
                route_failure_ =
                    "no pin for input " + signal(s).name + " routes: the design does not fit " + part_.part_name();
                for (int g : users)
                    blame(g, {net});
                return false;
            }
        }
        return true;
    }

    // Moves the macrocell of one of `failed`, a feedback net, to another
    // slot of its GLB (swapping with the cell there), where the GLB still
    // steers its terms and reaches its pins. Updates the sources.
    bool move_source(const std::vector<int>& failed, std::map<int, std::vector<int>>& source_of)
    {
        for (int net : failed) {
            const auto& n = work_.nets[std::size_t(net)];
            if (n.kind != NetKind::Feedback)
                continue;
            const int c = cell_of_[std::size_t(n.signal)];
            if (c < 0 || cells_[std::size_t(c)].fixed_slot >= 0)
                continue;
            const int h  = cells_[std::size_t(c)].glb;
            auto& plan   = plans_[std::size_t(h)];
            const int at = cells_[std::size_t(c)].slot;
            // The SuperWIDE chains stay as they are: no cell of a chain moves.
            std::array<int, mcs> reserved;
            reserved.fill(-1);
            for (int k = 0; k < mcs; ++k)
                if (plan.wide[std::size_t(k)]) {
                    int target = (k + 4) % mcs;
                    while (plan.wide[std::size_t(target)])
                        target = (target + 4) % mcs;
                    reserved[std::size_t(k)] = target;
                }
            auto in_chain = [&](int slot) {
                if (reserved[std::size_t(slot)] >= 0)
                    return true;
                for (int k = 0; k < mcs; ++k)
                    if (reserved[std::size_t(k)] == slot)
                        return true;
                return false;
            };
            if (in_chain(at))
                continue;
            const auto free_io = free_io_of(h);
            for (int t = 0; t < mcs; ++t) {
                if (t == at || in_chain(t))
                    continue;
                const int other = plan.at[std::size_t(t)];
                if (other >= 0 && cells_[std::size_t(other)].fixed_slot >= 0)
                    continue;
                auto next = plan.at;
                std::swap(next[std::size_t(at)], next[std::size_t(t)]);
                // The I/O cells of the outputs the design does not fix.
                std::map<int, int> old_io;
                for (int k : plan.cells)
                    old_io[k] = cells_[std::size_t(k)].io;
                cells_[std::size_t(c)].slot = t;
                if (other >= 0)
                    cells_[std::size_t(other)].slot = at;
                const auto saved = plan;
                if (assign_outputs(plan, next, free_io, [&](int slot, int io) { return reaches(slot, io); }) &&
                    steer_glb(plan, next, reserved)) {
                    plan.at = next;
                    // New sources for the nets of the moved cells and of
                    // the outputs whose pins moved.
                    for (int k : plan.cells) {
                        auto& cell = cells_[std::size_t(k)];
                        if (cell.output && signal(cell.signal).location.empty() && cell.io != old_io[k]) {
                            pin_of_[std::size_t(cell.signal)] = -1;
                            for (int i = 0; i < part_.package->n_pins; ++i)
                                if (pin(i).kind == LC4K_PAD_IO && int(pin(i).index) == cell.io && !pin(i).input_only)
                                    pin_of_[std::size_t(cell.signal)] = i;
                        }
                    }
                    for (auto& [m, list] : source_of)
                        if (work_.nets[std::size_t(m)].kind == NetKind::Feedback &&
                            cells_[std::size_t(cell_of_[std::size_t(work_.nets[std::size_t(m)].signal)])].glb == h)
                            list = sources(m);
                    return true;
                }
                plan                        = saved;
                cells_[std::size_t(c)].slot = at;
                if (other >= 0)
                    cells_[std::size_t(other)].slot = t;
                for (int k : plan.cells)
                    cells_[std::size_t(k)].io = old_io[k];
            }
        }
        return false;
    }

    void release_pin(int s)
    {
        const int index = pin_of_[std::size_t(s)];
        if (index < 0)
            return;
        pin_signal_[std::size_t(index)] = -1;
        if (pin(index).kind == LC4K_PAD_IO)
            io_signal_[pin(index).index] = -1;
        pin_of_[std::size_t(s)] = -1;
    }

    // After a routing failure: a cell of the GLB that reads the nets moves
    // to another GLB next time.
    void blame(int g, const std::vector<int>& nets)
    {
        for (auto& cell : cells_)
            if (cell.output && pin_of_[std::size_t(cell.signal)] >= 0 && signal(cell.signal).location.empty())
                pin_of_[std::size_t(cell.signal)] = -1;
        std::set<int> failed(nets.begin(), nets.end());
        int pick           = -1;
        std::size_t fewest = 1000;
        for (int c : plans_[std::size_t(g)].cells) {
            const auto& cell = cells_[std::size_t(c)];
            if (cell.fixed_glb >= 0)
                continue;
            const auto r = reads(cell);
            bool hit     = false;
            for (int net : r)
                hit |= failed.count(net) > 0;
            if (hit && r.size() < fewest) {
                fewest = r.size();
                pick   = c;
            }
        }
        if (pick >= 0)
            forbidden_[std::size_t(pick)].insert(g);
    }

    // ---- fuse map -----------------------------------------------------
    FuseImage encode()
    {
        std::vector<std::uint8_t> fuses(std::size_t(lc4k_n_fuses(&die_)), 1);
        auto* f       = fuses.data();
        const auto* d = &die_;
        // Every product term cleared; the terms in use get their literals.
        for (int g = 0; g < glbs(); ++g)
            for (int pt = 0; pt < LC4K_PTS; ++pt)
                for (int row = 0; row < LC4K_PT_ROWS; ++row)
                    f[lc4k_fuse(d, row, die_.pt_col[g] + pt)] = 0;
        for (int g = 0; g < glbs(); ++g) {
            const auto& plan = plans_[std::size_t(g)];
            std::map<int, int> gi_of;
            for (int gi = 0; gi < max_inputs; ++gi)
                if (plan.gi_net[std::size_t(gi)] >= 0) {
                    gi_of[plan.gi_net[std::size_t(gi)]] = gi;
                    if (!lc4k_set_gi(f, d, g, gi, plan.gi_source[std::size_t(gi)]))
                        throw std::logic_error("GLB input cannot select its source");
                }
            for (int pt = 0; pt < LC4K_PTS; ++pt) {
                const auto& term = plan.terms[std::size_t(pt)];
                if (!term)
                    continue;
                for (int gi = 0; gi < max_inputs; ++gi)
                    for (int complement = 0; complement < 2; ++complement)
                        f[lc4k_pt_fuse(d, g, pt, gi, complement)] = 1;
                for (const auto& l : *term)
                    f[lc4k_pt_fuse(d, g, pt, gi_of.at(l.net), l.negated)] = 0;
            }
            lc4k_set_glb(f, d, LC4K_GF_BCLK01, g, plan.bclk[0]);
            lc4k_set_glb(f, d, LC4K_GF_BCLK23, g, plan.bclk[1]);
            lc4k_set_glb(f, d, LC4K_GF_CLK_POL, g, plan.shared_clock && plan.shared_clock->negated ? 0 : 1);
            lc4k_set_glb(f, d, LC4K_GF_INIT_POL, g, plan.shared_init && plan.shared_init->negated ? 0 : 1);
            for (int line = 0; line < die_.n_oe_bus; ++line)
                if (plan.oe_bus & (1u << line))
                    lc4k_set_glb(f, d, LC4K_GF_OE_BUS0 + line, g, 0);
            // Unused macrocells: no sum, no output.
            for (int s = 0; s < mcs; ++s) {
                const int cell_index = 16 * g + s;
                const bool used      = plan.at[std::size_t(s)] >= 0;
                lc4k_set_mc(f, d, LC4K_MF_CLUSTER, cell_index, cluster_code(plan.steer[std::size_t(s)] - s, used));
                lc4k_set_mc(f, d, LC4K_MF_WIDE, cell_index, plan.wide[std::size_t(s)] ? 0 : 1);
                if (!used) {
                    lc4k_set_mc(f, d, LC4K_MF_FUNC, cell_index, 3);
                    lc4k_set_mc(f, d, LC4K_MF_CLOCK, cell_index, 7);
                    lc4k_set_mc(f, d, LC4K_MF_INIT_STATE, cell_index, 1);
                    lc4k_set_mc(f, d, LC4K_MF_INIT_SOURCE, cell_index, 1);
                }
            }
        }
        // Global output enables: their polarity, and pin or OE bus.
        for (const auto& enable : enables_) {
            if (enable.line < 0)
                continue;
            const bool low = enable.signal >= 0 ? enable.term.product[0].negated : enable.term.negated;
            lc4k_set_global(f, d, LC4K_XF_GOE_POL0 + enable.line, low ? 0 : 1);
            if (die_.n_glbs > 2 && enable.line < 2)
                lc4k_set_global(f, d, LC4K_XF_GOE_SRC0 + enable.line, enable.signal >= 0 ? 0 : 1);
        }
        for (const auto& cell : cells_)
            encode_cell(f, cell);
        // I/O cells: unused ones and inputs are off; outputs as their cells say.
        for (int io = 0; io < cells_total(); ++io) {
            if (!lc4k_has_io(d, io))
                continue;
            lc4k_set_io(f, d, LC4K_IF_OE, io, 7);
            lc4k_set_io(f, d, LC4K_IF_ORP_MODE, io, 3);
            lc4k_set_io(f, d, LC4K_IF_ORP, io, 0);
        }
        for (const auto& cell : cells_)
            if (cell.output)
                encode_output(f, cell);
        // Input thresholds and pulls of the pins. The ZE parts have a pull
        // per pin: the default first, for all of them.
        int pull = -1;
        if (die_.ze && work_.default_pull >= 0)
            for (int i = 0; i < part_.package->n_pins; ++i) {
                const auto& p = pin(i);
                if (p.kind == LC4K_PAD_IO)
                    lc4k_set_io(f, d, LC4K_IF_PULL, int(p.index), pull_value(work_.default_pull));
                else if (p.kind == LC4K_PAD_CLK || p.kind == LC4K_PAD_IN)
                    lc4k_set_input(f, d, LC4K_INF_PULL, p.kind == LC4K_PAD_CLK ? int(p.index) : 4 + int(p.index),
                                   pull_value(work_.default_pull));
            }
        for (std::size_t s = 0; s < work_.signals.size(); ++s) {
            const auto& sig = work_.signals[s];
            if (sig.pull >= 0)
                pull = sig.pull;
            const int index = pin_of_[s];
            if (index < 0)
                continue;
            const auto& p      = pin(index);
            const int raw_pull = sig.pull >= 0 ? pull_value(sig.pull) : -1;
            if (p.kind == LC4K_PAD_IO) {
                if (sig.threshold >= 0)
                    lc4k_set_io(f, d, LC4K_IF_THRESHOLD, int(p.index), sig.threshold);
                if (raw_pull >= 0)
                    lc4k_set_io(f, d, LC4K_IF_PULL, int(p.index), raw_pull);
            } else {
                const int input = p.kind == LC4K_PAD_CLK ? int(p.index) : 4 + int(p.index);
                if (sig.threshold >= 0)
                    lc4k_set_input(f, d, LC4K_INF_THRESHOLD, input, sig.threshold);
                if (raw_pull >= 0)
                    lc4k_set_input(f, d, LC4K_INF_PULL, input, raw_pull);
            }
        }
        // The others have one for the device.
        if (work_.default_pull >= 0)
            pull = work_.default_pull;
        if (!die_.ze && pull >= 0)
            lc4k_set_global(f, d, LC4K_XF_PULL, pull_value(pull));
        // The oscillator and timer: the outputs in use replace the feedback
        // of their macrocells, whose outputs drive the inputs in use. A
        // timer that is not read divides by 1048576.
        if (const auto& o = work_.oscillator; o.used()) {
            lc4k_set_global(f, d, LC4K_XF_OSC_OUT, o.oscout >= 0 ? 0 : 1);
            lc4k_set_global(f, d, LC4K_XF_OSC_TIMER_OUT, o.timerout >= 0 ? 0 : 1);
            const long divider = o.timerout >= 0 ? o.divider : 1048576;
            lc4k_set_global(f, d, LC4K_XF_OSC_DIV, divider == 128 ? 0 : divider == 1024 ? 2 : 1);
            lc4k_set_global(f, d, LC4K_XF_OSC_ENABLE, oscillator_input(0) >= 0 ? 0 : 1);
            lc4k_set_global(f, d, LC4K_XF_OSC_RESET, oscillator_input(1) >= 0 ? 0 : 1);
        }
        if (options_.zero_hold)
            lc4k_set_global(f, d, LC4K_XF_ZERO_HOLD, 0);
        encode_power_guard(f);
        erase_unread_terms(f);
        FuseImage image;
        image.device       = part_.part_name();
        image.design       = work_.name.empty() ? "design" : work_.name;
        image.pin_count    = unsigned(part_.package->n_pins);
        image.fuses        = std::move(fuses);
        image.device_label = part_.label;
        image.notes.push_back("DESIGN NAME :" + image.design);
        image.notes.push_back("DEVICE NAME :" + part_.label);
        image.notes.push_back("PIN ASSIGNMENTS");
        for (std::size_t s = 0; s < work_.signals.size(); ++s) {
            const int index = pin_of_[s];
            if (index < 0)
                continue;
            const auto& sig   = work_.signals[s];
            const int c       = cell_of_[s];
            const bool output = c >= 0 && cells_[std::size_t(c)].output;
            const bool bidir  = output && read_as_input(int(s));
            image.notes.push_back("PINS " + sig.name + " : " + pin(index).name + " : " +
                                  (bidir    ? "bidi"
                                   : output ? "out"
                                            : "in"));
        }
        for (const auto& cell : cells_)
            if (!cell.output) {
                char name[16];
                lc4k_cell_name(cell.index(), name, sizeof name);
                std::string text = name;
                const auto split = text.find_first_of("0123456789");
                image.notes.push_back("NODES " + signal(cell.signal).name + " : " + text.substr(0, split) + "_M" +
                                      text.substr(split));
            }
        return image;
    }

    // The power guard of the ZE parts, as the device has it by default:
    // on (the pin follows the block input enable of its GLB) for every pin
    // the design does not read, off for the pins it reads: inputs, clock
    // and output enable pins, pads a GLB input or an input register takes
    // (outputs read back too). The block input enable is the shared output
    // enable term of the GLB, cleared where no OE bus line takes it, so the
    // unread pins are held.
    void encode_power_guard(std::uint8_t* f) const
    {
        if (!die_.ze)
            return;
        const auto* d = &die_;
        std::set<int> read;  // LC4K_SRC_IO, _CLK or _IN of the pads read
        for (const auto& plan : plans_)
            for (int gi = 0; gi < max_inputs; ++gi)
                if (plan.gi_net[std::size_t(gi)] >= 0)
                    read.insert(plan.gi_source[std::size_t(gi)]);
        for (const auto& cell : cells_)
            if (cell.input_register >= 0)
                read.insert(LC4K_SRC_IO | cell.index());
        for (std::size_t s = 0; s < work_.signals.size(); ++s) {
            const int index = pin_of_[s];
            const int c     = cell_of_[s];
            if (index < 0 || (c >= 0 && cells_[std::size_t(c)].output && !read_as_input(int(s))))
                continue;
            const auto& p = pin(index);
            read.insert(p.kind == LC4K_PAD_IO    ? (LC4K_SRC_IO | p.index)
                        : p.kind == LC4K_PAD_CLK ? (LC4K_SRC_CLK | p.index)
                                                 : (LC4K_SRC_IN | p.index));
        }
        for (int io = 0; io < cells_total(); ++io)
            if (lc4k_has_io(d, io))
                lc4k_set_io(f, d, LC4K_IF_POWER_GUARD, io, read.count(LC4K_SRC_IO | io) ? 1 : 0);
        for (int input = 0; input < die_.n_inputs; ++input) {
            const auto& in = die_.inputs[input];
            const int src  = (in.kind == LC4K_PAD_CLK ? LC4K_SRC_CLK : LC4K_SRC_IN) | in.index;
            lc4k_set_input(f, d, LC4K_INF_POWER_GUARD, input, read.count(src) ? 1 : 0);
        }
    }

    // Product terms that no sum, control or shared function reads stay
    // erased, as in a blank device; the others are cleared where the fit
    // puts no term (a cleared term is false, an erased one true). A term of
    // a cluster that is no control of its macrocell goes into the sum of
    // the macrocell its cluster is steered to, or of the one the SuperWIDE
    // allocators pass that sum on to: it is read when a cell is there. The
    // shared clock term is read by the clocks and clock enables that select
    // it, the shared initialization term by the registers that select it,
    // the shared output enable term by the OE bus lines it drives and on
    // the ZE parts by the power guard of its GLB.
    void erase_unread_terms(std::uint8_t* f) const
    {
        const auto* d = &die_;
        auto erase    = [&](int g, int pt) {
            for (int row = 0; row < LC4K_PT_ROWS; ++row)
                f[lc4k_fuse(d, row, die_.pt_col[g] + pt)] = 1;
        };
        static const int offset[4] = {-2, 0, 1, -1};
        for (int g = 0; g < glbs(); ++g) {
            const auto& plan = plans_[std::size_t(g)];
            auto used        = [&](int s) { return plan.at[std::size_t(s)] >= 0; };
            auto mc          = [&](int field, int s) { return lc4k_mc_value(f, d, field, mcs * g + s); };
            for (int s = 0; s < mcs; ++s) {
                const int clock = mc(LC4K_MF_CLOCK, s), ce = mc(LC4K_MF_CE, s);
                const bool control[5] = {mc(LC4K_MF_PT0_XOR, s) == 0, clock == 4 || clock == 5,
                                         ce <= 1 || mc(LC4K_MF_ASYNC, s) == 0, mc(LC4K_MF_INIT_SOURCE, s) == 0,
                                         mc(LC4K_MF_PT4_OE, s) == 0};
                // The macrocell whose sum the cluster's other terms join.
                int to    = s + offset[mc(LC4K_MF_CLUSTER, s) & 3];
                bool read = to < 0 || to >= mcs;
                for (int step = 0; !read && mc(LC4K_MF_WIDE, to) == 0; ++step) {
                    to   = (to + 4) % mcs;
                    read = step == 3;
                }
                read = read || used(to);
                for (int k = 0; k < 5; ++k)
                    if (!plan.terms[std::size_t(5 * s + k)] && !control[k] && !read)
                        erase(g, 5 * s + k);
            }
            bool clock = false, init = false, oe = die_.ze;
            for (int s = 0; s < mcs; ++s) {
                if (!used(s))
                    continue;
                clock = clock || mc(LC4K_MF_CLOCK, s) == 6 || mc(LC4K_MF_CE, s) == 2;
                init  = init || (mc(LC4K_MF_FUNC, s) != 0 && mc(LC4K_MF_INIT_SOURCE, s) == 1);
            }
            for (int line = 0; line < die_.n_oe_bus; ++line)
                oe = oe || lc4k_glb_value(f, d, LC4K_GF_OE_BUS0 + line, g) == 0;
            if (!plan.terms[LC4K_PT_CLOCK] && !clock)
                erase(g, LC4K_PT_CLOCK);
            if (!plan.terms[LC4K_PT_INIT] && !init)
                erase(g, LC4K_PT_INIT);
            if (!plan.terms[LC4K_PT_OE] && !oe)
                erase(g, LC4K_PT_OE);
        }
    }

    int pull_value(int pull) const
    {
        for (int raw = 0; raw < 4; ++raw)
            if (die_.pull[raw] == pull)
                return raw;
        return 3;
    }

    static int cluster_code(int offset, bool used)
    {
        (void)used;
        switch (offset) {
        case -2:
            return 0;
        case 1:
            return 2;
        case -1:
            return 3;
        default:
            return 1;
        }
    }

    void encode_cell(std::uint8_t* f, const Cell& cell) const
    {
        const auto* d = &die_;
        const int at  = cell.index();
        // A register whose data is constant true, the empty sum inverted,
        // takes it as the device does by default: term 0 of its cluster,
        // erased and so true, into the XOR gate. Not where term 0 serves
        // another macrocell; it then keeps the inverted empty sum.
        const bool constant = cell.storage != Storage::Combinatorial && cell.input_register < 0 && !cell.pt0 &&
                              cell.sum.empty() && cell.invert &&
                              !plans_[std::size_t(cell.glb)].terms[std::size_t(5 * cell.slot)];
        if (constant)
            for (int row = 0; row < LC4K_PT_ROWS; ++row)
                f[lc4k_fuse(d, row, die_.pt_col[cell.glb] + 5 * cell.slot)] = 1;
        // On the fast path an XOR term alone joins the sum of the cluster.
        lc4k_set_mc(f, d, LC4K_MF_PT0_XOR, at, (cell.pt0 && !fast_path(cell)) || constant ? 0 : 1);
        lc4k_set_mc(f, d, LC4K_MF_INVERT, at, cell.invert && !constant ? 1 : 0);
        const int func = cell.storage == Storage::Combinatorial ? 0
                         : cell.storage == Storage::Latch       ? 1
                         : cell.storage == Storage::TRegister   ? 2
                                                                : 3;
        lc4k_set_mc(f, d, LC4K_MF_FUNC, at, func);
        int clock = 7;
        if (cell.storage != Storage::Combinatorial)
            switch (cell.clock_kind) {
            case ClockKind::Block:
                clock = cell.block_clock;
                break;
            case ClockKind::Term:
                clock = cell.clock->negated ? 5 : 4;
                break;
            case ClockKind::Shared:
                clock = 6;
                break;
            case ClockKind::Ground:
                clock = 7;
                break;
            }
        lc4k_set_mc(f, d, LC4K_MF_CLOCK, at, clock);
        int enable = 3;
        if (cell.enable_kind == EnableKind::Term)
            enable = cell.enable->negated ? 1 : 0;
        else if (cell.enable_kind == EnableKind::Shared)
            enable = 2;
        lc4k_set_mc(f, d, LC4K_MF_CE, at, enable);
        lc4k_set_mc(f, d, LC4K_MF_INIT_STATE, at, cell.init_set ? 0 : 1);
        const bool pt3 = cell.storage != Storage::Combinatorial &&
                         (cell.init_kind == InitKind::Pt3 || cell.init_kind == InitKind::Pt3Zero);
        lc4k_set_mc(f, d, LC4K_MF_INIT_SOURCE, at, pt3 ? 0 : 1);
        lc4k_set_mc(f, d, LC4K_MF_ASYNC, at, cell.async_term ? 0 : 1);
        lc4k_set_mc(f, d, LC4K_MF_PT4_OE, at, cell.controls & 16u ? 0 : 1);
        lc4k_set_mc(f, d, LC4K_MF_INPUT_REG, at, cell.input_register >= 0 ? 0 : 1);
    }

    void encode_output(std::uint8_t* f, const Cell& cell) const
    {
        const auto* d   = &die_;
        const int io    = cell.io;
        const auto& sig = signal(cell.signal);
        const int value = (cell.slot - int(die_.orp_base[io % mcs]) + 2 * mcs) % mcs;
        lc4k_set_io(f, d, LC4K_IF_ORP, io, value);
        // The macrocell of the I/O cell's own number needs no output
        // routing; the fast path takes the sum of its cluster, inverted
        // with the macrocell's inversion.
        const int mode = fast_path(cell) ? (cell.invert ? 1 : 0) : cell.index() == io ? 3 : 2;
        lc4k_set_io(f, d, LC4K_IF_ORP_MODE, io, mode);
        int oe = 6;
        if (cell.goe >= 0)
            oe = cell.goe;
        else if (cell.output_enable)
            oe = cell.output_enable->is_false() ? 7 : cell.output_enable->negated ? 5 : 4;
        lc4k_set_io(f, d, LC4K_IF_OE, io, oe);
        const int slew = sig.slew >= 0 ? sig.slew : work_.default_slew;
        lc4k_set_io(f, d, LC4K_IF_SLEW, io, slew == 1 ? 1 : 0);
        lc4k_set_io(f, d, LC4K_IF_DRIVE, io, sig.open_drain == 1 ? 0 : 1);
    }

    // ---- timing -------------------------------------------------------
    // The fitted design as its timing sees it.
    Netlist netlist() const
    {
        Netlist n;
        n.zero_hold = options_.zero_hold;
        n.part   = part_;
        n.design = work_.name.empty() ? "design" : work_.name;
        n.nets   = work_.nets;
        n.targets = work_.targets;
        for (std::size_t s = 0; s < work_.signals.size(); ++s) {
            const auto& sig = work_.signals[s];
            TimedSignal t;
            t.name    = sig.name;
            t.pin     = pin_of_[s];
            t.cell    = cell_of_[s];
            t.io_type = sig.io_type.empty() ? work_.default_io_type : sig.io_type;
            t.pull    = sig.pull >= 0 ? sig.pull : work_.default_pull;
            for (int k = 0; k < 2; ++k)
                if (int(s) == oscillator_output(k)) {
                    t.oscillator = k;
                    t.cell       = -1;
                }
            n.signals.push_back(std::move(t));
        }
        if (work_.oscillator.used()) {
            n.oscillator.used    = true;
            n.oscillator.divider = work_.oscillator.divider;
            for (int k = 0; k < 2; ++k)
                if (oscillator_input(k) >= 0)
                    (k ? n.oscillator.reset : n.oscillator.disable) = cell_of_[std::size_t(oscillator_input(k))];
        }
        auto timed = [](const Term& term) { return TimedTerm{term.product, term.negated}; };
        for (const auto& cell : cells_) {
            const auto& sig  = signal(cell.signal);
            const auto& plan = plans_[std::size_t(cell.glb)];
            TimedCell t;
            t.signal  = cell.signal;
            t.name    = sig.name;
            t.cell    = cell.index();
            t.storage = cell.storage;
            t.sum     = cell.sum;
            t.pt0     = cell.pt0;
            t.invert  = cell.invert;
            t.empty   = !sig.has_logic();
            t.input   = cell.input_register;
            t.steps   = term_steps(plan, cell);
            if (cell.storage != Storage::Combinatorial) {
                switch (cell.clock_kind) {
                case ClockKind::Block:
                    t.clock        = ClockSource::Block;
                    t.clock_signal = cell.clock_input;
                    t.clock_low    = cell.clock_input_low;
                    break;
                case ClockKind::Term:
                    t.clock      = ClockSource::Term;
                    t.clock_term = timed(*cell.clock);
                    break;
                case ClockKind::Shared:
                    t.clock      = ClockSource::Shared;
                    t.clock_term = timed(*plan.shared_clock);
                    break;
                case ClockKind::Ground:
                    break;
                }
                if (cell.enable_kind == EnableKind::Term) {
                    t.enable      = EnableSource::Term;
                    t.enable_term = timed(*cell.enable);
                } else if (cell.enable_kind == EnableKind::Shared) {
                    t.enable      = EnableSource::Shared;
                    t.enable_term = timed(*plan.shared_clock);
                }
                if (cell.init_kind == InitKind::Pt3 && cell.init_term) {
                    t.init      = InitSource::Term;
                    t.init_term = timed(*cell.init_term);
                } else if (cell.init_kind == InitKind::Shared && plan.shared_init) {
                    t.init      = InitSource::Shared;
                    t.init_term = timed(*plan.shared_init);
                }
                t.init_set = cell.init_set;
                if (cell.async_term)
                    t.async_term = timed(*cell.async_term);
                t.power_up = cell.init_set;
            }
            if (cell.output) {
                t.pin = pin_of_[std::size_t(cell.signal)];
                t.io  = cell.io;
                // The ZE parts route every output.
                t.orp_bypass = cell.index() == cell.io && !die_.ze;
                t.fast_path  = fast_path(cell);
                if (cell.goe >= 0) {
                    t.output_enable = OutputEnableSource::Global;
                    t.goe           = cell.goe;
                } else if (cell.output_enable && cell.output_enable->is_false()) {
                    t.output_enable = OutputEnableSource::Off;
                } else if (cell.output_enable) {
                    t.output_enable = OutputEnableSource::Term;
                    t.enable_out    = timed(*cell.output_enable);
                }
                const int slew = sig.slew >= 0 ? sig.slew : work_.default_slew;
                t.slow         = slew == 1;
                t.open_drain   = sig.open_drain == 1;
                t.io_type      = sig.io_type.empty() ? work_.default_io_type : sig.io_type;
            }
            n.cells.push_back(std::move(t));
        }
        for (int g = 0; g < glbs(); ++g)
            for (int gi = 0; gi < max_inputs; ++gi)
                if (plans_[std::size_t(g)].gi_net[std::size_t(gi)] >= 0)
                    n.routes.push_back({g, plans_[std::size_t(g)].gi_net[std::size_t(gi)],
                                        plans_[std::size_t(g)].gi_source[std::size_t(gi)], gi});
        for (const auto& enable : enables_) {
            if (enable.line < 0)
                continue;
            TimedGlobalEnable e;
            e.line   = enable.line;
            e.signal = enable.signal;
            e.low    = enable.signal >= 0 ? enable.term.product[0].negated : enable.term.negated;
            e.host   = enable.host;
            if (enable.signal < 0)
                e.term = timed(enable.term);
            n.enables.push_back(std::move(e));
        }
        return n;
    }

    // ---- report -------------------------------------------------------
    FitStats stats() const
    {
        FitStats s;
        s.for_speed = for_speed_;
        std::set<int> used;
        for (const auto& cell : cells_) {
            ++s.macrocells;
            s.nodes += cell.added;
            s.logic_terms += int(cell.sum.size()) + (cell.pt0 ? 1 : 0);
            s.control_terms += popcount(cell.controls & 30u);
            s.fast_paths += fast_path(cell);
            used.insert(cell.glb);
        }
        s.glbs = int(used.size());
        for (const auto& plan : plans_) {
            s.shared_terms += (plan.shared_clock ? 1 : 0) + (plan.shared_init ? 1 : 0) + (plan.shared_oe ? 1 : 0);
            for (int gi = 0; gi < max_inputs; ++gi)
                s.glb_inputs += plan.gi_net[std::size_t(gi)] >= 0;
            for (const auto& t : plan.terms)
                s.product_terms += t.has_value();
            for (bool w : plan.wide)
                s.wide += w;
        }
        return s;
    }

    std::string report(const FitStats& s) const
    {
        std::ostringstream out;
        out << "Design " << work_.name << " fitted to " << part_.label << " (" << part_.part_name() << ")\n\n";
        out << "Macrocells        " << s.macrocells << " of " << cells_total() << " (" << s.nodes << " added nodes)\n";
        out << "Logic terms       " << s.logic_terms << "\n";
        out << "Control terms     " << s.control_terms << " in macrocells, " << s.shared_terms << " shared\n";
        out << "GLBs used         " << s.glbs << " of " << glbs() << "\n";
        out << "GLB inputs        " << s.glb_inputs << " of " << glbs() * max_inputs << "\n";
        out << "SuperWIDE steps   " << s.wide << "\n";
        out << "5-PT fast paths   " << s.fast_paths << "\n";
        const auto inputs =
            std::count_if(cells_.begin(), cells_.end(), [](const Cell& c) { return c.input_register >= 0; });
        if (inputs)
            out << "Input registers   " << inputs << "\n";
        out << "Placement         for " << (s.for_speed ? "speed" : "density") << "\n\n";
        out << "GLB  Macrocells  Terms  Inputs\n";
        for (int g = 0; g < glbs(); ++g) {
            const auto& plan = plans_[std::size_t(g)];
            int terms = 0, inputs = 0;
            for (const auto& t : plan.terms)
                terms += t.has_value();
            for (int gi = 0; gi < max_inputs; ++gi)
                inputs += plan.gi_net[std::size_t(gi)] >= 0;
            out << std::setw(3) << glb_name(g) << std::setw(12)
                << plan.cells.size() << std::setw(7) << terms << std::setw(8) << inputs << "\n";
        }
        out << "\nSignal                Pin    Macrocell  Kind   Terms\n";
        for (const auto& cell : cells_) {
            const auto& sig  = signal(cell.signal);
            const int index  = pin_of_[std::size_t(cell.signal)];
            const char* kind = !sig.has_logic()                         ? (cell.oscillator ? "timer" : "osc")
                               : cell.storage == Storage::Combinatorial ? "comb"
                               : cell.storage == Storage::Latch         ? (cell.input_register >= 0 ? "L-in" : "latch")
                               : cell.storage == Storage::TRegister     ? (cell.input_register >= 0 ? "T-in" : "T")
                                                                        : (cell.input_register >= 0 ? "D-in" : "D");
            out << std::left << std::setw(22) << sig.name << std::setw(7) << (index >= 0 ? pin(index).name : "-")
                << std::setw(11) << cell_name(cell.index()) << std::setw(7) << kind << std::right
                << cell.sum.size() + (cell.pt0 ? 1 : 0) << "\n";
        }
        bool any = false;
        for (const auto& enable : enables_)
            if (enable.line >= 0) {
                if (!any)
                    out << "\nGlobal output enable  Source           Outputs\n";
                any = true;
                std::string source =
                    enable.signal >= 0 ? "pin " + std::string(pin(pin_of_[std::size_t(enable.signal)]).name)
                                       : "OE bus, GLB " + glb_name(enable.host);
                out << std::left << std::setw(22) << ("GOE" + std::to_string(enable.line)) << std::setw(17) << source
                    << std::right << enable.cells.size() << "\n";
            }
        if (work_.oscillator.used()) {
            // The macrocell of the oscillator gives up its feedback to OSCOUT
            // and drives DYNOSCDIS; that of the timer, TIMEROUT and TIMERRES.
            out << "\nOscillator            Macrocell  Signal\n";
            static const char* const names[2][2] = {{"OSCOUT", "DYNOSCDIS"}, {"TIMEROUT", "TIMERRES"}};
            for (int k = 0; k < 2; ++k)
                for (int io = 0; io < 2; ++io) {
                    const int s = io ? oscillator_input(k) : oscillator_output(k);
                    if (s >= 0)
                        out << std::left << std::setw(22) << names[k][io] << std::setw(11)
                            << cell_name(oscillator_cell(k)) << std::right << signal(s).name << "\n";
                }
            if (oscillator_output(1) >= 0)
                out << "TIMER_DIV             " << work_.oscillator.divider << "\n";
        }
        out << "\nInput                 Pin\n";
        for (std::size_t s = 0; s < work_.signals.size(); ++s)
            if (!work_.signals[s].has_logic() && pin_of_[s] >= 0)
                out << std::left << std::setw(22) << work_.signals[s].name << pin(pin_of_[s]).name << "\n";
        return out.str();
    }
};
}  // namespace

// The fit of a design with the pins it fixes.
static FitResult fit_pins(const Design& design, const Part& part, const FitOptions& options)
{
    // Two partitions: one by the GLB inputs alone, one that also groups the
    // registers that share controls. The second fit is taken when it needs
    // no more product terms and no more GLB inputs than the first. Each is
    // made with input registers, whose macrocells are fixed, and again
    // without them when it uses any: the fit with them is taken when it
    // succeeds and needs no more product terms and GLB inputs.
    auto attempt = [&](bool grouped) -> FitResult {
        Fitter fitter(design, part, options, grouped);
        std::optional<FitResult> with;
        try {
            with = fitter.run();
        } catch (const LogicError&) {
            if (!fitter.paired())
                throw;
        }
        if (with && !fitter.paired())
            return std::move(*with);
        auto plain            = options;
        plain.input_registers = false;
        if (!with)
            return Fitter(design, part, plain, grouped).run();
        try {
            auto without  = Fitter(design, part, plain, grouped).run();
            const auto& a = with->stats;
            if (a.product_terms > without.stats.product_terms || a.glb_inputs > without.stats.glb_inputs)
                return without;
        } catch (const LogicError&) {
        }
        return std::move(*with);
    };
    std::optional<FitResult> plain;
    std::exception_ptr failure;
    bool share_controls = false;
    try {
        plain = attempt(false);
    } catch (const LogicError&) {
        failure = std::current_exception();
    }
    std::optional<FitResult> chosen;
    try {
        auto grouped  = attempt(true);
        const auto& b = grouped.stats;
        if (!plain || (b.product_terms <= plain->stats.product_terms && b.glb_inputs <= plain->stats.glb_inputs)) {
            chosen = std::move(grouped);
            share_controls = true;
        }
    } catch (const LogicError&) {
        if (failure)
            std::rethrow_exception(failure);
    }
    if (!chosen)
        chosen = std::move(plain);
    const FitResult& result = *chosen;

    // Placements for speed with the same partition rule: one as above, and
    // one whose partition also keeps the critical nets of the fit for
    // density in fewer GLBs, each made with input registers and, when it
    // uses any, without them. The placement of the fastest of them (or the
    // first, when none is faster than the fit for density) is then made
    // once more with the allocation that keeps, in each GLB, the placement
    // whose sums settle first. The fastest fit is taken when it uses no
    // more macrocells, product terms or GLB inputs and shortens the longest
    // path (or, at an equal longest path, the sum of the paths); with timing
    // targets when it misses them by less first.
    if (!options.timing_driven || !options.speed)
        return result;
    const auto& speed = *options.speed;
    std::optional<FitResult> best;
    auto best_timing = timing_summary(result.netlist, speed);
    auto consider    = [&](FitResult&& fast) {
        const auto& a = result.stats;
        const auto& b = fast.stats;
        if (b.macrocells > a.macrocells ||
            b.logic_terms + b.control_terms + b.shared_terms > a.logic_terms + a.control_terms + a.shared_terms ||
            b.glb_inputs > a.glb_inputs)
            return false;
        const auto timing = timing_summary(fast.netlist, speed);
        if (!faster(timing, best_timing))
            return false;
        best_timing = timing;
        best        = std::move(fast);
        return true;
    };
    // With timing targets the nets are critical by their slack against the
    // targets, and also, for one more placement, as without targets: the
    // fit is then never further from the targets than the one made without
    // them.
    std::vector<Criticality> critical{criticality(result.netlist, speed)};
    if (!result.netlist.targets.empty()) {
        auto free = result.netlist;
        free.targets.clear();
        critical.push_back(criticality(free, speed));
    }
    // The placement of the fastest fit so far: its criticality and
    // whether it was made with input registers.
    const Criticality* best_by = nullptr;
    std::optional<bool> best_paired;
    auto place = [&](const Criticality* by, bool settle, std::optional<bool> paired) {
        for (bool input_registers : {true, false}) {
            if (paired && *paired != input_registers)
                continue;
            auto fast_options            = options;
            fast_options.input_registers = input_registers && options.input_registers;
            Fitter fitter(design, part, fast_options, share_controls, true, by, by ? &result.netlist : nullptr, 0,
                          settle);
            try {
                if (consider(fitter.run())) {
                    best_by     = by;
                    best_paired = input_registers;
                }
            } catch (const LogicError&) {
            }
            if (!fitter.paired())
                break;
        }
    };
    place(nullptr, false, std::nullopt);
    for (const auto& by : critical)
        place(&by, false, std::nullopt);
    place(best_paired ? best_by : nullptr, true, best_paired);

    // For speed above all, or for timing targets that no fit so far
    // meets: placements that spread the logic over more GLBs, which may
    // take more GLB inputs than the fit for density (no more macrocells
    // or product terms). Each further GLB that reads a signal adds tBLA
    // to its paths: the GLBs are added one at a time, until two more
    // bring nothing faster, from as many GLBs as the fit for density uses.
    if (!options.speed_first && (result.netlist.targets.empty() || best_timing.miss <= 0))
        return best ? std::move(*best) : result;
    const int glbs = part.die().n_glbs;
    int stale      = 0;
    for (int spread = std::max(result.stats.glbs, 1); spread <= glbs && stale < 2; ++spread) {
        bool improved        = false;
        auto consider_spread = [&](FitResult&& fast) {
            const auto& a = result.stats;
            const auto& b = fast.stats;
            if (b.macrocells > a.macrocells ||
                b.logic_terms + b.control_terms + b.shared_terms > a.logic_terms + a.control_terms + a.shared_terms)
                return;
            const auto timing = timing_summary(fast.netlist, speed);
            if (!faster(timing, best_timing))
                return;
            best_timing = timing;
            best        = std::move(fast);
            improved    = true;
        };
        auto place_spread = [&](const Criticality* by) {
            for (bool input_registers : {true, false}) {
                auto fast_options            = options;
                fast_options.input_registers = input_registers && options.input_registers;
                Fitter fitter(design, part, fast_options, share_controls, true, by, nullptr, spread);
                try {
                    consider_spread(fitter.run());
                } catch (const LogicError&) {
                }
                if (!fitter.paired())
                    break;
            }
        };
        place_spread(nullptr);
        for (const auto& by : critical)
            place_spread(&by);
        stale = improved ? 0 : stale + 1;
    }
    return best ? std::move(*best) : result;
}

// Registers and latches whose data is an input pin that the design
// leaves free (R.D = IN, the pin read as it is): the design with each such
// pin fixed on an I/O cell whose macrocell the fit `plain` gives the
// register or leaves free, so that the register can take the input
// register of the I/O cell. The macrocell of the register comes first,
// then a free one in its GLB, then one in another GLB (with `other_glbs`).
// Inputs that also clock or enable logic keep the pins the fitter gives
// them, and so do 5 V tolerant ones. nullopt when no pin is found.
static std::optional<Design> input_register_pins(const Design& design, const Part& part, const Netlist& plain,
                                                 bool other_glbs)
{
    const auto& package = *part.package;
    const auto& die     = part.die();
    std::vector<char> pin_used(std::size_t(package.n_pins));
    std::set<int> cells_used;
    for (const auto& s : plain.signals)
        if (s.pin >= 0)
            pin_used[std::size_t(s.pin)] = 1;
    for (const auto& c : plain.cells)
        cells_used.insert(c.cell);
    std::set<int> controls;
    for (const auto& sig : design.signals)
        for (const auto* cover : {&sig.clock, &sig.enable, &sig.reset, &sig.preset, &sig.output_enable})
            if (cover->present)
                for (const auto& p : cover->products)
                    for (const auto& l : p)
                        controls.insert(design.nets[std::size_t(l.net)].signal);
    auto upper = [](std::string text) {
        for (auto& c : text)
            c = char(std::toupper(static_cast<unsigned char>(c)));
        return text;
    };
    auto pinned = design;
    std::set<int> inputs;
    bool any = false;
    for (std::size_t r = 0; r < design.signals.size() && r < plain.signals.size(); ++r) {
        const auto& sig = design.signals[r];
        const bool stores =
            sig.storage == Storage::DRegister || sig.storage == Storage::TRegister || sig.storage == Storage::Latch;
        if (!stores || sig.exclusive.present || sig.data.inverted || sig.data.products.size() != 1 ||
            sig.data.products[0].size() != 1 || sig.data.products[0][0].negated || sig.cell >= 0 || sig.glb >= 0)
            continue;
        const auto& net = design.nets[std::size_t(sig.data.products[0][0].net)];
        const int s     = net.signal;
        const auto& in  = design.signals[std::size_t(s)];
        const auto type = upper(in.io_type.empty() ? design.default_io_type : in.io_type);
        if (net.kind != NetKind::Pad || in.has_logic() || !in.pin || !in.location.empty() || inputs.count(s) ||
            controls.count(s) || type.find("_5V") != std::string::npos)
            continue;
        const int c = plain.signals[r].cell;
        if (c < 0 || std::size_t(c) >= plain.cells.size())
            continue;
        const int at = plain.cells[std::size_t(c)].cell;
        // A register that drives a pin the design fixes must still reach
        // its I/O cell through the output routing.
        int own_io = -1;
        if (sig.pin && !sig.location.empty()) {
            const int index = find_pin(part, sig.location);
            if (index < 0 || package.pins[index].kind != LC4K_PAD_IO)
                continue;
            own_io = package.pins[index].index;
        }
        int best = -1, best_rank = 0;
        for (int i = 0; i < package.n_pins; ++i) {
            const auto& p = package.pins[i];
            if (p.kind != LC4K_PAD_IO || pin_used[std::size_t(i)])
                continue;
            const int io = p.index;
            if (own_io >= 0 && (io / LC4K_MCS != own_io / LC4K_MCS ||
                                (io % LC4K_MCS - int(die.orp_base[own_io % LC4K_MCS]) + 2 * LC4K_MCS) % LC4K_MCS >= 8))
                continue;
            const int rank = io == at                         ? 0
                             : cells_used.count(io)           ? -1
                             : io / LC4K_MCS == at / LC4K_MCS ? 1
                             : other_glbs                     ? 2
                                                              : -1;
            if (rank >= 0 && (best < 0 || rank < best_rank)) {
                best      = i;
                best_rank = rank;
            }
        }
        if (best < 0)
            continue;
        pin_used[std::size_t(best)] = 1;
        cells_used.insert(package.pins[best].index);
        inputs.insert(s);
        pinned.signals[std::size_t(s)].location = package.pins[best].name;
        any                                     = true;
    }
    if (!any)
        return std::nullopt;
    return pinned;
}

// A register or latch whose data is an input pin uses the input register
// of the pin's I/O cell where the design fixes the pin. Where it leaves
// the pin free, the fitter fits again with the pin on an I/O cell whose
// macrocell is free for the register, and keeps that fit when it takes no
// more macrocells, product terms or GLB inputs, its longest path is no
// longer (with timing targets: it misses them by no more) and it uses
// more input registers.
FitResult fit(const Design& design, const Part& part, const FitOptions& options)
{
    auto plain = fit_pins(design, part, options);
    if (!options.input_registers)
        return plain;
    auto inputs = [](const FitResult& fit) {
        return std::count_if(fit.netlist.cells.begin(), fit.netlist.cells.end(),
                             [](const TimedCell& c) { return c.input >= 0; });
    };
    auto no_worse = [&](const FitResult& paired) {
        const auto& a = plain.stats;
        const auto& b = paired.stats;
        if (inputs(paired) <= inputs(plain) || b.macrocells > a.macrocells || b.product_terms > a.product_terms ||
            b.logic_terms + b.control_terms + b.shared_terms > a.logic_terms + a.control_terms + a.shared_terms ||
            b.glb_inputs > a.glb_inputs)
            return false;
        if (!options.speed)
            return true;
        const auto x = timing_summary(plain.netlist, *options.speed);
        const auto y = timing_summary(paired.netlist, *options.speed);
        return y.worst <= x.worst && (y.miss < x.miss || (y.miss == x.miss && y.misses <= x.misses));
    };
    // With pins in other GLBs too, then without them.
    std::optional<Design> tried;
    for (bool other_glbs : {true, false}) {
        const auto pinned = input_register_pins(design, part, plain.netlist, other_glbs);
        if (!pinned || (tried && std::equal(pinned->signals.begin(), pinned->signals.end(), tried->signals.begin(),
                                            [](const Signal& x, const Signal& y) { return x.location == y.location; })))
            continue;
        tried = pinned;
        try {
            auto paired = fit_pins(*pinned, part, options);
            if (no_worse(paired))
                return paired;
        } catch (const LogicError&) {
        }
    }
    return plain;
}

std::string jedec_text(const FuseImage& image, unsigned row_width)
{
    std::ostringstream body;
    body << '\x02' << "OpenMACHXL machfitr, " << image.device << "*\r\n";
    for (const auto& note : image.notes)
        body << "NOTE " << note << "*\r\n";
    body << "QP" << image.pin_count << "*\r\nQF" << image.fuses.size() << "*\r\nG0*\r\nF0*\r\nL00000\r\n";
    unsigned checksum = 0;
    for (std::size_t i = 0; i < image.fuses.size(); ++i) {
        body << char('0' + image.fuses[i]);
        if ((i + 1) % row_width == 0)
            body << "\r\n";
        checksum += unsigned(image.fuses[i]) << (i % 8);
    }
    body << "*\r\nC" << std::uppercase << std::hex << std::setw(4) << std::setfill('0') << (checksum & 0xffff)
         << "*\r\n\x03";
    const auto text       = body.str();
    unsigned transmission = 0;
    for (unsigned char c : text)
        transmission += c;
    std::ostringstream out;
    out << text << std::uppercase << std::hex << std::setw(4) << std::setfill('0') << (transmission & 0xffff) << "\r\n";
    return out.str();
}
}  // namespace lc4k
}  // namespace machxl
