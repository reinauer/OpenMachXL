// The Verilog netlist and SDF file of an ispMACH 4000 fit. Each instance
// is one element of the device with the cells of lc4k_cells.v: the input
// buffer of a pin (once for logic, once as a block clock, once as a
// global output enable), a GLB input of the switch matrix, a product term,
// the sum, the XOR gate, the combinatorial output, the registers and
// latches, the polarity of a control, the output enable and the output
// buffer. The SDF file gives each instance the delay the path delay
// report counts for it, so the delays along a path add up to the
// reported one.
#include "lc4k_timing.hpp"
#include <cctype>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>

namespace machxl {
namespace lc4k {
namespace {
// Verilog and SystemVerilog keywords: a name equal to one is written as
// an escaped identifier.
const std::string keywords =
    " "
    "accept_on alias always always_comb always_ff always_latch and assert assign assume automatic before "
    "begin bind bins binsof bit break buf bufif0 bufif1 byte case casex casez cell chandle checker class "
    "clocking cmos config const constraint context continue cover covergroup coverpoint cross deassign "
    "default defparam design disable dist do edge else end endcase endchecker endclass endclocking "
    "endconfig endfunction endgenerate endgroup endinterface endmodule endpackage endprimitive "
    "endprogram endproperty endspecify endsequence endtable endtask enum event eventually expect export "
    "extends extern final first_match for force foreach forever fork forkjoin function generate genvar "
    "global highz0 highz1 if iff ifnone ignore_bins illegal_bins implements implies import incdir "
    "include initial inout input inside instance int integer interconnect interface intersect join "
    "join_any join_none large let liblist library local localparam logic longint macromodule matches "
    "medium modport module nand negedge nettype new nexttime nmos nor noshowcancelled not notif0 notif1 "
    "null or output package packed parameter pmos posedge primitive priority program property protected "
    "pull0 pull1 pulldown pullup pulsestyle_ondetect pulsestyle_onevent pure rand randc randcase "
    "randsequence rcmos real realtime ref reg reject_on release repeat restrict return rnmos rpmos rtran "
    "rtranif0 rtranif1 s_always s_eventually s_nexttime s_until s_until_with scalared sequence shortint "
    "shortreal showcancelled signed small soft solve specify specparam static string strong strong0 "
    "strong1 struct super supply0 supply1 sync_accept_on sync_reject_on table tagged task this "
    "throughout time timeprecision timeunit tran tranif0 tranif1 tri tri0 tri1 triand trior trireg type "
    "typedef union unique unique0 unsigned until until_with untyped use uwire var vectored virtual void "
    "wait wait_order wand weak weak0 weak1 while wildcard wire with within wor xnor xor ";

// A name as a Verilog identifier: as it is when it is a simple identifier
// and no keyword, else escaped ("\name ").
std::string ident(const std::string& name)
{
    bool simple = !name.empty() && (name[0] == '_' || std::isalpha(static_cast<unsigned char>(name[0])));
    for (char c : name)
        simple = simple && (c == '_' || c == '$' || std::isalnum(static_cast<unsigned char>(c)));
    simple = simple && keywords.find(" " + name + " ") == std::string::npos;
    if (simple)
        return name;
    std::string escaped = "\\";
    for (char c : name)
        escaped += std::isspace(static_cast<unsigned char>(c)) ? '_' : c;
    return escaped + " ";
}

// A delay in units of 10 ps as ns.
std::string ns(int t)
{
    if (t < 0)
        t = 0;
    char text[32];
    std::snprintf(text, sizeof text, "%d.%02d", t / 100, t % 100);
    std::string s = text;
    while (s.size() > 3 && s.back() == '0')
        s.pop_back();
    return s;
}

std::string triple(int t)
{
    const auto v = ns(t);
    return "(" + v + ":" + v + ":" + v + ")";
}

std::string cell_label(int cell)
{
    char text[16];
    lc4k_cell_name(cell, text, sizeof text);
    return text;
}

std::string glb_label(int glb)
{
    const auto name = cell_label(16 * glb);
    return name.substr(0, name.find_first_of("0123456789"));
}

class Writer
{
   public:
    Writer(const Netlist& n, const SpeedGrade& speed, bool sdf) : n_(n), speed_(speed), t_(speed.t), sdf_(sdf)
    {
        const auto nets = n_.nets.size();
        std::vector<std::set<int>> glbs(nets);
        for (const auto& r : n_.routes)
            if (r.net >= 0 && std::size_t(r.net) < nets) {
                glbs[std::size_t(r.net)].insert(r.glb);
                gi_[{r.glb, r.net}] = r.gi;
            }
        route_.assign(nets, t_[T_ROUTE]);
        for (std::size_t i = 0; i < nets; ++i)
            if (glbs[i].size() > 1)
                route_[i] += t_[T_BLA] * int(glbs[i].size() - 1);
        const auto pins = std::size_t(n_.part.package->n_pins);
        pin_signal_.assign(pins, -1);
        pin_in_.assign(pins, false);
        pin_out_.assign(pins, false);
        for (std::size_t s = 0; s < n_.signals.size(); ++s)
            if (n_.signals[s].pin >= 0)
                pin_signal_[std::size_t(n_.signals[s].pin)] = int(s);
    }

    SimulationFiles write(const std::string& module, const std::string& version)
    {
        for (std::size_t c = 0; c < n_.cells.size(); ++c)
            if (!n_.cells[c].empty)
                macrocell(int(c));
        for (std::size_t c = 0; c < n_.cells.size(); ++c)
            if (n_.cells[c].pin >= 0)
                output(int(c));
        SimulationFiles files;
        std::ostringstream v;
        v << "// " << module << ".vo: Verilog netlist of " << n_.design << ", fitted to " << n_.part.label << "\n";
        v << "// Written by machfitr " << version << ".\n//\n";
        v << "// The cells are those of lc4k_cells.v; the instance names give the\n"
             "// macrocell (A12), GLB (A$gi3: an input of GLB A) or pin (P12) of each\n"
             "// element.  Ports are pin levels.\n";
        if (sdf_)
            v << "// The delays are in " << module << ".sdo (SDF 3.0), speed grade -" << speed_.name
              << ".  Define\n// FUSECRAFT_SDF_ANNOTATE to have the module annotate itself from it, or\n"
                 "// annotate the instance from the testbench.\n";
        else
            v << "// Without an SDF file the netlist simulates the logic only.\n";
        v << "\n`timescale 1ns/1ps\n\nmodule " << ident(module) << " (";
        bool first = true;
        for (std::size_t p = 0; p < pin_signal_.size(); ++p)
            if (pin_in_[p] || pin_out_[p]) {
                v << (first ? "" : ", ") << port(int(p));
                first = false;
            }
        v << ");\n";
        for (std::size_t p = 0; p < pin_signal_.size(); ++p)
            if (pin_in_[p] || pin_out_[p])
                v << "    "
                  << (pin_in_[p] && pin_out_[p] ? "inout"
                      : pin_out_[p]             ? "output"
                                                : "input")
                  << " " << port(int(p)) << ";   // pin " << n_.part.package->pins[p].name << "\n";
        v << "\n" << decl_.str();
        // The nodes by name, where no port has the name.
        std::set<std::string> ports;
        for (std::size_t p = 0; p < pin_signal_.size(); ++p)
            if (pin_in_[p] || pin_out_[p])
                ports.insert(port(int(p)));
        v << "\n";
        for (std::size_t c = 0; c < n_.cells.size(); ++c) {
            const auto name = ident(n_.cells[c].name);
            if (!ports.count(name) && !n_.cells[c].empty)
                v << "    wire " << name << " = " << mc_out(int(c)) << ";   // " << cell_label(n_.cells[c].cell)
                  << "\n";
        }
        for (const auto& sig : n_.signals) {
            const std::string out = sig.oscillator ? "OSCTIMER$timerout" : "OSCTIMER$oscout";
            if (sig.oscillator >= 0 && made_.count(out))
                v << "    wire " << ident(sig.name) << " = " << out << "_o;   // "
                  << (sig.oscillator ? "TIMEROUT" : "OSCOUT") << "\n";
        }
        v << "\n" << body_.str();
        if (sdf_)
            v << "\n`ifdef FUSECRAFT_SDF_ANNOTATE\n    initial $sdf_annotate(\"" << module << ".sdo\");\n`endif\n";
        v << "endmodule\n";
        files.verilog = v.str();
        if (sdf_) {
            std::ostringstream s;
            s << "(DELAYFILE\n  (SDFVERSION \"3.0\")\n  (DESIGN \"";
            for (char c : module) {
                if (c == '"' || c == '\\')
                    s << '\\';
                s << c;
            }
            s << "\")\n  (VENDOR \"OpenMachXL\")\n  (PROGRAM \"machfitr\")\n  (VERSION \"" << version << "\")\n";
            s << "  (DIVIDER .)\n  (PROCESS \"" << n_.part.device->name << " speed grade -" << speed_.name
              << "\")\n  (TIMESCALE 1ns)\n";
            s << timing_.str() << ")\n";
            files.sdf = s.str();
        }
        return files;
    }

   private:
    const Netlist& n_;
    const SpeedGrade& speed_;
    const int* t_;
    bool sdf_;
    std::ostringstream decl_, body_, timing_;
    std::vector<int> route_, pin_signal_;
    std::vector<bool> pin_in_, pin_out_;
    std::map<std::pair<int, int>, int> gi_;  // (GLB, net) -> GLB input
    std::set<std::string> made_;
    std::string oscillator_;  // the instance of the oscillator, once made

    bool make(const std::string& name) { return made_.insert(name).second; }

    // SDF
    void sdf_cell(const std::string& cell, const std::string& instance)
    {
        timing_ << "  (CELL (CELLTYPE \"" << cell << "\") (INSTANCE ";
        for (char c : instance)
            timing_ << (c == '$' ? "\\$" : std::string(1, c));
        timing_ << ")\n";
    }

    void iopath(const std::string& from, const std::string& to, int rise, int fall)
    {
        timing_ << "      (IOPATH " << from << " " << to << " " << triple(rise) << " " << triple(fall) << ")\n";
    }

    // A cell with one path i -> o; its output net.
    std::string simple(const std::string& cell, const std::string& params, const std::string& name,
                       const std::string& in, int delay)
    {
        const auto out = name + "_o";
        if (!make(name))
            return out;
        decl_ << "    wire " << out << ";\n";
        body_ << "    " << cell << " " << params << (params.empty() ? "" : " ") << name << " (.i(" << in << "), .o("
              << out << "));\n";
        sdf_cell(cell, name);
        timing_ << "    (DELAY (ABSOLUTE\n";
        iopath("i", "o", delay, delay);
        timing_ << "    ))\n  )\n";
        return out;
    }

    // A polarity: the net itself or its complement.
    std::string polarity(const std::string& name, const std::string& in, bool invert)
    {
        if (!invert || in == "1'b0" || in == "1'b1")
            return invert ? (in == "1'b0" ? "1'b1" : in == "1'b1" ? "1'b0" : in) : in;
        return simple("lc4k_pol", "#(.INV(1'b1))", name, in, 0);
    }

    // Pins
    std::string port(int pin) const
    {
        const int s = pin_signal_[std::size_t(pin)];
        return ident(s >= 0 ? n_.signals[std::size_t(s)].name : "pin$" + std::string(n_.part.package->pins[pin].name));
    }

    // The input buffer of the pin of signal s: for logic (T_IN), a block
    // clock (T_GCLK_IN) or a global output enable (T_GOE).
    std::string input(int s, TimingParameter buffer)
    {
        const auto& sig = n_.signals[std::size_t(s)];
        if (sig.pin < 0)
            return "1'bx";
        pin_in_[std::size_t(sig.pin)] = true;
        const std::string name        = "P" + std::string(n_.part.package->pins[sig.pin].name) +
                                        (buffer == T_IN        ? "$in"
                                         : buffer == T_GCLK_IN ? "$gclk"
                                                               : "$goe");
        const int pull                = sig.pull < 0 ? LC4K_PULL_PULLUP : sig.pull;
        const auto out                = name + "_o";
        if (!make(name))
            return out;
        decl_ << "    wire " << out << ";\n";
        body_ << "    lc4k_ibuf #(.PULL(" << pull << ")) " << name << " (.pad(" << port(sig.pin) << "), .o(" << out
              << "));\n";
        sdf_cell("lc4k_ibuf", name);
        const int d = t_[buffer] + input_adder(n_.part, sig.io_type);
        timing_ << "    (DELAY (ABSOLUTE\n";
        iopath("pad", "o", d, d);
        timing_ << "    ))\n  )\n";
        return out;
    }

    // Output k of the oscillator (0 OSCOUT, 1 TIMEROUT) after its delay.
    // The oscillator runs at its nominal 5 MHz.
    std::string oscillator_output(int k)
    {
        const auto& o = n_.oscillator;
        if (oscillator_.empty()) {
            oscillator_ = "OSCTIMER";
            decl_ << "    wire OSCTIMER$osc, OSCTIMER$timer;\n";
            body_ << "    lc4k_osctimer #(.DIV(" << o.divider << ")) OSCTIMER (.dis("
                  << (o.disable >= 0 ? mc_out(o.disable) : "1'b0") << "), .res("
                  << (o.reset >= 0 ? mc_out(o.reset) : "1'b0") << "), .osc(OSCTIMER$osc), .timer(OSCTIMER$timer));\n";
        }
        return simple("lc4k_route", "", k ? "OSCTIMER$timerout" : "OSCTIMER$oscout",
                      k ? "OSCTIMER$timer" : "OSCTIMER$osc", oscillator_delay(k, o.divider, speed_));
    }

    // Macrocells
    std::string mc_out(int c) const
    {
        const auto& cell = n_.cells[std::size_t(c)];
        return cell_label(cell.cell) + (cell.storage == Storage::Combinatorial ? "$comb_o"
                                        : cell.storage == Storage::Latch       ? "$latch_o"
                                                                               : "$reg_o");
    }

    // A net at the inputs of GLB g.
    std::string glb_input(int g, int index)
    {
        const auto& net        = n_.nets[std::size_t(index)];
        const auto& sig        = n_.signals[std::size_t(net.signal)];
        const auto found       = gi_.find({g, index});
        const std::string name = glb_label(g) + (found != gi_.end() ? "$gi" + std::to_string(found->second)
                                                                    : "$net" + std::to_string(index));
        if (sig.oscillator >= 0)
            return simple("lc4k_route", "", name, oscillator_output(sig.oscillator),
                          route_[std::size_t(index)] + t_[T_FBK]);
        if (net.kind == NetKind::Feedback && sig.cell >= 0)
            return simple("lc4k_route", "", name, mc_out(sig.cell), route_[std::size_t(index)] + t_[T_FBK]);
        return simple("lc4k_route", "", name, input(net.signal, T_IN), route_[std::size_t(index)]);
    }

    // A product term of GLB g with the delay of what it drives.
    std::string term(const std::string& name, int g, const Product& product, int delay)
    {
        const auto out = name + "_o";
        if (product.empty())
            return "1'b1";
        if (!make(name))
            return out;
        std::string inputs, negated;
        for (auto l = product.rbegin(); l != product.rend(); ++l) {
            inputs += (inputs.empty() ? "" : ", ") + glb_input(g, l->net);
            negated += l->negated ? '1' : '0';
        }
        const auto n = std::to_string(product.size());
        decl_ << "    wire " << out << ";\n";
        body_ << "    lc4k_pterm #(.N(" << n << "), .NEG(" << n << "'b" << negated << ")) " << name << " (.i({"
              << inputs << "}), .o(" << out << "));\n";
        sdf_cell("lc4k_pterm", name);
        timing_ << "    (DELAY (ABSOLUTE\n";
        iopath("i", "o", delay, delay);
        timing_ << "    ))\n  )\n";
        return out;
    }

    std::string term(const std::string& name, int g, const TimedTerm& t, int delay)
    {
        if (t.product.empty())
            return t.negated ? "1'b0" : "1'b1";
        return polarity(name + "$inv", term(name, g, t.product, delay), t.negated);
    }

    void macrocell(int c)
    {
        const auto& cell = n_.cells[std::size_t(c)];
        const int g      = cell.cell / 16;
        const auto mc    = cell_label(cell.cell);
        if (cell.input >= 0) {
            // An input register: its data from the pad, through tINREG.
            const auto data = simple("lc4k_route", "", mc + "$inreg", input(cell.input, T_IN),
                                     t_[T_INREG] + (n_.zero_hold ? t_[T_INDIO] : 0));
            storage(c, data);
            return;
        }
        // The sum and the XOR gate.
        std::string terms;
        for (std::size_t i = cell.sum.size(); i-- > 0;) {
            const int steps = i < cell.steps.size() ? cell.steps[i] : 0;
            const auto pt   = term(mc + "$s" + std::to_string(i), g, cell.sum[i], t_[T_MCELL] + steps * t_[T_EXP]);
            terms += (terms.empty() ? "" : ", ") + pt;
        }
        std::string sum = "1'b0";
        if (!cell.sum.empty()) {
            const auto name = mc + "$sum";
            sum             = name + "_o";
            decl_ << "    wire " << sum << ";\n";
            body_ << "    lc4k_sum #(.N(" << cell.sum.size() << ")) " << name << " (.pt({" << terms << "}), .o(" << sum
                  << "));\n";
            sdf_cell("lc4k_sum", name);
            timing_ << "    (DELAY (ABSOLUTE\n";
            iopath("pt", "o", 0, 0);
            timing_ << "    ))\n  )\n";
        }
        const std::string pt0 = cell.pt0 ? term(mc + "$pt0", g, *cell.pt0, t_[T_MCELL]) : std::string("1'b0");
        const auto xor_name = mc + "$xor";
        const auto data     = xor_name + "_o";
        decl_ << "    wire " << data << ";\n";
        body_ << "    lc4k_xor #(.INV(1'b" << cell.invert << ")) " << xor_name << " (.a(" << sum << "), .b(" << pt0
              << "), .o(" << data << "));\n";
        sdf_cell("lc4k_xor", xor_name);
        timing_ << "    (DELAY (ABSOLUTE\n";
        iopath("a", "o", 0, 0);
        iopath("b", "o", 0, 0);
        timing_ << "    ))\n  )\n";
        if (cell.storage == Storage::Combinatorial) {
            simple("lc4k_comb", "", mc + "$comb", data, t_[T_PDI]);
            return;
        }
        storage(c, data);
    }

    // The register or latch of macrocell c with its data and controls.
    void storage(int c, const std::string& data)
    {
        const auto& cell = n_.cells[std::size_t(c)];
        const int g      = cell.cell / 16;
        const auto mc    = cell_label(cell.cell);
        // The clock, clock enable, initialization and asynchronous control.
        const auto glb    = glb_label(g);
        std::string clock = "1'b0", enable = "1'b1", reset = "1'b0", preset = "1'b0";
        switch (cell.clock) {
        case ClockSource::Block:
            clock = polarity(mc + "$clkinv", input(cell.clock_signal, T_GCLK_IN), cell.clock_low);
            break;
        case ClockSource::Term:
            clock = term(mc + "$pt1", g, *cell.clock_term, t_[T_PTCLK]);
            break;
        case ClockSource::Shared:
            clock = term(glb + "$clk", g, *cell.clock_term, t_[T_BCLK]);
            break;
        case ClockSource::None:
            break;
        }
        if (cell.enable == EnableSource::Term)
            enable = term(mc + "$pt2", g, *cell.enable_term, t_[T_PTCLK]);
        else if (cell.enable == EnableSource::Shared)
            enable = term(glb + "$clk", g, *cell.enable_term, t_[T_BCLK]);
        std::string init = "1'b0", other = "1'b0";
        if (cell.init == InitSource::Term)
            init = term(mc + "$pt3", g, *cell.init_term, t_[T_PTSR]);
        else if (cell.init == InitSource::Shared)
            init = term(glb + "$init", g, *cell.init_term, t_[T_BSR]);
        if (cell.async_term)
            other = term(mc + "$pt2", g, *cell.async_term, t_[T_PTSR]);
        (cell.init_set ? preset : reset) = std::move(init);
        (cell.init_set ? reset : preset) = std::move(other);
        const bool latch                 = cell.storage == Storage::Latch;
        const char* type = latch ? "lc4k_latch" : cell.storage == Storage::TRegister ? "lc4k_tff" : "lc4k_dff";
        const char* d    = cell.storage == Storage::TRegister ? "t" : "d";
        const auto name  = mc + (latch ? "$latch" : "$reg");
        const bool block = cell.clock == ClockSource::Block;
        // An input register has its own setup and hold time; a T register
        // keeps its setup time, a latch both.
        const bool in   = cell.input >= 0;
        const int setup = t_[cell.storage == Storage::TRegister ? (block ? T_ST : T_ST_PT)
                             : latch                            ? (block ? T_SL : T_SL_PT)
                             : in                               ? (block ? T_SIR : T_SIR_PT)
                                                                : (block ? T_S : T_S_PT)];
        const int hold  = t_[latch                                ? T_HL
                             : in                                 ? (block ? T_HIR : T_HIR_PT)
                             : cell.storage == Storage::TRegister ? T_HT
                                                                  : T_H];
        decl_ << "    wire " << name << "_o;\n";
        // The limits of the procedural timing checks, in ps.
        body_ << "    " << type << " #(.INIT(1'b" << cell.power_up << "), .TIMING_CHECKS(" << (sdf_ ? 1 : 0)
              << "), .SETUP_PS(" << 10 * setup << "), .HOLD_PS(" << 10 * hold << ")";
        if (!latch)
            body_ << ", .CE_SETUP_PS(" << 10 * t_[T_CES] << "), .CE_HOLD_PS(" << 10 * t_[T_CEH] << ")";
        body_ << ") " << name << " (." << d << "(" << data << "), ." << (latch ? "g" : "clk") << "(" << clock << ")";
        if (!latch)
            body_ << ", .ce(" << enable << ")";
        body_ << ", .ar(" << reset << "), .ap(" << preset << "), .q(" << name << "_o));\n";
        sdf_cell(type, name);
        timing_ << "    (DELAY (ABSOLUTE\n";
        if (latch) {
            iopath("d", "q", t_[T_PDLI], t_[T_PDLI]);
            iopath("(posedge g)", "q", t_[T_GOI], t_[T_GOI]);
        } else
            iopath("(posedge clk)", "q", t_[T_COI], t_[T_COI]);
        iopath("ar", "q", t_[T_SRI], t_[T_SRI]);
        iopath("ap", "q", t_[T_SRI], t_[T_SRI]);
        timing_ << "    ))\n    (TIMINGCHECK\n";
        const std::string edge = latch ? "(negedge g)" : "(posedge clk)";
        timing_ << "      (SETUP " << d << " " << edge << " " << triple(setup) << ")\n";
        timing_ << "      (HOLD " << d << " " << edge << " " << triple(hold) << ")\n";
        if (!latch) {
            timing_ << "      (SETUP ce (posedge clk) " << triple(t_[T_CES]) << ")\n";
            timing_ << "      (HOLD ce (posedge clk) " << triple(t_[T_CEH]) << ")\n";
        }
        timing_ << "    )\n  )\n";
    }

    // The 5-PT fast path of an output: the terms of its cluster (its sum,
    // or its XOR term alone) with tPDb, summed with the polarity of the
    // macrocell.
    std::string fast_path(int c)
    {
        const auto& cell = n_.cells[std::size_t(c)];
        const int g      = cell.cell / 16;
        const auto mc    = cell_label(cell.cell);
        auto products    = cell.sum;
        if (cell.pt0)
            products.push_back(*cell.pt0);
        std::string terms;
        for (std::size_t i = products.size(); i-- > 0;)
            terms += (terms.empty() ? "" : ", ") + term(mc + "$f" + std::to_string(i), g, products[i], t_[T_PDB]);
        std::string sum = "1'b0";
        if (!products.empty()) {
            const auto name = mc + "$fsum";
            sum             = name + "_o";
            decl_ << "    wire " << sum << ";\n";
            body_ << "    lc4k_sum #(.N(" << products.size() << ")) " << name << " (.pt({" << terms << "}), .o(" << sum
                  << "));\n";
            sdf_cell("lc4k_sum", name);
            timing_ << "    (DELAY (ABSOLUTE\n";
            iopath("pt", "o", 0, 0);
            timing_ << "    ))\n  )\n";
        }
        const auto name = mc + "$fast";
        decl_ << "    wire " << name << "_o;\n";
        body_ << "    lc4k_xor #(.INV(1'b" << cell.invert << ")) " << name << " (.a(" << sum << "), .b(1'b0), .o("
              << name << "_o));\n";
        sdf_cell("lc4k_xor", name);
        timing_ << "    (DELAY (ABSOLUTE\n";
        iopath("a", "o", 0, 0);
        iopath("b", "o", 0, 0);
        timing_ << "    ))\n  )\n";
        return name + "_o";
    }

    // A global output enable at the I/O cells.
    std::string global_enable(int line)
    {
        for (const auto& e : n_.enables) {
            if (e.line != line)
                continue;
            const auto name = "GOE" + std::to_string(line);
            if (e.signal >= 0)
                return polarity(name + "$inv", input(e.signal, T_GOE), e.low);
            if (e.term)
                return term(glb_label(e.host) + "$oe", e.host, *e.term, t_[T_GPTOE]);
        }
        return "1'b1";
    }

    void output(int c)
    {
        const auto& cell   = n_.cells[std::size_t(c)];
        const int g        = cell.cell / 16;
        const auto mc      = cell_label(cell.cell);
        const int adder    = output_adder(n_.part, cell.io_type);
        std::string enable = "1'b1";
        if (cell.output_enable == OutputEnableSource::Off)
            enable = "1'b0";
        else if (cell.output_enable == OutputEnableSource::Term && cell.enable_out)
            enable = term(mc + "$pt4", g, *cell.enable_out, t_[T_PTOE]);
        else if (cell.output_enable == OutputEnableSource::Global)
            enable = global_enable(cell.goe);
        const auto pin = std::string("P") + n_.part.package->pins[cell.pin].name;
        if (enable != "1'b1" && enable != "1'b0") {
            // The enable and disable times of the output buffer.
            const auto name = pin + "$oe";
            const auto out  = name + "_o";
            decl_ << "    wire " << out << ";\n";
            body_ << "    lc4k_oe " << name << " (.i(" << enable << "), .o(" << out << "));\n";
            sdf_cell("lc4k_oe", name);
            timing_ << "    (DELAY (ABSOLUTE\n";
            iopath("i", "o", t_[T_EN] + adder + (cell.slow ? t_[T_SLW] : 0), t_[T_DIS] + adder);
            timing_ << "    ))\n  )\n";
            enable = out;
        }
        pin_out_[std::size_t(cell.pin)] = true;
        const std::string data          = cell.fast_path ? fast_path(c) : mc_out(c);
        const auto name                 = pin + "$obuf";
        body_ << "    lc4k_obuf #(.OD(1'b" << cell.open_drain << ")) " << name << " (.i(" << data << "), .oe(" << enable
              << "), .pad(" << port(cell.pin) << "));\n";
        sdf_cell("lc4k_obuf", name);
        const int d =
            (cell.orp_bypass || cell.fast_path ? 0 : t_[T_ORP]) + t_[T_BUF] + adder + (cell.slow ? t_[T_SLW] : 0);
        timing_ << "    (DELAY (ABSOLUTE\n";
        iopath("i", "pad", d, d);
        iopath("oe", "pad", 0, 0);
        timing_ << "    ))\n  )\n";
    }
};
}  // namespace

SimulationFiles simulation_files(const Netlist& netlist, const SpeedGrade& speed, const std::string& module, bool sdf,
                                 const std::string& version)
{
    Writer writer(netlist, speed, sdf);
    return writer.write(module, version);
}
}  // namespace lc4k
}  // namespace machxl
