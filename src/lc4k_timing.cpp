#include "lc4k_timing.hpp"
#include "logic.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <functional>
#include <set>
#include <sstream>

namespace machxl {
namespace lc4k {
namespace {
// The delays of each grade in units of 10 ps, in the order of enum
// TimingParameter: tIN tGCLK_IN tGOE tBUF tEN tDIS tROUTE tPDb tPDi tMCELL
// tFBK tS tS_PT tST tST_PT tH tHT tSL tSL_PT tHL tCOi tCES tCEH tGOi tPDLi
// tSRi tSRR tBCLK tPTCLK tBSR tPTSR tPTOE tGPTOE tORP tEXP tBLA tSLW tINREG
// tINDIO tSIR tSIR_PT tHIR tHIR_PT.
const SpeedGrade v_grades[] = {
    {"25", "2.5", {60,  78, 204, 85, 96,  96,  61, 44,  64,  45,  0,   92, 142, 112, 142, 88, 88, 92, 142, 117, 52, 225,
                   188, 33, 25,  28, 167, 112, 87, 183, 111, 183, 283, 5,  33,  3,   100, 11, 95, 82, 145, 88,  88}},
    {"27", "2.7", {60,  128, 254, 85,  96,  96, 81,  44,  64,  55,  0,   112, 132, 132, 132,
                   68,  68,  112, 132, 117, 52, 225, 188, 33,  25,  28,  167, 112, 87,  183,
                   141, 213, 413, 5,   33,  5,  100, 31,  100, 137, 145, 63,  63}},
    {"3", "3", {70,  128, 304, 85,  96,  96, 101, 44,  64,  55,  0,   102, 132, 122, 132,
                98,  98,  102, 132, 117, 52, 225, 188, 33,  25,  28,  167, 112, 87,  183,
                151, 233, 533, 5,   33,  5,  100, 31,  100, 127, 145, 73,  73}},
    {"35", "3.5", {70,  128, 354, 85,  96,  96, 101, 94,  94,  65,  0,   92,  132, 112, 132,
                   108, 108, 92,  132, 117, 52, 225, 188, 33,  25,  28,  167, 112, 87,  183,
                   161, 283, 533, 5,   33,  5,  100, 31,  100, 127, 145, 73,  73}},
    {"5", "5", {95,  183, 404, 100, 96,  96, 151, 154, 94,  105, 0,   132, 132, 152, 132,
                168, 168, 132, 132, 117, 52, 225, 188, 33,  25,  28,  167, 112, 87,  183,
                251, 358, 558, 5,   33,  5,  100, 56,  100, 152, 145, 68,  68}},
    {"75", "7.5", {150, 228, 604, 150, 96,  96, 226, 224, 124, 145, 0,   157, 132, 177, 132,
                   293, 293, 157, 132, 117, 67, 225, 188, 33,  25,  28,  167, 112, 87,  183,
                   341, 428, 558, 5,   33,  5,  100, 96,  100, 157, 145, 118, 118}},
    {"10", "10", {200, 328, 704, 150, 96,  96,  326, 324, 174, 195, 0,   157, 132, 177, 132,
                  393, 393, 157, 132, 117, 117, 225, 188, 33,  25,  28,  167, 62,  87,  183,
                  341, 428, 578, 5,   33,  5,   100, 146, 100, 157, 145, 118, 118}},
};
const SpeedGrade zc_grades[] = {
    {"35", "3.5", {75,  160, 225, 75,  225, 135, 160, 40, 25,  65, 5,   80,  135, 100, 155,
                   140, 140, 80,  155, 140, 65,  100, 0,  40,  30, 28,  200, 130, 150, 110,
                   122, 240, 190, 40,  40,  4,   100, 91, 100, 94, 145, 106, 88}},
    {"37", "3.7", {80,  160, 225, 90,  225, 135, 160, 40,  25,  75, 0,   95,  195, 115, 175,
                   155, 155, 95,  195, 180, 70,  200, 0,   33,  25, 28,  167, 150, 170, 183,
                   202, 335, 235, 40,  40,  5,   100, 100, 100, 90, 145, 120, 100}},
    {"42", "4.2", {75,  195, 230, 90,  250, 250, 215, 40,  65,  85,  0,   90,  190, 110, 210,
                   180, 180, 90,  190, 180, 65,  200, 0,   33,  25,  127, 180, 155, 155, 183,
                   183, 260, 260, 40,  45,  5,   100, 100, 130, 150, 145, 110, 100}},
    {"45", "4.5", {95,  195, 300, 110, 250, 250, 225, 20,  45,  65,  35,  100, 210, 120, 230,
                   190, 190, 100, 210, 200, 75,  200, 0,   33,  25,  97,  180, 155, 155, 183,
                   183, 250, 430, 40,  45,  5,   100, 100, 130, 130, 145, 130, 100}},
    {"5", "5", {125, 205, 350, 100, 250, 250, 205, 70,  65,  65,  5,   110, 190, 130, 210,
                190, 190, 100, 190, 200, 115, 200, 0,   33,  25,  97,  180, 155, 155, 183,
                183, 270, 420, 40,  45,  5,   100, 100, 130, 110, 145, 150, 100}},
    {"75", "7.5", {180, 215, 430, 130, 270, 270, 250, 190, 100, 100, 5,   135, 245, 155, 275,
                   315, 315, 165, 215, 117, 105, 200, 0,   33,  25,  28,  167, 125, 125, 183,
                   272, 200, 350, 40,  50,  5,   100, 100, 130, 75,  145, 195, 118}},
};
// The ZE parts have no fast path past the output routing: tPDb is 0. The
// -4 grade of the LC4032ZE and that of the LC4064ZE differ.
const SpeedGrade ze_grades[] = {
    {"4", "4", {85, 160, 225, 75, 225, 135, 160, 0,   25,  65,  55,  70, 125, 90, 145, 150, 150, 70, 145, 140, 35, 100,
                0,  40,  30,  30, 200, 120, 140, 110, 120, 230, 180, 30, 40,  4,  100, 90,  100, 85, 145, 115, 90}},
    {"4", "4", {90, 160, 225, 90, 225, 135, 170, 0,   25,  65,  55,  85, 185, 105, 165, 165, 165, 95, 185, 180, 40, 200,
                0,  35,  25,  30, 170, 130, 150, 185, 190, 315, 215, 30, 40,  5,   100, 100, 100, 80, 145, 130, 110}},
    {"5", "5", {105, 195, 300, 110, 250, 250, 225, 0,   45,  65,  75,  90,  200, 110, 220,
                200, 200, 90,  200, 200, 45,  200, 0,   35,  25,  95,  180, 145, 145, 185,
                185, 240, 420, 30,  45,  5,   100, 100, 160, 120, 145, 140, 110}},
    {"7", "7", {190, 215, 430, 130, 270, 270, 250, 0,   50,  100, 30,  125, 235, 145, 265,
                325, 325, 155, 205, 117, 75,  200, 0,   33,  25,  28,  167, 95,  115, 183,
                272, 190, 340, 30,  50,  5,   100, 100, 260, 65,  145, 205, 120}},
};

// The grades of a device, fastest first.
std::vector<const SpeedGrade*> grades_of(const Part& part)
{
    const int cells       = part.die().n_glbs * LC4K_MCS;
    const bool automotive = std::string(part.device->name).compare(0, 2, "LA") == 0;
    std::vector<const SpeedGrade*> grades;
    auto add = [&](const SpeedGrade* table, std::size_t n, std::initializer_list<const char*> names) {
        for (const char* name : names)
            for (std::size_t i = 0; i < n; ++i)
                if (std::string(table[i].name) == name)
                    grades.push_back(&table[i]);
    };
    switch (part.device->series) {
    case LC4K_SERIES_ZE:
        if (cells <= 64)
            grades.push_back(&ze_grades[cells <= 32 ? 0 : 1]);
        grades.push_back(&ze_grades[2]);
        grades.push_back(&ze_grades[3]);
        break;
    case LC4K_SERIES_ZC: {
        const auto n = std::size(zc_grades);
        if (automotive)
            add(zc_grades, n, {"75"});
        else if (cells <= 32)
            add(zc_grades, n, {"35", "5", "75"});
        else if (cells <= 64)
            add(zc_grades, n, {"37", "5", "75"});
        else
            add(zc_grades, n, {cells <= 128 ? "42" : "45", "75"});
        break;
    }
    default: {
        const auto n = std::size(v_grades);
        if (automotive)
            add(v_grades, n, {"75"});
        else
            add(v_grades, n, {cells <= 64 ? "25" : cells <= 128 ? "27" : cells <= 256 ? "3" : "35", "5", "75", "10"});
        break;
    }
    }
    return grades;
}

// "-7.5", "7.5", "75" -> "75"
std::string grade_key(std::string text)
{
    text.erase(std::remove_if(text.begin(), text.end(), [](char c) { return c == ' ' || c == '.'; }), text.end());
    if (!text.empty() && text[0] == '-')
        text.erase(0, 1);
    return text;
}

// The grade in a part number: the digits after the first '-'.
std::string label_grade(const std::string& label)
{
    const auto dash = label.find('-');
    if (dash == std::string::npos)
        return {};
    std::string digits;
    for (auto i = dash + 1; i < label.size() && std::isdigit(static_cast<unsigned char>(label[i])); ++i)
        digits += label[i];
    return digits;
}

std::string upper(std::string text)
{
    for (auto& c : text)
        c = char(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

// The base standard of an I/O type: open drain and 5 V tolerant variants
// have the adders of their standard.
std::string base_standard(const std::string& io_type)
{
    auto type = upper(io_type);
    for (const char* suffix : {"_5V", "_OD"})
        if (const auto at = type.find(suffix); at != std::string::npos)
            type.erase(at, std::string(suffix).size());
    type.erase(std::remove(type.begin(), type.end(), ' '), type.end());
    return type;
}

std::string ns(int t)
{
    if (t < 0)
        return "-";
    char text[32];
    std::snprintf(text, sizeof text, "%d.%02d", t / 100, t % 100);
    return text;
}

std::string pad(const std::string& text, std::size_t width)
{
    return text.size() >= width ? text + " " : text + std::string(width - text.size(), ' ');
}

std::string rpad(const std::string& text, std::size_t width)
{
    return text.size() >= width ? " " + text : std::string(width - text.size(), ' ') + text;
}

// Arrival times of a signal from each start point: the input pins and the
// register outputs. -1 where there is no path.
struct Arrival
{
    std::vector<int> max, min;
    explicit Arrival(std::size_t n = 0) : max(n, -1), min(n, -1) {}
    bool any() const
    {
        return std::any_of(max.begin(), max.end(), [](int t) { return t >= 0; });
    }
    // This arrival delayed by d.
    Arrival plus(int d) const
    {
        Arrival a = *this;
        for (std::size_t i = 0; i < max.size(); ++i)
            if (a.max[i] >= 0) {
                a.max[i] += d;
                a.min[i] += d;
            }
        return a;
    }
    // The latest and earliest of both.
    void merge(const Arrival& other)
    {
        for (std::size_t i = 0; i < max.size(); ++i) {
            if (other.max[i] < 0)
                continue;
            if (max[i] < 0) {
                max[i] = other.max[i];
                min[i] = other.min[i];
            } else {
                max[i] = std::max(max[i], other.max[i]);
                min[i] = std::min(min[i], other.min[i]);
            }
        }
    }
};

// The worst of a set of paths: its delay and its start point.
struct Worst
{
    int delay = -1;
    int from  = -1;
    void add(int d, int start)
    {
        if (d > delay) {
            delay = d;
            from  = start;
        }
    }
};

class Analysis
{
   public:
    Analysis(const Netlist& n, const SpeedGrade& speed) : n_(n), speed_(speed), t_(speed.t)
    {
        const auto nets = n_.nets.size();
        route_.assign(nets, t_[T_ROUTE]);
        std::vector<std::set<int>> glbs(nets);
        for (const auto& r : n_.routes)
            if (r.net >= 0 && std::size_t(r.net) < nets)
                glbs[std::size_t(r.net)].insert(r.glb);
        for (std::size_t i = 0; i < nets; ++i)
            if (glbs[i].size() > 1)
                route_[i] += t_[T_BLA] * int(glbs[i].size() - 1);
        net_.resize(nets);
        out_.resize(n_.cells.size());
        pin_clock_.resize(n_.cells.size());
        state_.assign(n_.cells.size(), 0);
        clock_state_.assign(n_.cells.size(), 0);
    }

    std::size_t starts() const { return n_.signals.size() + n_.cells.size(); }
    bool register_start(std::size_t s) const { return s >= n_.signals.size(); }
    int start_cell(std::size_t s) const { return int(s - n_.signals.size()); }
    std::size_t start_of_cell(int c) const { return n_.signals.size() + std::size_t(c); }

    std::string start_name(int s) const
    {
        if (s < 0)
            return "-";
        if (register_start(std::size_t(s)))
            return n_.cells[std::size_t(start_cell(std::size_t(s)))].name;
        return n_.signals[std::size_t(s)].name;
    }

    // An input pin to the output of its input buffer.
    int input_buffer(int s, int buffer) const
    {
        return t_[buffer] + input_adder(n_.part, n_.signals[std::size_t(s)].io_type);
    }

    // A clock pin that logic reads has the input buffer of the other pins.
    int data_buffer(int s) const { return input_buffer(s, T_IN); }

    // A net at the inputs of the GLBs that read it.
    const Arrival& net(int index)
    {
        auto& slot = net_[std::size_t(index)];
        if (slot)
            return *slot;
        Arrival a(starts());
        const auto& net = n_.nets[std::size_t(index)];
        const auto& sig = n_.signals[std::size_t(net.signal)];
        if (sig.oscillator >= 0) {
            const int d =
                oscillator_delay(sig.oscillator, n_.oscillator.divider, speed_) + t_[T_FBK] + route_[std::size_t(index)];
            a.max[std::size_t(net.signal)] = d;
            a.min[std::size_t(net.signal)] = d;
        } else if (net.kind == NetKind::Feedback && sig.cell >= 0) {
            a = out(sig.cell).plus(t_[T_FBK] + route_[std::size_t(index)]);
        } else if (sig.pin >= 0) {
            const int d                    = data_buffer(net.signal) + route_[std::size_t(index)];
            a.max[std::size_t(net.signal)] = d;
            a.min[std::size_t(net.signal)] = d;
        }
        slot = std::move(a);
        return *slot;
    }

    // A product term: it settles with the latest literal and may change
    // with the earliest.
    Arrival product(const Product& p)
    {
        Arrival a(starts());
        for (const auto& l : p) {
            const auto& b = net(l.net);
            for (std::size_t i = 0; i < a.max.size(); ++i) {
                if (b.max[i] < 0)
                    continue;
                a.max[i] = std::max(a.max[i], b.max[i]);
                a.min[i] = a.min[i] < 0 ? b.min[i] : std::min(a.min[i], b.min[i]);
            }
        }
        return a;
    }

    // The sum of a macrocell at its XOR gate; the pad at an input
    // register.
    Arrival data(int c)
    {
        const auto& cell = n_.cells[std::size_t(c)];
        Arrival a(starts());
        if (cell.input >= 0) {
            const int d                    = data_buffer(cell.input) + t_[T_INREG] + (n_.zero_hold ? t_[T_INDIO] : 0);
            a.max[std::size_t(cell.input)] = d;
            a.min[std::size_t(cell.input)] = d;
            return a;
        }
        for (std::size_t i = 0; i < cell.sum.size(); ++i) {
            const int steps = i < cell.steps.size() ? cell.steps[i] : 0;
            a.merge(product(cell.sum[i]).plus(t_[T_MCELL] + steps * t_[T_EXP]));
        }
        if (cell.pt0)
            a.merge(product(*cell.pt0).plus(t_[T_MCELL]));
        return a;
    }

    // The output of a macrocell. A register output is a start point of its
    // own; a latch passes its input while it is open.
    const Arrival& out(int c)
    {
        auto& slot = out_[std::size_t(c)];
        if (slot)
            return *slot;
        Arrival a(starts());
        if (state_[std::size_t(c)]) {
            // A loop of combinatorial logic: no path is counted twice.
            return empty_ = Arrival(starts());
        }
        state_[std::size_t(c)] = 1;
        const auto& cell       = n_.cells[std::size_t(c)];
        if (cell.storage == Storage::Combinatorial)
            a = data(c).plus(t_[T_PDI]);
        else {
            if (cell.storage == Storage::Latch)
                a = data(c).plus(t_[T_PDLI]);
            a.max[start_of_cell(c)] = 0;
            a.min[start_of_cell(c)] = 0;
        }
        state_[std::size_t(c)] = 0;
        slot                   = std::move(a);
        return *slot;
    }

    // What the pin of an output takes: the output of its macrocell, or on
    // the fast path the sum of its cluster.
    Arrival pin_data(int c)
    {
        const auto& cell = n_.cells[std::size_t(c)];
        if (!cell.fast_path)
            return out(c);
        Arrival a(starts());
        for (const auto& p : cell.sum)
            a.merge(product(p));
        if (cell.pt0)
            a.merge(product(*cell.pt0));
        return a.plus(t_[T_PDB]);
    }

    // The clock of a register or the gate of a latch at the macrocell.
    Arrival clock(int c)
    {
        const auto& cell = n_.cells[std::size_t(c)];
        Arrival a(starts());
        switch (cell.clock) {
        case ClockSource::Block:
            if (cell.clock_signal >= 0) {
                const int d                           = input_buffer(cell.clock_signal, T_GCLK_IN);
                a.max[std::size_t(cell.clock_signal)] = d;
                a.min[std::size_t(cell.clock_signal)] = d;
            }
            break;
        case ClockSource::Term:
            if (cell.clock_term)
                a = product(cell.clock_term->product).plus(t_[T_PTCLK]);
            break;
        case ClockSource::Shared:
            if (cell.clock_term)
                a = product(cell.clock_term->product).plus(t_[T_BCLK]);
            break;
        case ClockSource::None:
            break;
        }
        return a;
    }

    // The clock of a register from the pins. A term clock that reads pins
    // counts from those pins (register outputs in it gate the clock); one
    // from register outputs only (a derived clock) from the clocks of
    // those registers.
    const Arrival& pin_clock(int c)
    {
        auto& slot = pin_clock_[std::size_t(c)];
        if (slot)
            return *slot;
        if (clock_state_[std::size_t(c)])
            return empty_ = Arrival(starts());
        clock_state_[std::size_t(c)] = 1;
        const auto k                 = clock(c);
        Arrival a(starts());
        for (std::size_t s = 0; s < n_.signals.size(); ++s) {
            a.max[s] = k.max[s];
            a.min[s] = k.min[s];
        }
        const bool pins = a.any();
        for (std::size_t s = n_.signals.size(); s < starts() && !pins; ++s) {
            if (k.max[s] < 0)
                continue;
            const int r  = start_cell(s);
            const int cq = clock_to_out(n_.cells[std::size_t(r)]);
            auto from    = pin_clock(r);
            for (std::size_t p = 0; p < n_.signals.size(); ++p)
                if (from.max[p] >= 0) {
                    from.max[p] += cq + k.max[s];
                    from.min[p] += cq + k.min[s];
                }
            a.merge(from);
        }
        clock_state_[std::size_t(c)] = 0;
        slot                         = std::move(a);
        return *slot;
    }

    // Whether a register has a clock from register outputs only.
    bool derived(int c)
    {
        const auto k = clock(c);
        for (std::size_t s = 0; s < n_.signals.size(); ++s)
            if (k.max[s] >= 0)
                return false;
        return k.any();
    }

    // From the clock of a register to its output.
    int clock_to_out(const TimedCell& cell) const { return t_[cell.storage == Storage::Latch ? T_GOI : T_COI]; }

    Arrival enable(int c)
    {
        const auto& cell = n_.cells[std::size_t(c)];
        if (cell.enable == EnableSource::Always || !cell.enable_term)
            return Arrival(starts());
        return product(cell.enable_term->product).plus(t_[cell.enable == EnableSource::Term ? T_PTCLK : T_BCLK]);
    }

    // A set or reset at the register output.
    Arrival initialization(int c)
    {
        const auto& cell = n_.cells[std::size_t(c)];
        Arrival a(starts());
        if (cell.init_term)
            a.merge(product(cell.init_term->product)
                        .plus(t_[cell.init == InitSource::Shared ? T_BSR : T_PTSR] + t_[T_SRI]));
        if (cell.async_term)
            a.merge(product(cell.async_term->product).plus(t_[T_PTSR] + t_[T_SRI]));
        return a;
    }

    int setup(const TimedCell& cell) const
    {
        const bool block = cell.clock == ClockSource::Block;
        if (cell.input >= 0 && cell.storage == Storage::DRegister)
            return t_[block ? T_SIR : T_SIR_PT];
        switch (cell.storage) {
        case Storage::TRegister:
            return t_[block ? T_ST : T_ST_PT];
        case Storage::Latch:
            return t_[block ? T_SL : T_SL_PT];
        default:
            return t_[block ? T_S : T_S_PT];
        }
    }

    int hold(const TimedCell& cell) const
    {
        if (cell.input >= 0 && cell.storage != Storage::Latch)
            return t_[cell.clock == ClockSource::Block ? T_HIR : T_HIR_PT];
        return t_[cell.storage == Storage::TRegister ? T_HT : cell.storage == Storage::Latch ? T_HL : T_H];
    }

    // From the macrocell output to the pin, and the enable of the pin.
    int output_buffer(const TimedCell& cell) const
    {
        return (cell.orp_bypass || cell.fast_path ? 0 : t_[T_ORP]) + t_[T_BUF] + output_adder(n_.part, cell.io_type) +
               (cell.slow ? t_[T_SLW] : 0);
    }

    // The output enable of a pin at its buffer: enabled (or disabled with
    // `disable`).
    Arrival output_enable(const TimedCell& cell, bool disable)
    {
        const int buffer = disable ? t_[T_DIS] + output_adder(n_.part, cell.io_type)
                                   : t_[T_EN] + output_adder(n_.part, cell.io_type) + (cell.slow ? t_[T_SLW] : 0);
        Arrival a(starts());
        if (cell.output_enable == OutputEnableSource::Term && cell.enable_out)
            a = product(cell.enable_out->product).plus(t_[T_PTOE] + buffer);
        else if (cell.output_enable == OutputEnableSource::Global)
            for (const auto& e : n_.enables) {
                if (e.line != cell.goe)
                    continue;
                if (e.signal >= 0) {
                    const int d                  = input_buffer(e.signal, T_GOE) + buffer;
                    a.max[std::size_t(e.signal)] = d;
                    a.min[std::size_t(e.signal)] = d;
                } else if (e.term)
                    a = product(e.term->product).plus(t_[T_GPTOE] + buffer);
            }
        return a;
    }

    const Netlist& n_;
    const SpeedGrade& speed_;
    const int* t_;
    std::vector<int> route_;
    std::vector<std::optional<Arrival>> net_, out_, pin_clock_;
    std::vector<char> state_, clock_state_;
    Arrival empty_;
};

std::string pin_name(const Netlist& n, int pin)
{
    return pin >= 0 ? n.part.package->pins[pin].name : "-";
}

std::string cell_label(int cell)
{
    char text[16];
    lc4k_cell_name(cell, text, sizeof text);
    return text;
}
}  // namespace

const SpeedGrade& speed_grade(const Part& part, const std::string& grade, const std::string& fallback)
{
    const auto grades = grades_of(part);
    auto wanted       = grade_key(grade);
    if (wanted.empty())
        wanted = label_grade(part.label);
    if (wanted.empty())
        wanted = grade_key(fallback);
    if (wanted.empty())
        return *grades.front();
    for (const auto* g : grades)
        if (wanted == g->name)
            return *g;
    throw LogicError(std::string(part.device->name) + " has no speed grade -" + wanted + "; it has " +
                     speed_grades(part));
}

std::string speed_grades(const Part& part)
{
    std::string text;
    for (const auto* g : grades_of(part))
        text += (text.empty() ? "-" : " -") + std::string(g->name);
    return text;
}

int oscillator_delay(int k, long divider, const SpeedGrade& speed)
{
    // tOSCOD 4.0 ns; tTMRCO 6.0, 7.5, 12.5 ns for 7, 10, 20 divider bits,
    // 2.0 ns more at -7.
    if (!k)
        return 400;
    return (divider == 128 ? 600 : divider == 1024 ? 750 : 1250) + (std::string(speed.name) == "7" ? 200 : 0);
}

int oscillator_control_delay(int k, const SpeedGrade& speed)
{
    // tOSCEN 5.0 ns (the oscillator from enabled to stable) and tOSCOD;
    // tTMRRSTO 5.0 ns (TIMERRES to TIMEROUT low), 2.0 ns more at -7.
    if (!k)
        return 500 + oscillator_delay(0, 0, speed);
    return 500 + (std::string(speed.name) == "7" ? 200 : 0);
}

int input_adder(const Part& part, const std::string& io_type)
{
    const auto type = base_standard(io_type);
    const bool ze   = part.device->series == LC4K_SERIES_ZE;
    if (type == "LVTTL")
        return 60;
    if (type == "LVCMOS33" || type == "LVCMOS25" || type == "PCI")
        return ze ? 80 : 60;
    if (type == "LVCMOS15")
        return ze ? 20 : 0;
    return 0;
}

int output_adder(const Part& part, const std::string& io_type)
{
    const auto type = base_standard(io_type);
    if (type == "LVTTL" || type == "LVCMOS33" || type == "PCI")
        return 20;
    if (type == "LVCMOS25")
        return 10;
    if (type == "LVCMOS15")
        return part.device->series == LC4K_SERIES_ZE ? 20 : 0;
    return 0;
}

namespace {
// The path delay section, and in `worst` the longest of tPD, tCO, tSU and
// the register to register paths.
std::string analyse(const Netlist& n, const SpeedGrade& speed, bool all, TimingSummary& summary)
{
    long long total = 0;
    Analysis a(n, speed);
    const auto* t     = speed.t;
    const auto nsig   = n.signals.size();
    const auto ncells = n.cells.size();
    std::ostringstream out;
    out << "\n** Path Delays **\n\n";
    out << "Timing model : " << n.part.device->name << ", speed grade -" << speed.name << " (" << speed.ns << " ns)\n";
    out << "Grades       : " << speed_grades(n.part) << "\n";
    out << "The delays follow the internal timing model of the device: worst-case\n"
           "estimates in ns, summed along the paths of the fitted design.\n\n";

    // The timing targets: the longest path each one constrains, and the
    // longest path none constrains.
    std::vector<int> actual(n.targets.size(), -1);
    int free_worst = -1;
    auto record    = [&](TimingTarget::Kind kind, int delay, const std::string& from, const std::string& to) {
        bool constrained = false;
        for (std::size_t i = 0; i < n.targets.size(); ++i) {
            const auto& target = n.targets[i];
            if (target.kind != kind)
                continue;
            if ((target.from.empty() || target.from == from) && (target.to.empty() || target.to == to)) {
                actual[i]   = std::max(actual[i], delay);
                constrained = true;
            }
        }
        if (!constrained)
            free_worst = std::max(free_worst, delay);
    };

    struct Path
    {
        std::string kind;
        int delay;
        std::string from, to, via;
    };
    std::vector<Path> paths;
    Worst worst_pd, worst_co, worst_su;
    std::string worst_pd_to, worst_co_to, worst_su_to;

    std::vector<Arrival> clocks;
    for (std::size_t c = 0; c < ncells; ++c)
        clocks.push_back(n.cells[c].storage == Storage::Combinatorial ? Arrival(a.starts()) : a.pin_clock(int(c)));

    // Outputs.
    out << "Outputs\n"
        << pad("Pin", 6) << pad("Output", 16) << pad("Type", 5) << pad("Slew", 5) << pad("Path", 7) << rpad("tPD", 6)
        << " " << pad("from", 16) << rpad("tCO", 6) << " " << pad("clock", 16) << rpad("tR", 6) << " "
        << pad("from", 16) << rpad("tOE", 6) << rpad("tOD", 7) << " OE\n";
    std::vector<Arrival> inits;
    for (std::size_t c = 0; c < ncells; ++c)
        inits.push_back(n.cells[c].storage == Storage::Combinatorial ? Arrival(a.starts()) : a.initialization(int(c)));
    for (std::size_t c = 0; c < ncells; ++c) {
        const auto& cell = n.cells[c];
        if (cell.pin < 0)
            continue;
        const int buffer = a.output_buffer(cell);
        const auto o     = a.pin_data(int(c));
        Worst pd, co, re, oe, od;
        // A set or reset of a register on the way.
        auto reset_to_out = [&](std::size_t s, int rest) {
            const auto& r = inits[std::size_t(a.start_cell(s))];
            for (std::size_t p = 0; p < nsig; ++p)
                if (r.max[p] >= 0) {
                    re.add(r.max[p] + rest, int(p));
                    if (all)
                        paths.push_back({"tR", r.max[p] + rest, n.signals[p].name, cell.name,
                                         n.cells[std::size_t(a.start_cell(s))].name});
                }
        };
        auto clock_to_out = [&](std::size_t s, int rest) {
            const int r   = a.start_cell(s);
            const auto& k = clocks[std::size_t(r)];
            for (std::size_t p = 0; p < nsig; ++p)
                if (k.max[p] >= 0) {
                    const int d = k.max[p] + a.clock_to_out(n.cells[std::size_t(r)]) + rest;
                    co.add(d, int(p));
                    record(TimingTarget::CO, d, n.signals[p].name, cell.name);
                    if (all)
                        paths.push_back({"tCO", d, n.signals[p].name, cell.name, n.cells[std::size_t(r)].name});
                }
        };
        for (std::size_t s = 0; s < a.starts(); ++s) {
            if (o.max[s] < 0)
                continue;
            if (!a.register_start(s)) {
                pd.add(o.max[s] + buffer, int(s));
                record(TimingTarget::PD, o.max[s] + buffer, n.signals[s].name, cell.name);
                if (all)
                    paths.push_back({"tPD", o.max[s] + buffer, n.signals[s].name, cell.name, {}});
            } else {
                clock_to_out(s, o.max[s] + buffer);
                reset_to_out(s, o.max[s] + buffer);
            }
        }
        const auto en  = a.output_enable(cell, false);
        const auto dis = a.output_enable(cell, true);
        for (std::size_t s = 0; s < a.starts(); ++s) {
            if (en.max[s] < 0)
                continue;
            if (!a.register_start(s)) {
                oe.add(en.max[s], int(s));
                od.add(dis.max[s], int(s));
                if (all) {
                    paths.push_back({"tOE", en.max[s], n.signals[s].name, cell.name, {}});
                    paths.push_back({"tOD", dis.max[s], n.signals[s].name, cell.name, {}});
                }
            } else
                clock_to_out(s, en.max[s]);
        }
        if (pd.delay > worst_pd.delay)
            worst_pd_to = cell.name;
        worst_pd.add(pd.delay, pd.from);
        total += std::max({pd.delay, co.delay, re.delay, 0});
        if (co.delay > worst_co.delay)
            worst_co_to = cell.name;
        worst_co.add(co.delay, co.from);
        const char* type   = cell.storage == Storage::Combinatorial ? "C"
                             : cell.storage == Storage::Latch       ? "L"
                             : cell.storage == Storage::TRegister   ? "T"
                                                                    : "D";
        const char* enable = cell.output_enable == OutputEnableSource::Always ? "on"
                             : cell.output_enable == OutputEnableSource::Off  ? "off"
                             : cell.output_enable == OutputEnableSource::Term ? "PT"
                                                                              : "global";
        out << pad(pin_name(n, cell.pin), 6) << pad(cell.name, 16) << pad(type, 5)
            << pad(cell.slow ? "slow" : "fast", 5)
            << pad(cell.fast_path    ? "5-PT"
                   : cell.orp_bypass ? "direct"
                                     : "ORP",
                   7)
            << rpad(ns(pd.delay), 6) << " " << pad(a.start_name(pd.from), 16) << rpad(ns(co.delay), 6) << " "
            << pad(a.start_name(co.from), 16) << rpad(ns(re.delay), 6) << " " << pad(a.start_name(re.from), 16)
            << rpad(ns(oe.delay), 6) << rpad(ns(od.delay), 7) << " " << enable << "\n";
    }

    // Registers.
    out << "\nRegisters\n"
        << pad("MC", 6) << pad("Register", 16) << pad("Type", 5) << pad("Clock", 16) << pad("Kind", 8) << rpad("tSU", 6)
        << rpad("tH", 6) << " " << pad("data", 16) << rpad("tSU CE", 7) << rpad("tH CE", 7) << "\n";
    for (std::size_t c = 0; c < ncells; ++c) {
        const auto& cell = n.cells[c];
        if (cell.storage == Storage::Combinatorial)
            continue;
        const auto& k  = clocks[c];
        const bool der = a.derived(int(c));
        // The clock reference: the clock pins.
        int kmax = -1, kmin = -1, kfrom = -1;
        for (std::size_t s = 0; s < nsig; ++s) {
            if (k.max[s] < 0)
                continue;
            if (k.max[s] > kmax) {
                kmax  = k.max[s];
                kfrom = int(s);
            }
            kmin = kmin < 0 ? k.min[s] : std::min(kmin, k.min[s]);
        }
        Worst su, ce;
        int hold = -1, ce_hold = -1;
        const auto d = a.data(int(c));
        const int st = a.setup(cell), ht = a.hold(cell);
        if (kmax >= 0)
            for (std::size_t s = 0; s < nsig; ++s) {
                if (d.max[s] < 0)
                    continue;
                const int setup = std::max(0, d.max[s] + st - kmin);
                su.add(setup, int(s));
                record(TimingTarget::SU, setup, n.signals[s].name, cell.name);
                hold = std::max(hold, kmax + ht - d.min[s]);
                if (all) {
                    paths.push_back({"tSU", setup, n.signals[s].name, cell.name, a.start_name(kfrom)});
                    paths.push_back(
                        {"tH", std::max(0, kmax + ht - d.min[s]), n.signals[s].name, cell.name, a.start_name(kfrom)});
                }
            }
        const auto e = a.enable(int(c));
        if (kmax >= 0)
            for (std::size_t s = 0; s < nsig; ++s) {
                if (e.max[s] < 0)
                    continue;
                ce.add(std::max(0, e.max[s] + t[T_CES] - kmin), int(s));
                ce_hold = std::max(ce_hold, kmax + t[T_CEH] - e.min[s]);
            }
        if (su.delay > worst_su.delay)
            worst_su_to = cell.name;
        worst_su.add(su.delay, su.from);
        total += std::max(su.delay, 0);
        const char* kind = cell.clock == ClockSource::Block    ? "block"
                           : cell.clock == ClockSource::Shared ? (der ? "derived" : "shared")
                           : cell.clock == ClockSource::Term   ? (der ? "derived" : "PT")
                                                               : "none";
        const char* type = cell.storage == Storage::Latch       ? (cell.input >= 0 ? "L-in" : "L")
                           : cell.storage == Storage::TRegister ? (cell.input >= 0 ? "T-in" : "T")
                                                                : (cell.input >= 0 ? "D-in" : "D");
        out << pad(cell_label(cell.cell), 6) << pad(cell.name, 16) << pad(type, 5) << pad(a.start_name(kfrom), 16)
            << pad(kind, 8) << rpad(ns(su.delay), 6) << rpad(ns(su.delay >= 0 || hold >= 0 ? std::max(hold, 0) : -1), 6)
            << " " << pad(a.start_name(su.from), 16) << rpad(ns(ce.delay), 7)
            << rpad(ns(ce.delay >= 0 ? std::max(ce_hold, 0) : -1), 7) << "\n";
    }

    // Clock frequency: the registers of each clock pin.
    out << "\nClock frequency\n";
    bool any       = false;
    int worst_freq = -1;
    std::string worst_clock;
    for (std::size_t p = 0; p < nsig; ++p) {
        int regs = 0, path = -1, from = -1, to = -1;
        bool block = false;
        for (std::size_t m = 0; m < ncells; ++m) {
            const auto& cell = n.cells[m];
            if (cell.storage == Storage::Combinatorial || cell.storage == Storage::Latch || clocks[m].max[p] < 0)
                continue;
            ++regs;
            block |= cell.clock == ClockSource::Block;
            const auto d = a.data(int(m));
            const auto e = a.enable(int(m));
            for (std::size_t r = 0; r < ncells; ++r) {
                const auto& source = n.cells[r];
                if (source.storage == Storage::Combinatorial || source.storage == Storage::Latch ||
                    clocks[r].max[p] < 0)
                    continue;
                const auto s = a.start_of_cell(int(r));
                for (int which = 0; which < 2; ++which) {
                    const int arrive = which ? e.max[s] : d.max[s];
                    if (arrive < 0)
                        continue;
                    const int x =
                        clocks[r].max[p] + t[T_COI] + arrive + (which ? t[T_CES] : a.setup(cell)) - clocks[m].min[p];
                    record(TimingTarget::FMAX, x, n.signals[p].name, n.signals[p].name);
                    if (x > path) {
                        path = x;
                        from = int(r);
                        to   = int(m);
                    }
                    if (all)
                        paths.push_back({which ? "tREG CE" : "tREG", x, source.name, cell.name, n.signals[p].name});
                }
            }
        }
        if (!regs)
            continue;
        any = true;
        out << n.signals[p].name << " (" << (block ? "block" : "PT") << ", " << regs << " registers): ";
        if (path >= 0) {
            char mhz[32];
            std::snprintf(mhz, sizeof mhz, "%.1f", 1e5 / path);
            out << "register to register " << ns(path) << " ns (" << n.cells[std::size_t(from)].name << " to "
                << n.cells[std::size_t(to)].name << "), fMAX " << mhz << " MHz\n";
            total += path;
            if (path > worst_freq) {
                worst_freq  = path;
                worst_clock = n.signals[p].name;
            }
        } else
            out << "no register to register path\n";
    }
    if (!any)
        out << "(no registers on clocks from pins)\n";

    // The inputs of the oscillator: from the pins and registers whose
    // logic drives DYNOSCDIS or TIMERRES to the output that input starts
    // or resets. These paths end inside the device: they are not recorded
    // against the targets and add to no worst path.
    const auto& osc = n.oscillator;
    if (osc.used && (osc.disable >= 0 || osc.reset >= 0)) {
        out << "\nOscillator inputs\n"
            << pad("Input", 11) << pad("MC", 6) << pad("Driver", 16) << pad("To", 10) << rpad("Delay", 6)
            << rpad("tPD", 7) << " " << pad("from", 16) << rpad("tCO", 6) << " clock\n";
        for (int k = 0; k < 2; ++k) {
            const int c = k ? osc.reset : osc.disable;
            if (c < 0 || std::size_t(c) >= ncells)
                continue;
            const auto& cell  = n.cells[std::size_t(c)];
            const int delay   = oscillator_control_delay(k, speed);
            const char* input = k ? "TIMERRES" : "DYNOSCDIS";
            const char* to    = k ? "TIMEROUT" : "OSCOUT";
            const char* kind  = k ? "tTMR" : "tOSC";
            const Arrival o   = a.out(c);  // a copy: out() may reuse its scratch arrival
            Worst pd, co;
            for (std::size_t s = 0; s < a.starts(); ++s) {
                if (o.max[s] < 0)
                    continue;
                if (!a.register_start(s)) {
                    pd.add(o.max[s] + delay, int(s));
                    if (all)
                        paths.push_back({kind, o.max[s] + delay, n.signals[s].name, to, cell.name});
                    continue;
                }
                const int r       = a.start_cell(s);
                const auto& clock = clocks[std::size_t(r)];
                for (std::size_t p = 0; p < nsig; ++p)
                    if (clock.max[p] >= 0) {
                        const int d = clock.max[p] + a.clock_to_out(n.cells[std::size_t(r)]) + o.max[s] + delay;
                        co.add(d, int(p));
                        if (all)
                            paths.push_back({kind, d, n.signals[p].name, to, n.cells[std::size_t(r)].name});
                    }
            }
            out << pad(input, 11) << pad(cell_label(cell.cell), 6) << pad(cell.name, 16) << pad(to, 10)
                << rpad(ns(delay), 6) << rpad(ns(pd.delay), 7) << " " << pad(a.start_name(pd.from), 16)
                << rpad(ns(co.delay), 6) << " " << a.start_name(co.from) << "\n";
        }
    }

    out << "\nWorst paths\n";
    out << "tPD   " << rpad(ns(worst_pd.delay), 6) << " ns";
    if (worst_pd.delay >= 0)
        out << "  " << a.start_name(worst_pd.from) << " to " << worst_pd_to;
    out << "\ntCO   " << rpad(ns(worst_co.delay), 6) << " ns";
    if (worst_co.delay >= 0)
        out << "  " << a.start_name(worst_co.from) << " to " << worst_co_to;
    out << "\ntSU   " << rpad(ns(worst_su.delay), 6) << " ns";
    if (worst_su.delay >= 0)
        out << "  " << a.start_name(worst_su.from) << " to " << worst_su_to;
    out << "\nfMAX  ";
    if (worst_freq >= 0) {
        char mhz[32];
        std::snprintf(mhz, sizeof mhz, "%.1f", 1e5 / worst_freq);
        out << rpad(mhz, 6) << " MHz  " << worst_clock << " (period " << ns(worst_freq) << " ns)";
    } else
        out << rpad("-", 6);
    out << "\n";
    if (!n.targets.empty()) {
        out << "\nTiming targets\n"
            << pad("Target", 18) << pad("Kind", 6) << pad("From", 16) << pad("To", 16) << rpad("Limit", 7)
            << rpad("Actual", 8) << rpad("Slack", 8) << "\n";
        for (std::size_t i = 0; i < n.targets.size(); ++i) {
            const auto& target               = n.targets[i];
            static const char* const kinds[] = {"tPD", "tCO", "tSU", "fMAX"};
            const bool fmax                  = target.kind == TimingTarget::FMAX;
            const int slack                  = actual[i] < 0 ? 0 : target.limit - actual[i];
            std::string note                 = actual[i] < 0 ? "no such path" : slack < 0 ? "missed" : "met";
            if (fmax && actual[i] >= 0) {
                char mhz[64];
                std::snprintf(mhz, sizeof mhz, " (%.1f MHz, target %.1f MHz)", 1e5 / actual[i], 1e5 / target.limit);
                note += mhz;
            }
            out << pad(target.name, 18) << pad(kinds[target.kind], 6)
                << pad(target.from.empty() ? "*" : target.from, 16) << pad(target.to.empty() ? "*" : target.to, 16)
                << rpad(ns(target.limit), 7) << rpad(ns(actual[i]), 8)
                << rpad(actual[i] < 0 ? "-" : (slack < 0 ? "-" + ns(-slack) : ns(slack)), 8) << "  " << note << "\n";
            if (actual[i] > target.limit) {
                const int miss = actual[i] - target.limit;
                summary.miss   = std::max(summary.miss, miss);
                summary.misses += miss;
                std::string text = target.name + ": " + kinds[target.kind];
                if (fmax) {
                    char mhz[96];
                    std::snprintf(mhz, sizeof mhz, " %.1f MHz (period %s ns), the target %.1f MHz (%s ns)",
                                  1e5 / actual[i], ns(actual[i]).c_str(), 1e5 / target.limit, ns(target.limit).c_str());
                    text += " of " + (target.from.empty() ? (target.to.empty() ? "*" : target.to) : target.from) + mhz;
                } else
                    text += " from " + (target.from.empty() ? "*" : target.from) + " to " +
                            (target.to.empty() ? "*" : target.to) + " " + ns(actual[i]) + " ns, the target " +
                            ns(target.limit) + " ns";
                summary.missed.push_back(std::move(text));
            }
        }
        out << "Limit, Actual, Slack: ns; of fMAX the clock period. * : any signal.\n";
    }
    out << "\ntPD: input to output through logic only.  tCO: clock input to output,\n"
           "also through the output enable.  tR: set or reset input to output.\n"
           "Path: the output comes from the macrocell of its I/O cell directly,\n"
           "through the output routing (ORP), or from the 5 product terms of its\n"
           "cluster on the fast path (5-PT).  tOE, tOD: output enable input to\n"
           "output enabled, disabled.  tSU, tH: data or clock enable inputs against\n"
           "the clock input of the register (CE: of the clock enable).  A negative\n"
           "setup or hold time is shown as 0.  A derived clock comes from register\n"
           "outputs; its times count from the clock pins of those registers.  - :\n"
           "no such path.\n";
    if (n.oscillator.used)
        out << "OSCOUT and TIMEROUT start at the oscillator, as inputs do at their\n"
               "pins: the output delay of the oscillator (tOSCOD) or the timer (tTMRCO)\n"
               "and the feedback into the switch matrix.\n";
    if (osc.used && (osc.disable >= 0 || osc.reset >= 0))
        out << "Oscillator inputs: from the inputs (tPD) and the clocks (tCO) of the\n"
               "logic that drives DYNOSCDIS or TIMERRES through it to the output that\n"
               "input starts or resets; Delay: the oscillator's part, tOSCEN and tOSCOD\n"
               "to OSCOUT, tTMRRSTO to TIMEROUT. These paths end inside the device: they\n"
               "count toward no worst path, fMAX or timing target.\n";
    if (std::any_of(n.cells.begin(), n.cells.end(), [](const TimedCell& c) { return c.input >= 0; }))
        out << "D-in, T-in, L-in: an input register or latch, which takes its data from\n"
               "the pad of its pin (tINREG"
            << (n.zero_hold ? " and tINDIO for zero hold time" : "")
            << "; setup tSIR and hold tHIR, but\n"
               "tST for a T register and tSL and tHL for a latch).\n";
    if (all) {
        out << "\nPaths\n";
        for (const auto& p : paths)
            out << pad(p.kind, 8) << rpad(ns(p.delay), 7) << "  " << p.from << " -> " << p.to
                << (p.via.empty() ? "" : " (" + p.via + ")") << "\n";
    }
    summary.worst      = std::max({worst_pd.delay, worst_co.delay, worst_su.delay, worst_freq});
    summary.free_worst = free_worst;
    summary.total = total;
    return out.str();
}
}  // namespace

std::string timing_report(const Netlist& netlist, const SpeedGrade& speed, bool all)
{
    TimingSummary summary;
    return analyse(netlist, speed, all, summary);
}

bool faster(const TimingSummary& a, const TimingSummary& b)
{
    if (a.miss != b.miss)
        return a.miss < b.miss;
    if (a.misses != b.misses)
        return a.misses < b.misses;
    if (a.worst != b.worst)
        return a.worst < b.worst;
    return a.total < b.total;
}

TimingSummary timing_summary(const Netlist& netlist, const SpeedGrade& speed)
{
    TimingSummary summary;
    analyse(netlist, speed, false, summary);
    return summary;
}

int worst_delay(const Netlist& netlist, const SpeedGrade& speed)
{
    return timing_summary(netlist, speed).worst;
}

Criticality criticality(const Netlist& n, const SpeedGrade& speed)
{
    constexpr int none = Criticality::no_path;
    const auto nets    = n.nets.size();
    const auto nsig    = n.signals.size();
    const auto ncells  = n.cells.size();
    Criticality result;
    result.slack.assign(nets, none);
    result.arrival.assign(nets, -1);
    // Paths that no target constrains are measured against the longest of
    // them, the others against their targets.
    const auto summary  = timing_summary(n, speed);
    const int reference = summary.free_worst >= 0 ? summary.free_worst : summary.worst;
    if (summary.worst < 0)
        return result;
    Analysis a(n, speed);
    const auto* t = speed.t;
    // Paths start at the input pins (class 0) or at register outputs
    // (class 1), which count from the clock pins of their registers.
    std::vector<int> offset(ncells, 0), clock_min(ncells, -1), clock_pin(ncells, -1);
    for (std::size_t c = 0; c < ncells; ++c) {
        const auto& cell = n.cells[c];
        if (cell.storage == Storage::Combinatorial)
            continue;
        const auto& k = a.pin_clock(int(c));
        int latest    = 0;
        for (std::size_t p = 0; p < nsig; ++p)
            if (k.max[p] >= 0) {
                if (clock_pin[c] < 0 || k.max[p] > latest)
                    clock_pin[c] = int(p);
                latest       = std::max(latest, k.max[p]);
                clock_min[c] = clock_min[c] < 0 ? k.min[p] : std::min(clock_min[c], k.min[p]);
            }
        offset[c] = latest + a.clock_to_out(cell);
    }
    std::vector<std::array<int, 2>> arrive(nets, {-1, -1});
    for (std::size_t i = 0; i < nets; ++i) {
        const auto& x = a.net(int(i));
        for (std::size_t s = 0; s < a.starts(); ++s) {
            if (x.max[s] < 0)
                continue;
            if (a.register_start(s))
                arrive[i][1] = std::max(arrive[i][1], x.max[s] + offset[std::size_t(a.start_cell(s))]);
            else
                arrive[i][0] = std::max(arrive[i][0], x.max[s]);
        }
    }
    // The readers of each net: the data of a macrocell after the delay of
    // its product term, or on the 5-PT fast path the pin.
    struct Use
    {
        int cell, delay;
        bool pin;
    };
    std::vector<std::vector<Use>> users(nets);
    for (std::size_t c = 0; c < ncells; ++c) {
        const auto& cell = n.cells[c];
        auto add         = [&](const Product& p, int steps) {
            for (const auto& l : p) {
                users[std::size_t(l.net)].push_back({int(c), t[T_MCELL] + steps * t[T_EXP], false});
                if (cell.fast_path)
                    users[std::size_t(l.net)].push_back({int(c), t[T_PDB], true});
            }
        };
        for (std::size_t i = 0; i < cell.sum.size(); ++i)
            add(cell.sum[i], i < cell.steps.size() ? cell.steps[i] : 0);
        if (cell.pt0)
            add(*cell.pt0, 0);
    }
    std::vector<std::vector<int>> feedback(ncells);
    for (std::size_t i = 0; i < nets; ++i) {
        const auto& net = n.nets[i];
        if (net.kind == NetKind::Feedback && n.signals[std::size_t(net.signal)].cell >= 0)
            feedback[std::size_t(n.signals[std::size_t(net.signal)].cell)].push_back(int(i));
    }
    // The time a signal must arrive by for its paths to take no longer
    // than the longest path, per class, backwards from the end points.
    using Required = std::array<int, 2>;
    const Required open{none, none};
    auto earlier = [](Required& r, const Required& other, int d) {
        for (int k = 0; k < 2; ++k)
            if (other[std::size_t(k)] < none)
                r[std::size_t(k)] = std::min(r[std::size_t(k)], other[std::size_t(k)] - d);
    };
    // The limits of the end points: at an output from the input pins tPD,
    // from the registers tCO; at a register tSU and the clock period. A
    // target that names the signal it starts from counts for all paths to
    // its end point here.
    auto limit = [&](TimingTarget::Kind kind, const std::string& to) {
        int r = none;
        for (const auto& target : n.targets)
            if (target.kind == kind && (target.to.empty() || target.to == to))
                r = std::min(r, target.limit);
        return r;
    };
    auto clock_limit = [&](const std::string& clock) {
        int r = none;
        for (const auto& target : n.targets)
            if (target.kind == TimingTarget::FMAX && (target.from.empty() || target.from == clock) &&
                (target.to.empty() || target.to == clock))
                r = std::min(r, target.limit);
        return r;
    };
    auto at_output = [&](const TimedCell& cell) {
        const int pd = limit(TimingTarget::PD, cell.name), co = limit(TimingTarget::CO, cell.name);
        return Required{pd < none ? pd : reference, co < none ? co : reference};
    };
    auto at_register = [&](int c) {
        const auto& cell = n.cells[std::size_t(c)];
        const int su     = limit(TimingTarget::SU, cell.name);
        const int period =
            clock_pin[std::size_t(c)] < 0 ? none : clock_limit(n.signals[std::size_t(clock_pin[std::size_t(c)])].name);
        return Required{su < none ? su : reference, period < none ? period : reference};
    };
    std::vector<Required> at_net(nets, open), at_out(ncells, open);
    std::vector<char> net_state(nets, 0), out_state(ncells, 0);
    std::function<const Required&(int)> net_required;
    std::function<Required(int)> out_required = [&](int c) -> Required {
        auto& state = out_state[std::size_t(c)];
        if (state == 1)
            return open;  // a loop of combinatorial logic
        if (state == 2)
            return at_out[std::size_t(c)];
        state            = 1;
        const auto& cell = n.cells[std::size_t(c)];
        Required r       = open;
        if (cell.pin >= 0 && !cell.fast_path)
            earlier(r, at_output(cell), a.output_buffer(cell));
        for (int f : feedback[std::size_t(c)])
            earlier(r, net_required(f), t[T_FBK] + a.route_[std::size_t(f)]);
        state                  = 2;
        at_out[std::size_t(c)] = r;
        return r;
    };
    auto data_required = [&](int c) {
        const auto& cell = n.cells[std::size_t(c)];
        Required r       = open;
        if (cell.storage == Storage::Combinatorial || cell.storage == Storage::Latch)
            earlier(r, out_required(c), t[cell.storage == Storage::Latch ? T_PDLI : T_PDI]);
        if (cell.storage != Storage::Combinatorial && clock_min[std::size_t(c)] >= 0)
            earlier(r, at_register(c), a.setup(cell) - clock_min[std::size_t(c)]);
        return r;
    };
    net_required = [&](int i) -> const Required& {
        auto& state = net_state[std::size_t(i)];
        if (state == 1)
            return open;
        if (state == 2)
            return at_net[std::size_t(i)];
        state      = 1;
        Required r = open;
        for (const auto& use : users[std::size_t(i)]) {
            const auto& cell = n.cells[std::size_t(use.cell)];
            if (use.pin)
                earlier(r, at_output(cell), a.output_buffer(cell) + use.delay);
            else
                earlier(r, data_required(use.cell), use.delay);
        }
        state                  = 2;
        at_net[std::size_t(i)] = r;
        return at_net[std::size_t(i)];
    };
    for (std::size_t i = 0; i < nets; ++i) {
        const auto& r = net_required(int(i));
        for (std::size_t k = 0; k < 2; ++k)
            if (arrive[i][k] >= 0 && r[k] < none)
                result.slack[i] = std::min(result.slack[i], r[k] - arrive[i][k]);
        result.arrival[i] = std::max(arrive[i][0], arrive[i][1]);
    }
    return result;
}
}  // namespace lc4k
}  // namespace machxl
