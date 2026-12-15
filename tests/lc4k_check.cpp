// lc4k_check DESIGN JEDEC [-dev PART] [-lci FILE] [-n SAMPLES] [-defaults]
//
// Checks an ispMACH 4000 fuse map against the design it was fitted from:
// it decodes every macrocell the map names in its NOTE PINS and NOTE
// NODES lines from the fuses (GLB inputs, product terms, steering,
// SuperWIDE, XOR, controls, output routing, the 5-PT fast path and
// enables) and compares its
// functions with those of the design for random values of the signals
// and, where a function reads few signals, for all of them. Macrocells
// the fit added (nodes the design does not name) are evaluated as the
// combinatorial logic they hold. The I/O cells of pins without an output
// must not drive them; those of outputs and inputs must have the slew
// rate, drive and input threshold the design or its -lci constraints ask
// for. On the ZE parts a pin the logic reads must not be held by its power
// guard. With -defaults the map must also set what the design leaves open
// as the device does by default: product terms that nothing reads erased,
// the power guard of the ZE parts off just for the pins the design reads,
// and constant true register data from an erased term 0 through the XOR
// gate. Exit status: 0 the functions agree, 1 they differ, 2 an error.
#include "lc4k_design.hpp"
#include "logic.hpp"
#include "pla_input.hpp"
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <regex>
#include <set>
#include <sstream>

using machxl::LogicError;
using namespace machxl::lc4k;
using machxl::read_machfitr_pla;

namespace {
std::string read_file(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw LogicError("cannot read " + path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Map
{
    std::vector<std::uint8_t> fuses;
    std::string part;
    std::map<std::string, std::string> pins;  // signal -> pin
    std::map<std::string, int> nodes;         // signal -> cell
};

Map read_jedec(const std::string& text)
{
    Map map;
    const auto stx = text.find('\x02'), etx = text.find('\x03');
    const auto body =
        text.substr(stx == std::string::npos ? 0 : stx + 1, etx == std::string::npos ? std::string::npos : etx);
    std::size_t qf = 0;
    std::istringstream fields(body);
    bool first = true;
    for (std::string field; std::getline(fields, field, '*');) {
        // The first field is the design specification.
        if (first) {
            first = false;
            continue;
        }
        const auto start = field.find_first_not_of(" \r\n\t");
        if (start == std::string::npos)
            continue;
        field = field.substr(start);
        std::smatch m;
        if (field.compare(0, 2, "QF") == 0) {
            qf = std::stoul(field.substr(2));
            map.fuses.assign(qf, 0);
        } else if (field[0] == 'L' && field.size() > 1 && std::isdigit(static_cast<unsigned char>(field[1]))) {
            std::size_t i = 1;
            while (i < field.size() && std::isdigit(static_cast<unsigned char>(field[i])))
                ++i;
            std::size_t at = std::stoul(field.substr(1, i - 1));
            for (; i < field.size(); ++i)
                if (field[i] == '0' || field[i] == '1') {
                    if (at < map.fuses.size())
                        map.fuses[at] = std::uint8_t(field[i] - '0');
                    ++at;
                }
        } else if (std::regex_search(field, m, std::regex(R"(^NOTE DEVICE NAME\s*:\s*(\S+))"))) {
            map.part = m[1];
        } else if (std::regex_search(field, m, std::regex(R"(^NOTE PINS\s+(\S+)\s*:\s*(\S+)\s*:)"))) {
            map.pins[m[1]] = m[2];
        } else if (std::regex_search(field, m, std::regex(R"(^NOTE NODES\s+(\S+)\s*:\s*([A-P])(X?)_M(\d+))"))) {
            map.nodes[m[1]] = 16 * ((m[2].str()[0] - 'A') + (m[3].length() ? 16 : 0)) + std::stoi(m[4]);
        }
    }
    return map;
}

struct Checker
{
    const Design& design;
    const Part& part;
    const Lc4kDie& die;
    const std::uint8_t* fuses;
    std::vector<int> cell_signal;     // per macrocell: the design signal, -1, or -2 - added node index
    std::vector<int> io_signal;       // per I/O cell: the signal of its pin
    std::map<int, int> input_signal;  // CLK n / IN n (4 + n) -> signal
    std::vector<int> signal_cell, signal_io;
    std::vector<int> fast;     // per signal: 0 or 1 when its pin takes the 5-PT fast path (1 inverted), else -1
    std::vector<bool> values;  // per net
    int errors = 0;

    int mc(int field, int cell) const { return lc4k_mc_value(fuses, &die, field, cell); }
    int io(int field, int cell) const { return lc4k_io_value(fuses, &die, field, cell); }

    bool feedback(int s) const
    {
        for (std::size_t n = 0; n < design.nets.size(); ++n)
            if (design.nets[n].signal == s && design.nets[n].kind == NetKind::Feedback)
                return values[n];
        return false;
    }
    bool pad_of(int s) const
    {
        for (std::size_t n = 0; n < design.nets.size(); ++n)
            if (design.nets[n].signal == s && design.nets[n].kind == NetKind::Pad)
                return values[n];
        return feedback(s);
    }

    // On the ZE parts a pin whose power guard is on reads through a hold
    // that the block input enable of its GLB, the shared output enable
    // term, opens: a pin the logic reads while that term is false gives
    // an old value, not the one the design asks for.
    void guard(int src)
    {
        if (!die.ze)
            return;
        const int n = src & ~LC4K_SRC_KIND;
        int on = 0, glb = 0;
        if ((src & LC4K_SRC_KIND) == LC4K_SRC_IO) {
            on  = io(LC4K_IF_POWER_GUARD, n) == 0;
            glb = n / 16;
        } else {
            const int input = (src & LC4K_SRC_KIND) == LC4K_SRC_CLK ? n : 4 + n;
            on              = lc4k_input_value(fuses, &die, LC4K_INF_POWER_GUARD, input) == 0;
            glb             = die.inputs[input].glb;
        }
        if (on && !product(glb, LC4K_PT_OE)) {
            char text[16];
            lc4k_source_name(src, text, sizeof text);
            throw LogicError(std::string("the power guard holds the pin of ") + text);
        }
    }

    int depth = 0;
    // The output of a macrocell.
    bool cell_out(int cell)
    {
        // The oscillator and timer outputs replace a feedback each.
        for (int k = 0; k < 2; ++k) {
            const int at = k ? die.timer_cell : die.osc_cell;
            if (cell != at || lc4k_global_value(fuses, &die, k ? LC4K_XF_OSC_TIMER_OUT : LC4K_XF_OSC_OUT) != 0)
                continue;
            const int out = k ? design.oscillator.timerout : design.oscillator.oscout;
            if (out < 0)
                throw LogicError(std::string("a GLB input reads ") + (k ? "TIMEROUT" : "OSCOUT") +
                                 ", which the design does not use");
            return feedback(out);
        }
        const int s = cell_signal[std::size_t(cell)];
        if (s >= 0)
            return feedback(s);
        if (s == -1)
            throw LogicError("a GLB input reads the unused macrocell " + name(cell));
        if (++depth > 64)
            throw LogicError("a loop of added nodes");
        const bool v = xor_out(cell);
        --depth;
        return v;
    }

    bool source(int src)
    {
        const int n = src & ~LC4K_SRC_KIND;
        switch (src & LC4K_SRC_KIND) {
        case LC4K_SRC_MC:
            return cell_out(n);
        case LC4K_SRC_IO: {
            const int s = io_signal[std::size_t(n)];
            if (s < 0)
                throw LogicError("a GLB input reads the unused pin of " + name(n));
            guard(src);
            return pad_of(s);
        }
        case LC4K_SRC_CLK:
        case LC4K_SRC_IN: {
            const int key    = (src & LC4K_SRC_KIND) == LC4K_SRC_CLK ? n : 4 + n;
            const auto found = input_signal.find(key);
            if (found == input_signal.end())
                throw LogicError("a GLB input reads an unused input pin");
            guard(src);
            return pad_of(found->second);
        }
        default:
            throw LogicError("a GLB input selects no source");
        }
    }

    bool product(int glb, int pt)
    {
        bool result = true;
        for (int gi = 0; gi < LC4K_GIS; ++gi) {
            const bool t = !fuses[lc4k_pt_fuse(&die, glb, pt, gi, 0)];
            const bool c = !fuses[lc4k_pt_fuse(&die, glb, pt, gi, 1)];
            if (t && c)
                return false;
            if (!t && !c)
                continue;
            const int src = lc4k_gi_source(fuses, &die, glb, gi);
            if (src < 0 || src == LC4K_SRC_NONE)
                throw LogicError("a product term reads a GLB input without a source");
            const bool v = source(src);
            result       = result && (t ? v : !v);
        }
        return result;
    }

    bool cluster(int cell)
    {
        const int glb = cell / 16, n = cell % 16;
        const int clock = mc(LC4K_MF_CLOCK, cell), ce = mc(LC4K_MF_CE, cell);
        const bool control[5] = {mc(LC4K_MF_PT0_XOR, cell) == 0, clock == 4 || clock == 5,
                                 ce <= 1 || mc(LC4K_MF_ASYNC, cell) == 0, mc(LC4K_MF_INIT_SOURCE, cell) == 0,
                                 mc(LC4K_MF_PT4_OE, cell) == 0};
        bool sum              = false;
        for (int k = 0; k < 5; ++k)
            if (!control[k])
                sum = product(glb, 5 * n + k) || sum;
        return sum;
    }

    bool direct(int glb, int n)
    {
        static const int offset[4] = {-2, 0, 1, -1};
        bool sum                   = false;
        for (int k = 0; k < 16; ++k)
            if (k + offset[mc(LC4K_MF_CLUSTER, 16 * glb + k)] == n)
                sum = cluster(16 * glb + k) || sum;
        return sum;
    }

    bool allocator(int cell)
    {
        const int glb = cell / 16, n = cell % 16;
        auto wide = [&](int k) { return mc(LC4K_MF_WIDE, 16 * glb + k) == 0; };
        if (wide(n))
            return false;
        bool total = direct(glb, n);
        int k      = n;
        for (int step = 0; step < 3; ++step) {
            k = (k + 12) % 16;
            if (!wide(k))
                break;
            total = direct(glb, k) || total;
        }
        return total;
    }

    bool xor_out(int cell)
    {
        bool x = allocator(cell);
        if (mc(LC4K_MF_PT0_XOR, cell) == 0)
            x = x != product(cell / 16, 5 * (cell % 16));
        if (mc(LC4K_MF_INVERT, cell))
            x = !x;
        return x;
    }

    bool shared(int glb, int pt, int field)
    {
        const bool v = product(glb, pt);
        return lc4k_glb_value(fuses, &die, field, glb) ? v : !v;
    }

    bool clock(int cell)
    {
        const int glb = cell / 16;
        const int src = mc(LC4K_MF_CLOCK, cell);
        if (src < 4) {
            const int pair = src / 2, v = lc4k_glb_value(fuses, &die, pair ? LC4K_GF_BCLK23 : LC4K_GF_BCLK01, glb);
            const int a = 2 * pair, b = 2 * pair + 1;
            auto clk = [&](int i) {
                const auto found = input_signal.find(i);
                if (found == input_signal.end())
                    throw LogicError(name(cell) + " is clocked by an unused clock pin");
                guard(LC4K_SRC_CLK | i);
                return pad_of(found->second);
            };
            if (src % 2 == 0)
                return v & 1 ? clk(a) : !clk(b);
            return v & 2 ? clk(b) : !clk(a);
        }
        if (src == 4)
            return product(glb, 5 * (cell % 16) + 1);
        if (src == 5)
            return !product(glb, 5 * (cell % 16) + 1);
        if (src == 6)
            return shared(glb, LC4K_PT_CLOCK, LC4K_GF_CLK_POL);
        return false;
    }

    bool enable(int cell)
    {
        const int glb = cell / 16;
        switch (mc(LC4K_MF_CE, cell)) {
        case 0:
            return product(glb, 5 * (cell % 16) + 2);
        case 1:
            return !product(glb, 5 * (cell % 16) + 2);
        case 2:
            return shared(glb, LC4K_PT_CLOCK, LC4K_GF_CLK_POL);
        default:
            return true;
        }
    }

    // Reset and preset of the register.
    std::pair<bool, bool> init(int cell)
    {
        const int glb  = cell / 16;
        const bool set = mc(LC4K_MF_INIT_STATE, cell) == 0;
        const bool i   = mc(LC4K_MF_INIT_SOURCE, cell) == 0 ? product(glb, 5 * (cell % 16) + 3)
                                                            : shared(glb, LC4K_PT_INIT, LC4K_GF_INIT_POL);
        const bool o   = mc(LC4K_MF_ASYNC, cell) == 0 ? product(glb, 5 * (cell % 16) + 2) : false;
        return set ? std::make_pair(o, i) : std::make_pair(i, o);
    }

    bool output_enable(int io_cell, int routed)
    {
        const int oe = io(LC4K_IF_OE, io_cell);
        if (oe == 6)
            return true;
        if (oe == 7)
            return false;
        if (oe == 4 || oe == 5) {
            if (mc(LC4K_MF_PT4_OE, routed) != 0)
                throw LogicError("the output enable of " + name(io_cell) + " is a term 4 in the sum");
            const bool v = product(routed / 16, 5 * (routed % 16) + 4);
            return oe == 4 ? v : !v;
        }
        return global_enable(oe);
    }

    // Global output enable n: the pad of a GOE pin or the shared output
    // enable term of the one GLB that drives OE bus line n, with the
    // polarity of the enable.
    bool global_enable(int n)
    {
        bool v;
        auto bus = [&](int line) {
            int driver = -1;
            for (int g = 0; g < die.n_glbs; ++g)
                if (lc4k_glb_value(fuses, &die, LC4K_GF_OE_BUS0 + line, g) == 0) {
                    if (driver >= 0)
                        throw LogicError("two GLBs drive OE bus line " + std::to_string(line));
                    driver = g;
                }
            if (driver < 0)
                throw LogicError("no GLB drives OE bus line " + std::to_string(line));
            return product(driver, LC4K_PT_OE);
        };
        auto pad = [&](int cell) {
            const int s = io_signal[std::size_t(cell)];
            if (s < 0)
                throw LogicError("a global enable reads the unused pin of " + name(cell));
            guard(LC4K_SRC_IO | cell);
            return pad_of(s);
        };
        if (die.n_glbs == 2)
            v = n < 2 ? bus(n) : pad(die.goe_cell[n - 2]);
        else if (n < 2)
            v = lc4k_global_value(fuses, &die, LC4K_XF_GOE_SRC0 + n) ? bus(n) : pad(die.goe_cell[n]);
        else
            v = bus(n);
        return lc4k_global_value(fuses, &die, LC4K_XF_GOE_POL0 + n) ? v : !v;
    }

    std::string name(int cell) const
    {
        char text[16];
        lc4k_cell_name(cell, text, sizeof text);
        return text;
    }

    bool cover(const Cover& c) const
    {
        bool sum = false;
        for (const auto& p : c.products) {
            bool all = true;
            for (const auto& l : p)
                all = all && (values[std::size_t(l.net)] != l.negated);
            sum = sum || all;
        }
        return sum != c.inverted;
    }

    void fail(const std::string& what)
    {
        if (++errors <= 20)
            std::cerr << "lc4k_check: " << what << '\n';
    }

    // Signals with logic that a pin needs, directly or through others; a
    // fit may leave out the rest.
    std::vector<bool> live_signals() const
    {
        std::vector<bool> live(design.signals.size());
        std::vector<int> work;
        for (std::size_t s = 0; s < design.signals.size(); ++s)
            if (design.signals[s].pin && design.signals[s].has_logic()) {
                live[s] = true;
                work.push_back(int(s));
            }
        while (!work.empty()) {
            const auto& sig = design.signals[std::size_t(work.back())];
            work.pop_back();
            for (const auto* c :
                 {&sig.data, &sig.exclusive, &sig.clock, &sig.enable, &sig.reset, &sig.preset, &sig.output_enable})
                for (const auto& p : c->products)
                    for (const auto& l : p) {
                        const int other = design.nets[std::size_t(l.net)].signal;
                        if (!live[std::size_t(other)]) {
                            live[std::size_t(other)] = true;
                            work.push_back(other);
                        }
                    }
        }
        return live;
    }

    // The oscillator and timer as the design uses them: the outputs it
    // reads, the divider, and the inputs from the macrocells of the
    // oscillator and the timer.
    void check_oscillator()
    {
        if (die.osc_cell < 0)
            return;
        const auto& o = design.oscillator;
        auto global   = [&](int field) { return lc4k_global_value(fuses, &die, field); };
        const bool on = o.used();
        if (global(LC4K_XF_OSC_OUT) != (on && o.oscout >= 0 ? 0 : 1) ||
            global(LC4K_XF_OSC_TIMER_OUT) != (on && o.timerout >= 0 ? 0 : 1))
            fail("the oscillator outputs differ");
        static const long dividers[4] = {128, 1048576, 1024, 0};
        if (on && o.timerout >= 0 && dividers[global(LC4K_XF_OSC_DIV) & 3] != o.divider)
            fail("the timer divider differs");
        for (int k = 0; k < 2; ++k) {
            const int in = on ? (k ? o.reset : o.disable) : -1;
            if (global(k ? LC4K_XF_OSC_RESET : LC4K_XF_OSC_ENABLE) != (in >= 0 ? 0 : 1))
                fail(std::string(k ? "TIMERRES" : "DYNOSCDIS") + " differs");
            else if (in >= 0 && signal_cell[std::size_t(in)] != (k ? die.timer_cell : die.osc_cell))
                fail(design.signals[std::size_t(in)].name + " is not in the macrocell of the " +
                     (k ? "timer" : "oscillator"));
        }
    }

    // How the map sets what the design leaves open, as a blank device or
    // the device defaults have it. A product term that nothing reads is
    // erased (all fuses 1): one of a cluster that is no control of its
    // macrocell and whose sum goes (through the SuperWIDE allocators) to a
    // macrocell without a signal, the shared clock term where no clock or
    // clock enable of a macrocell in use takes it, the shared
    // initialization term where no register in use takes it, and the
    // shared output enable term where no OE bus line takes it; on the ZE
    // parts that term is the block input enable and stays cleared. On the
    // ZE parts the power guard is off for the pins the design reads and
    // on for the others. A register whose data is constant true takes it
    // from its term 0, erased, through the XOR gate, unless another
    // macrocell has that term.
    void check_defaults()
    {
        auto used   = [&](int cell) { return cell_signal[std::size_t(cell)] != -1; };
        auto erased = [&](int glb, int pt) {
            for (int gi = 0; gi < LC4K_GIS; ++gi)
                for (int complement = 0; complement < 2; ++complement)
                    if (!fuses[lc4k_pt_fuse(&die, glb, pt, gi, complement)])
                        return false;
            return true;
        };
        auto cleared = [&](int glb, int pt) {
            for (int gi = 0; gi < LC4K_GIS; ++gi)
                for (int complement = 0; complement < 2; ++complement)
                    if (fuses[lc4k_pt_fuse(&die, glb, pt, gi, complement)])
                        return false;
            return true;
        };
        static const int offset[4] = {-2, 0, 1, -1};
        for (int glb = 0; glb < die.n_glbs; ++glb) {
            for (int n = 0; n < 16; ++n) {
                const int cell  = 16 * glb + n;
                const int clock = mc(LC4K_MF_CLOCK, cell), ce = mc(LC4K_MF_CE, cell);
                const bool control[5] = {mc(LC4K_MF_PT0_XOR, cell) == 0, clock == 4 || clock == 5,
                                         ce <= 1 || mc(LC4K_MF_ASYNC, cell) == 0, mc(LC4K_MF_INIT_SOURCE, cell) == 0,
                                         mc(LC4K_MF_PT4_OE, cell) == 0};
                int to                = n + offset[mc(LC4K_MF_CLUSTER, cell)];
                bool read             = to < 0 || to >= 16;
                for (int step = 0; !read && mc(LC4K_MF_WIDE, 16 * glb + to) == 0; ++step) {
                    to   = (to + 4) % 16;
                    read = step == 3;
                }
                read = read || used(16 * glb + to);
                for (int k = 0; k < 5; ++k)
                    if (!control[k] && !read && !erased(glb, 5 * n + k))
                        fail("term " + std::to_string(k) + " of " + name(cell) + " is read by nothing but not erased");
            }
            bool clock = false, init = false, bus = false;
            for (int n = 0; n < 16; ++n) {
                const int cell = 16 * glb + n;
                if (!used(cell))
                    continue;
                clock = clock || mc(LC4K_MF_CLOCK, cell) == 6 || mc(LC4K_MF_CE, cell) == 2;
                init  = init || (mc(LC4K_MF_FUNC, cell) != 0 && mc(LC4K_MF_INIT_SOURCE, cell) == 1);
            }
            for (int line = 0; line < die.n_oe_bus; ++line)
                bus = bus || lc4k_glb_value(fuses, &die, LC4K_GF_OE_BUS0 + line, glb) == 0;
            const std::string block(1, char('A' + glb % 16));
            if (!clock && !erased(glb, LC4K_PT_CLOCK))
                fail("the shared clock term of GLB " + block + " is read by nothing but not erased");
            if (!init && !erased(glb, LC4K_PT_INIT))
                fail("the shared initialization term of GLB " + block + " is read by nothing but not erased");
            if (!bus && !die.ze && !erased(glb, LC4K_PT_OE))
                fail("the shared output enable term of GLB " + block + " is read by nothing but not erased");
            if (!bus && die.ze && !cleared(glb, LC4K_PT_OE))
                fail("the block input enable of GLB " + block + " is not cleared");
        }
        if (die.ze) {
            // The pads the logic reads: those of the design's inputs and of
            // outputs it reads back, and those GLB inputs and input
            // registers take.
            std::set<int> read;
            for (int glb = 0; glb < die.n_glbs; ++glb)
                for (int gi = 0; gi < LC4K_GIS; ++gi) {
                    const int src = lc4k_gi_source(fuses, &die, glb, gi);
                    if (src >= 0)
                        read.insert(src);
                }
            for (int cell = 0; cell < die.n_glbs * 16; ++cell) {
                if (used(cell) && lc4k_has_io(&die, cell) && mc(LC4K_MF_INPUT_REG, cell) == 0)
                    read.insert(LC4K_SRC_IO | cell);
                const int s = io_signal[std::size_t(cell)];
                if (s >= 0 && !design.signals[std::size_t(s)].has_logic())
                    read.insert(LC4K_SRC_IO | cell);
            }
            for (const auto& [input, s] : input_signal)
                read.insert(input < 4 ? (LC4K_SRC_CLK | input) : (LC4K_SRC_IN | (input - 4)));
            for (int cell = 0; cell < die.n_glbs * 16; ++cell)
                if (lc4k_has_io(&die, cell) &&
                    (io(LC4K_IF_POWER_GUARD, cell) == 1) != (read.count(LC4K_SRC_IO | cell) > 0))
                    fail("the power guard of " + name(cell) + " is " +
                         (read.count(LC4K_SRC_IO | cell) ? "on, but the pin is read" : "off, but the pin is not read"));
            for (int input = 0; input < die.n_inputs; ++input) {
                const auto& in = die.inputs[input];
                const int src  = (in.kind == LC4K_PAD_CLK ? LC4K_SRC_CLK : LC4K_SRC_IN) | in.index;
                if ((lc4k_input_value(fuses, &die, LC4K_INF_POWER_GUARD, input) == 1) != (read.count(src) > 0)) {
                    char text[16];
                    lc4k_source_name(src, text, sizeof text);
                    fail(std::string("the power guard of ") + text + " is " +
                         (read.count(src) ? "on, but the pin is read" : "off, but the pin is not read"));
                }
            }
        }
        for (std::size_t s = 0; s < design.signals.size(); ++s) {
            const auto& sig  = design.signals[s];
            const auto& data = sig.data;
            const bool empty =
                std::any_of(data.products.begin(), data.products.end(), [](const Product& p) { return p.empty(); });
            const bool truth = empty ? !data.inverted : data.products.empty() && data.inverted;
            const int cell   = signal_cell[s];
            if (cell < 0 || sig.storage == Storage::Combinatorial || !sig.has_logic() || sig.exclusive.present ||
                !truth || mc(LC4K_MF_INPUT_REG, cell) == 0)
                continue;
            const bool taken = !erased(cell / 16, 5 * (cell % 16)) && !cleared(cell / 16, 5 * (cell % 16));
            if (!taken && (mc(LC4K_MF_PT0_XOR, cell) != 0 || mc(LC4K_MF_INVERT, cell) != 0 ||
                           !erased(cell / 16, 5 * (cell % 16))))
                fail(sig.name + ": the constant data is not term 0 erased through the XOR gate");
        }
    }

    void check(int samples)
    {
        check_oscillator();
        std::mt19937 random(1);
        const auto live = live_signals();
        for (std::size_t s = 0; s < design.signals.size(); ++s) {
            const auto& sig = design.signals[s];
            if (!sig.has_logic())
                continue;
            const int cell = signal_cell[s];
            if (cell < 0) {
                if (live[s])
                    fail(sig.name + " has no macrocell");
                continue;
            }
            const int func     = mc(LC4K_MF_FUNC, cell);
            const int expected = sig.storage == Storage::Combinatorial ? 0
                                 : sig.storage == Storage::Latch       ? 1
                                 : sig.storage == Storage::TRegister   ? 2
                                                                       : 3;
            if (func != expected) {
                fail(sig.name + ": macrocell " + name(cell) + " has the wrong function");
                continue;
            }
            if (sig.power_up >= 0 && (mc(LC4K_MF_INIT_STATE, cell) == 0) != (sig.power_up == 1)) {
                fail(sig.name + ": macrocell " + name(cell) + " powers up " + (sig.power_up ? "low" : "high"));
                continue;
            }
            // The nets the design's functions of the signal read: all their
            // values, the others at random.
            std::set<int> support;
            for (const auto* c :
                 {&sig.data, &sig.exclusive, &sig.clock, &sig.enable, &sig.reset, &sig.preset, &sig.output_enable})
                for (const auto& p : c->products)
                    for (const auto& l : p)
                        support.insert(l.net);
            const std::vector<int> vars(support.begin(), support.end());
            const bool all   = vars.size() <= 12;
            const long count = all ? std::max<long>(1L << vars.size(), 64) : samples;
            for (long k = 0; k < count; ++k) {
                for (std::size_t n = 0; n < values.size(); ++n)
                    values[n] = random() & 1;
                if (all)
                    for (std::size_t v = 0; v < vars.size(); ++v)
                        values[std::size_t(vars[v])] = (k >> v) & 1;
                std::string what;
                try {
                    bool data = cover(sig.data);
                    if (sig.exclusive.present)
                        data = data != cover(sig.exclusive);
                    // An input register reads the pad of its I/O cell.
                    const bool got = sig.storage != Storage::Combinatorial && lc4k_has_io(&die, cell) &&
                                             mc(LC4K_MF_INPUT_REG, cell) == 0
                                         ? source(LC4K_SRC_IO | cell)
                                         : xor_out(cell);
                    if (got != data)
                        what = "data";
                    else if (fast[s] >= 0 &&
                             (sig.storage != Storage::Combinatorial || (cluster(cell) != (fast[s] == 1)) != data))
                        what = "5-PT fast path";
                    else if (sig.storage != Storage::Combinatorial) {
                        if (clock(cell) != cover(sig.clock))
                            what = "clock";
                        else if (sig.storage != Storage::Latch &&
                                 enable(cell) != (sig.enable.present ? cover(sig.enable) : true))
                            what = "clock enable";
                        else {
                            const auto [reset, preset] = init(cell);
                            if (reset != (sig.reset.present && cover(sig.reset)))
                                what = "reset";
                            else if (preset != (sig.preset.present && cover(sig.preset)))
                                what = "preset";
                        }
                    }
                    if (what.empty() && sig.pin) {
                        const int c = signal_io[s];
                        if (output_enable(c, cell) != (sig.output_enable.present ? cover(sig.output_enable) : true))
                            what = "output enable";
                    }
                } catch (const LogicError& error) {
                    what = error.what();
                }
                if (!what.empty()) {
                    fail(sig.name + " (" + name(cell) + "): " + what + " differs");
                    break;
                }
            }
        }
    }
};
}  // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> args(argv + 1, argv + argc);
    std::string part_name, constraints;
    int samples   = 4096;
    bool defaults = false;
    std::vector<std::string> files;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "-dev" && i + 1 < args.size())
            part_name = args[++i];
        else if (args[i] == "-lci" && i + 1 < args.size())
            constraints = args[++i];
        else if (args[i] == "-n" && i + 1 < args.size())
            samples = std::stoi(args[++i]);
        else if (args[i] == "-defaults")
            defaults = true;
        else
            files.push_back(args[i]);
    }
    if (files.size() != 2) {
        std::cerr << "usage: lc4k_check DESIGN.tt4|DESIGN.pla FILE.jed [-dev PART] [-lci FILE] [-n SAMPLES] "
                     "[-defaults]\n";
        return 2;
    }
    try {
        const auto map  = read_jedec(read_file(files[1]));
        const auto part = select_part(part_name.empty() ? map.part : part_name);
        if (!part)
            throw LogicError("no ispMACH 4000 part");
        const auto text = read_file(files[0]);
        Design design;
        auto extension = files[0].substr(files[0].find_last_of('.') + 1);
        for (auto& c : extension)
            c = char(std::tolower(static_cast<unsigned char>(c)));
        design = extension == "tt4" ? read_tt4(text, "design") : design_from_pla(read_machfitr_pla(text), *part);
        if (!constraints.empty())
            apply_lci(design, read_file(constraints));
        const auto& die = part->die();
        if (map.fuses.size() != std::size_t(lc4k_n_fuses(&die)))
            throw LogicError("the fuse map has the wrong size");
        Checker checker{design, *part, die, map.fuses.data(), {}, {}, {}, {}, {}, {}, {}};
        const int cells = die.n_glbs * 16;
        checker.cell_signal.assign(std::size_t(cells), -1);
        checker.io_signal.assign(std::size_t(cells), -1);
        checker.signal_cell.assign(design.signals.size(), -1);
        checker.signal_io.assign(design.signals.size(), -1);
        checker.fast.assign(design.signals.size(), -1);
        checker.values.assign(design.nets.size(), false);
        for (const auto& [name, location] : map.pins) {
            const int s     = design.find(name);
            const int index = find_pin(*part, location);
            if (s < 0 || index < 0)
                throw LogicError("NOTE PINS names " + name + " at " + location);
            const auto& pin = part->package->pins[index];
            if (pin.kind == LC4K_PAD_CLK)
                checker.input_signal[pin.index] = s;
            else if (pin.kind == LC4K_PAD_IN)
                checker.input_signal[4 + pin.index] = s;
            else {
                checker.io_signal[pin.index]      = s;
                checker.signal_io[std::size_t(s)] = pin.index;
                if (design.signals[std::size_t(s)].has_logic()) {
                    const int k    = pin.index;
                    const int mode = die.ze ? 2 : lc4k_io_value(map.fuses.data(), &die, LC4K_IF_ORP_MODE, k);
                    // The fast path: the cluster of the I/O cell's own
                    // macrocell, which holds the logic of the pin.
                    if (mode < 2)
                        checker.fast[std::size_t(s)] = mode;
                    const int routed =
                        mode != 2
                            ? k
                            : k / 16 * 16 +
                                  (die.orp_base[k % 16] + lc4k_io_value(map.fuses.data(), &die, LC4K_IF_ORP, k)) % 16;
                    checker.signal_cell[std::size_t(s)]      = routed;
                    checker.cell_signal[std::size_t(routed)] = s;
                }
            }
        }
        int added = 0;
        for (const auto& [name, cell] : map.nodes) {
            const int s = design.find(name);
            if (cell >= cells)
                throw LogicError("NOTE NODES names a macrocell the part lacks");
            if (s < 0) {
                checker.cell_signal[std::size_t(cell)] = -2 - added++;
                continue;
            }
            checker.signal_cell[std::size_t(s)]    = cell;
            checker.cell_signal[std::size_t(cell)] = s;
        }
        checker.check(samples);
        if (defaults)
            checker.check_defaults();
        // Pins without an output stay undriven.
        for (int k = 0; k < cells; ++k) {
            const int s = checker.io_signal[std::size_t(k)];
            if (!lc4k_has_io(&die, k) || (s >= 0 && design.signals[std::size_t(s)].has_logic()))
                continue;
            if (lc4k_io_value(map.fuses.data(), &die, LC4K_IF_OE, k) != 7)
                checker.fail("the I/O cell of " + checker.name(k) + " drives a pin without an output");
        }
        // The electrical settings the design asks for.
        for (const auto& [name, location] : map.pins) {
            const auto& sig = design.signals[std::size_t(design.find(name))];
            const auto& pin = part->package->pins[find_pin(*part, location)];
            const auto* f   = map.fuses.data();
            if (pin.kind == LC4K_PAD_IO) {
                const int k = pin.index;
                if (sig.has_logic()) {
                    if (lc4k_io_value(f, &die, LC4K_IF_SLEW, k) != ((sig.slew >= 0 ? sig.slew : design.default_slew) == 1 ? 1 : 0))
                        checker.fail(name + ": wrong slew rate");
                    if (lc4k_io_value(f, &die, LC4K_IF_DRIVE, k) != (sig.open_drain == 1 ? 0 : 1))
                        checker.fail(name + ": wrong drive");
                }
                if (sig.threshold >= 0 && lc4k_io_value(f, &die, LC4K_IF_THRESHOLD, k) != sig.threshold)
                    checker.fail(name + ": wrong input threshold");
            } else if (sig.threshold >= 0) {
                const int input = pin.kind == LC4K_PAD_CLK ? int(pin.index) : 4 + int(pin.index);
                if (lc4k_input_value(f, &die, LC4K_INF_THRESHOLD, input) != sig.threshold)
                    checker.fail(name + ": wrong input threshold");
            }
        }
        if (!die.ze && design.default_pull >= 0 &&
            die.pull[lc4k_global_value(map.fuses.data(), &die, LC4K_XF_PULL)] != design.default_pull)
            checker.fail("wrong pull of the pins");
        if (checker.errors) {
            std::cerr << "lc4k_check: " << checker.errors << " functions differ\n";
            return 1;
        }
        std::cout << "lc4k_check: the functions of " << design.signals.size() << " signals agree\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "lc4k_check: " << error.what() << '\n';
        return 2;
    }
}
