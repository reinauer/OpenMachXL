#include "fitter_mach5_report.hpp"
#include "banner.hpp"
#include <algorithm>
#include <map>

namespace machxl {
namespace {
using Kind                      = Mach5ReportSignal::Kind;
constexpr unsigned cells        = Mach5DeviceLayout::cells_per_block;
constexpr unsigned blocks_each  = Mach5DeviceLayout::blocks_per_segment;
constexpr unsigned array_inputs = 32;
constexpr unsigned cluster_size = 4;

std::string right(const std::string& text, std::size_t width)
{
    return text.size() >= width ? text : std::string(width - text.size(), ' ') + text;
}
std::string right(unsigned long value, std::size_t width)
{
    return right(std::to_string(value), width);
}
std::string left(const std::string& text, std::size_t width)
{
    return text.size() >= width ? text : text + std::string(width - text.size(), ' ');
}
std::string two_digits(unsigned value)
{
    return (value < 10 ? "0" : "") + std::to_string(value);
}
std::string block_name(unsigned block)
{
    return std::to_string(block / blocks_each) + char('A' + block % blocks_each);
}
std::string heading(const std::string& title)
{
    return title + "\n" + std::string(title.size(), '~') + "\n";
}

// How far the fit of a report got.
enum class Known : std::uint8_t
{
    Design,  // the design alone: no signal has a place
    Places,  // every signal has its place; the fit has no routes
    Fit
};

class Report
{
   public:
    explicit Report(const Mach5ReportData& data, Known known = Known::Fit)
        : data_(data), layout_(*data.layout), known_(known)
    {
        for (std::size_t n = 0; n < data_.signals.size(); ++n) {
            const auto& signal = data_.signals[n];
            // Without places a pin is what the design declares as one.
            const bool pin = known_ == Known::Design ? !signal.node : signal.pin != 0;
            if (signal.kind == Kind::Input) {
                if (pin)
                    inputs_.push_back(int(n));
            } else if (!pin) {
                buried_.push_back(int(n));
            } else if (signal.output_enable && signal.pad_read) {
                bidirs_.push_back(int(n));
            } else {
                outputs_.push_back(int(n));
            }
        }
        // The fan-out list: the pins with logic in the order of the
        // design, then the buried signals.
        for (std::size_t n = 0; n < data_.signals.size(); ++n)
            if (data_.signals[n].kind != Kind::Input && data_.signals[n].pin)
                logic_.push_back(int(n));
        logic_.insert(logic_.end(), buried_.begin(), buried_.end());
        readers_.resize(data_.signals.size());
        for (const int user : logic_)
            for (const int source : data_.signals[std::size_t(user)].reads)
                readers_[std::size_t(source)].push_back(user);
        // A cluster counts as used when it serves a signal, and the cluster
        // of a macrocell does when the logic of that macrocell needs none
        // or has an XOR term.
        std::vector<bool> served(data_.signals.size(), false);
        for (const int owner : data_.clusters)
            if (owner >= 0)
                served[std::size_t(owner)] = true;
        clusters_.assign(layout_.blocks(), 0);
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            std::vector<bool> used(cells, false);
            for (unsigned c = 0; c < cells; ++c)
                used[c] = data_.clusters[std::size_t(b) * cells + c] >= 0;
            for (std::size_t n = 0; n < data_.signals.size(); ++n) {
                const auto& signal = data_.signals[n];
                if (signal.kind != Kind::Input && (!served[n] || signal.xor_terms) &&
                    unsigned(signal.cell) / cells == b)
                    used[unsigned(signal.cell) % cells] = true;
            }
            clusters_[b] = unsigned(std::count(used.begin(), used.end(), true));
        }
        fan_in_.assign(layout_.blocks(), 0);
        reading_.assign(data_.signals.size(), std::vector<bool>(layout_.blocks(), false));
        for (unsigned b = 0; b < layout_.blocks(); ++b)
            for (unsigned i = 0; i < array_inputs; ++i)
                if (const int signal = data_.array_inputs[std::size_t(b) * array_inputs + i];
                    signal >= 0 && known_ == Known::Fit) {
                    ++fan_in_[b];
                    reading_[std::size_t(signal)][b] = true;
                }
        // Without routes a block reads what its logic reads.
        if (known_ == Known::Places)
            for (std::size_t n = 0; n < data_.signals.size(); ++n)
                if (data_.signals[n].kind != Kind::Input && data_.signals[n].cell >= 0)
                    for (const int source : data_.signals[n].reads)
                        reading_[std::size_t(source)][unsigned(data_.signals[n].cell) / cells] = true;
    }

    // The report of a fit that was refused with `refusal`: the design, and
    // with places the pinout, the signal lists and the blocks `blocks`.
    std::string refused(const std::string& refusal, std::vector<unsigned> blocks)
    {
        summary(&refusal);
        design();
        if (known_ != Known::Places)
            return out_;
        line("<Note> The fit was refused after every signal had its place. The pinout");
        line("       and the signal lists give those places; a block reads in them");
        line("       what its logic reads.");
        line();
        line();
        pinout();
        signal_list("Input_Signal_List", "Input", inputs_, false);
        signal_list("Output_Signal_List", "Output", outputs_, true);
        signal_list("Bidir_Signal_List", "Bidir", bidirs_, true);
        signal_list("Buried_Signal_List", "Node", buried_, true);
        // The blocks that the refusal names.
        if (blocks.empty())
            for (unsigned b = 0; b < layout_.blocks(); ++b)
                if (refusal.find("block " + block_name(b)) != std::string::npos)
                    blocks.push_back(b);
        for (const unsigned b : blocks)
            if (b < layout_.blocks())
                refused_block(b);
        return out_;
    }

    std::string text()
    {
        summary();
        design();
        device();
        blocks();
        options();
        pinout();
        signal_list("Input_Signal_List", "Input", inputs_, false);
        signal_list("Output_Signal_List", "Output", outputs_, true);
        signal_list("Bidir_Signal_List", "Bidir", bidirs_, true);
        signal_list("Buried_Signal_List", "Node", buried_, true);
        fan_out();
        array();
        return out_;
    }

   private:
    void line(const std::string& text = {}) { out_ += text + "\n"; }
    // The end of a page of the report.
    void page() { line("\f"); }

    // The functions of a block and the signals that its logic reads.
    void refused_block(unsigned b)
    {
        static const char* const types[] = {"I/O", "COM", "DFF", "TFF", "LAT"};
        out_ += heading("BLOCK_" + block_name(b) + "_AS_REFUSED");
        unsigned functions = 0, terms = 0, read = 0;
        std::vector<std::string> rows;
        std::vector<std::string> sources;
        for (std::size_t n = 0; n < data_.signals.size(); ++n) {
            const auto& signal = data_.signals[n];
            if (signal.kind != Kind::Input && signal.cell >= 0 && unsigned(signal.cell) / cells == b) {
                ++functions;
                terms += signal.terms;
                rows.push_back(right(unsigned(signal.cell) % cells, 5) + right(signal.terms, 5) + "  " +
                               types[int(signal.kind)] + "   " + signal.name);
            }
            if (reading_[n][b]) {
                ++read;
                // The names in lines of at most 75 columns.
                if (sources.empty() || sources.back().size() + signal.name.size() >= 75)
                    sources.emplace_back();
                sources.back() += " " + signal.name;
            }
        }
        const auto count = [&](const std::string& what, unsigned long value, unsigned long of) {
            line(what + right(value, 39 - what.size()) + " of " + std::to_string(of));
        };
        count("  Macrocells with Logic :", functions, cells);
        count("  Signals to Read :", read, array_inputs);
        line("  Product Terms :" + right(terms, 39 - 17));
        line();
        line("  Mc#  PTs  Type  Signal");
        line(std::string(75, '-'));
        std::sort(rows.begin(), rows.end());
        for (const auto& row : rows)
            line(row);
        line(std::string(75, '-'));
        line();
        line("Signals that the logic of the block reads:");
        for (const auto& row : sources)
            line(row);
        page();
        line();
        line();
    }

    // The head of the report; `refusal` is why the fit was refused.
    void summary(const std::string* refusal = nullptr)
    {
        out_ += program_banner("MACHFITR", "\n") + "\n\n\n";
        out_ += heading("Project_Summary");
        line();
        line("Project Name :          " + data_.name);
        if (!data_.timestamp.empty())
            line("Project Fitted on :     " + data_.timestamp);
        line();
        line("Device :                " + data_.part->type);
        line("Package :               " + data_.part->package);
        // An ordering part number gives the speed before the package letter.
        const auto dash = data_.part_number.rfind('-');
        std::string speed;
        for (auto at = dash + 1; dash != std::string::npos && at < data_.part_number.size() &&
                                 data_.part_number[at] >= '0' && data_.part_number[at] <= '9';
             ++at)
            speed += data_.part_number[at];
        if (!speed.empty())
            line("Speed :                 -" + speed);
        line("Partnumber :            " + data_.part_number);
        line();
        line();
        if (refusal) {
            line("// Project '" + data_.name + "' was NOT Fitted! //");
            line();
            line(*refusal);
        } else {
            line("// Project '" + data_.name + "' was Fitted Successfully! //");
        }
        line();
        line();
    }

    static bool stores(const Mach5ReportSignal& signal)
    {
        return signal.kind == Kind::Register || signal.kind == Kind::Toggle || signal.kind == Kind::Latch;
    }

    void design()
    {
        unsigned long registers = 0, terms = 0;
        for (const auto& signal : data_.signals) {
            registers += stores(signal);
            terms += signal.terms;
        }
        const auto count = [&](const std::string& what, unsigned long value) {
            line(what + right(value, 39 - what.size()));
        };
        out_ += heading("Design_Summary");
        count("  Total Input Pins :", inputs_.size());
        count("  Total Output Pins :", outputs_.size());
        count("  Total Bidir I/O Pins :", bidirs_.size());
        count("  Total Flip-Flops :", registers);
        count("  Total Product Terms :", terms);
        count("  Total Reserved Pins :", 0);
        line();
        line();
    }

    void device()
    {
        unsigned long clock_pins = 0, io_pins = 0, io_total = 0, logic = 0, terms = 0, clusters = 0, inputs = 0,
                      total_inputs = std::size_t(layout_.blocks()) * array_inputs;
        for (const auto& signal : data_.signals) {
            clock_pins += signal.clock_pin >= 0;
            io_pins += signal.pad >= 0;
            logic += signal.kind != Kind::Input;
            terms += signal.terms;
        }
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            inputs += fan_in_[b];
            clusters += clusters_[b];
            for (unsigned pad = 0; pad < cells; ++pad)
                io_total += layout_.pad_pin(b, pad) != 0;
        }
        const auto use = [&](const std::string& what, unsigned long total, unsigned long used) {
            line(left(what, 30) + right(total, 5) + right(used, 9) + right(total - used, 7) + "    -->" +
                 right(total ? used * 100 / total : 0, 6));
        };
        out_ += heading("Device_Resource_Summary");
        line("                                 Total");
        line("                               Available  Used  Available  Utilization");
        line("Dedicated Pins");
        line("  Input-Only Pins                ..       ..     ..    -->    ..");
        use("  Clock/Input Pins", 4, clock_pins);
        use("I/O Pins", io_total, io_pins);
        use("Logic Macrocells", layout_.macrocells, logic);
        line("  Unusable Macrocells            ..        0     ..");
        line();
        use("Central Switch Matrix Outputs", total_inputs, inputs);
        use("Logical Product Terms", std::size_t(layout_.macrocells) * cluster_size, terms);
        use("Product Term Clusters", layout_.macrocells, clusters);
        use("Segment Interconnect Lines", layout_.lines, data_.long_lines);
        page();
        line();
        line();
    }

    void blocks()
    {
        struct Use
        {
            unsigned long pins = 0, bonded = 0, logic = 0, terms = 0, clusters = 0;
        };
        std::vector<Use> use(layout_.blocks());
        for (const auto& signal : data_.signals) {
            if (signal.pad >= 0)
                ++use[unsigned(signal.pad) / cells].pins;
            if (signal.kind != Kind::Input && signal.cell >= 0) {
                auto& block = use[unsigned(signal.cell) / cells];
                ++block.logic;
                block.terms += signal.terms;
            }
        }
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            use[b].clusters = clusters_[b];
            for (unsigned pad = 0; pad < cells; ++pad)
                use[b].bonded += layout_.pad_pin(b, pad) != 0;
        }
        const std::string rule(78, '-');
        const auto row = [&](const std::string& what, unsigned long fan_in, const Use& in, unsigned long total) {
            line(what + right(fan_in, 16 - what.size()) + right(in.pins, 7) + "/" + left(std::to_string(in.bonded), 2) +
                 right(0, 6) + right(in.logic, 5) + right(0, 7) + right(total - in.logic, 11) + right(in.terms, 9) +
                 right(in.clusters, 9));
        };
        out_ += heading("Blocks_Resource_Summary");
        line("                                                                    # of PT");
        line("                     I/O    Input  Macrocells   Macrocells   logic  clusters");
        line("            Fanin    Pins    Regs Used Unusable  available    PTs   available");
        line(rule);
        line("Maximum");
        line("  Segment    128      *(1)     8   --     --         64      256       64");
        line("  Block       32      *(1)     2   --     --         16       64       16");
        line(rule);
        line(rule);
        for (unsigned s = 0; s < layout_.segments; ++s) {
            Use segment;
            for (unsigned b = s * blocks_each; b < (s + 1) * blocks_each; ++b) {
                segment.pins += use[b].pins;
                segment.bonded += use[b].bonded;
                segment.logic += use[b].logic;
                segment.terms += use[b].terms;
                segment.clusters += use[b].clusters;
            }
            // What the lines of the segment bring to its arrays: for every
            // signal that an array of the segment reads, the lines with it
            // that array inputs read, and one line when they read none.
            std::map<int, unsigned> lines;
            for (const auto& entry : data_.lines[s]) {
                bool needed = false;
                for (unsigned b = s * blocks_each; b < (s + 1) * blocks_each; ++b)
                    needed = needed || reading_[std::size_t(entry.signal)][b];
                if (needed)
                    lines[entry.signal] += entry.read;
            }
            unsigned long brought = 0;
            for (const auto& entry : lines)
                brought += std::max(1u, entry.second);
            row("Segment " + std::to_string(s), brought, segment, cells * blocks_each);
            line();
            for (unsigned b = s * blocks_each; b < (s + 1) * blocks_each; ++b)
                row("  Block " + block_name(b), fan_in_[b], use[b], cells);
            line(rule);
        }
        line();
        line("<Note> 1 : For MACH5 devices, the number of IOs depends on the block.");
        line("<Note> 2 : Four rightmost columns above reflect last status of the placement process.");
        page();
        line();
        line();
    }

    // What this run was given and what the fitter chose itself.
    void options()
    {
        const bool assigned = std::any_of(data_.signals.begin(), data_.signals.end(),
                                          [](const Mach5ReportSignal& signal) { return signal.assigned; });
        const auto answer   = [&](const std::string& what, const std::string& value) { line(left(what, 39) + value); };
        const auto yes_no   = [&](const std::string& what, bool value) { answer(what, value ? "Yes" : "No"); };
        out_ += heading("Optimizer_and_Fitter_Options");
        yes_no("Pin Assignment :", assigned);
        yes_no("Placement File :", data_.placement_file);
        line();
        line("@Chosen_by_the_Fitter :");
        yes_no("  Places :", data_.chosen_places);
        yes_no("  Clusters and Product Terms :", data_.chosen_clusters);
        yes_no("  Control Terms :", data_.chosen_controls);
        yes_no("  Clock Lines :", data_.chosen_clocks);
        yes_no("  Routes :", data_.chosen_routes);
        line();
        line("<Note> Power and slew rate of individual signals are in the Output,");
        line("       Bidir and Buried Signal Lists.");
        page();
        line();
        line();
    }

    void pinout()
    {
        std::map<unsigned, const Mach5ReportSignal*> on_pin;
        for (const auto& signal : data_.signals)
            if (signal.pin)
                on_pin[signal.pin] = &signal;
        const std::string rule(75, '-');
        out_ += heading("Pinout_Listing");
        line("      |      |Seg/|        |");
        line("      | Pin  |Blk |Assigned|");
        line("Pin No| Type |Pad |Pin     | Signal name");
        line(rule);
        for (unsigned number = 1; number <= layout_.pins; ++number) {
            const auto pin = layout_.pin(number);
            std::string type, pad;
            switch (pin.kind) {
            case Mach5PinKind::Unconnected:
                type = "NC";
                break;
            case Mach5PinKind::Ground:
                type = "GND";
                break;
            case Mach5PinKind::Supply:
                type = "Vcc";
                break;
            case Mach5PinKind::Io:
                type = "I_O";
                pad  = block_name(pin.block) + two_digits(pin.pad);
                break;
            case Mach5PinKind::Clock:
                type = "CkIn";
                break;
            case Mach5PinKind::Jtag:
                type = "JTAG";
                break;
            }
            const auto found = on_pin.find(number);
            line(right(layout_.pin_name(number), 5) + " |" + right(type, 5) + " |" + left(pad, 4) + "|" +
                 (found != on_pin.end() && found->second->assigned ? "    *   " : "        ") + "|" +
                 (found != on_pin.end() ? found->second->name : std::string{}));
        }
        line();
        line(rule);
        line();
        line("<Note> Blk Pad : This notation refers to the Block I/O pad number in the device.");
        line("<Note> Assigned Pin : user or dedicated input assignment (E.g. Clock pins).");
        line("<Note> Pin Type : ");
        line("           CkIn : Dedicated input or clock pin ");
        line("           CLK  : Dedicated clock pin");
        line("           INP  : Dedicated input pin");
        line("           JTAG : JTAG Control and test pin");
        line("           NC   : No connected");
        page();
        line();
        line();
    }

    // Where a signal is: the block of its pin or macrocell, or the segment
    // that a clock pin enters.
    std::string place(const Mach5ReportSignal& signal) const
    {
        if (signal.clock_pin >= 0)
            return std::to_string(layout_.clock_segments[std::size_t(signal.clock_pin)]) + ".";
        return block_name(unsigned(signal.kind == Kind::Input ? signal.pad : signal.cell) / cells);
    }

    // The blocks that read a signal through their array, segment by segment.
    std::string readers(std::size_t signal) const
    {
        std::string text;
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            text += reading_[signal][b] ? char('A' + b % blocks_each) : '-';
            if (b % blocks_each == blocks_each - 1)
                text += ' ';
        }
        return text;
    }

    void signal_list(const std::string& title, const std::string& what, const std::vector<int>& list, bool logic)
    {
        static const char* const types[]  = {"I/O", "COM", "DFF", "TFF", "LAT"};
        static const char* const powers[] = {"Lo", "ML", "MH", "Hi"};
        const std::string rule(90, '-');
        const std::string indent = logic ? "    " : "";
        std::string segments;
        for (unsigned s = 0; s < layout_.segments; ++s)
            segments += "/S" + std::to_string(s) + "\\ ";
        out_ += heading(title);
        line(indent + "                   P R     " + what);
        line("      Seg/    " + indent + "Mc   r e O   Fanout");
        line(std::string(what == "Node" ? "  Mc# Blk PTs " : "  Pin Blk PTs ") + (logic ? "Cls " : "") +
             "Type e s E   " + segments + "  Pwr Slew      Signal" + (logic ? "" : " "));
        line(rule);
        for (const int n : list) {
            const auto& signal = data_.signals[std::size_t(n)];
            std::string row =
                right(signal.pin ? layout_.pin_name(signal.pin) : std::to_string(unsigned(signal.cell) % cells), 5) +
                "  " + place(signal);
            std::string power = "  ", slew = "    ";
            if (logic) {
                // The clusters that the terms amount to, four terms a cluster.
                const auto clusters = std::max(1u, (signal.terms + cluster_size - 1) / cluster_size);
                row += right(signal.terms, 3) + right(clusters, 4) + "  " + types[int(signal.kind)];
                // Power and slew rate are set when a fit is finished.
                if (known_ == Known::Fit) {
                    power = powers[int(data_.power[unsigned(signal.cell) / cells])];
                    if (signal.pin)
                        slew = signal.slow ? "Slow" : "Fast";
                }
            } else {
                row += "  ." + right(signal.clock_pin >= 0 ? "Ck/I" : "I/O", 5);
            }
            line(row + std::string(10, ' ') + readers(std::size_t(n)) + "   " + power + " " + slew + "      " +
                 signal.name);
        }
        line(rule);
        line();
        line("<Note> Power : Hi = High");
        line("               MH = Medium High");
        line("               ML = Medium Low");
        line("               Lo = Low");
        if (logic) {
            line();
            line("<Note> Cls=Cluster");
        }
        page();
        line();
        line();
    }

    std::string located(int signal) const
    {
        return data_.signals[std::size_t(signal)].name + "{" + place(data_.signals[std::size_t(signal)]) + "}";
    }

    void fan_out()
    {
        const std::string rule(77, '-');
        out_ += heading("Signals_Fanout_List");
        line("Signal Source :    Fanout List");
        line(rule);
        for (const auto* list : {&inputs_, &logic_})
            for (const int source : *list) {
                const auto& users = readers_[std::size_t(source)];
                for (std::size_t n = 0; n < users.size(); n += 3) {
                    std::string row = right(n ? std::string{} : located(source), 14) + ":";
                    for (std::size_t k = n; k < users.size() && k < n + 3; ++k)
                        row += right(located(users[k]), 19);
                    line(row);
                }
            }
        line(rule);
        line();
        line("<Note> {.} : Indicates block location of signal");
        page();
        line();
        line();
        line();
    }

    void array()
    {
        const auto input = [&](unsigned b, unsigned i) {
            const int n        = data_.array_inputs[std::size_t(b) * array_inputs + i];
            std::string source = "...", name = "...";
            if (n >= 0) {
                const auto& signal = data_.signals[std::size_t(n)];
                name               = signal.name;
                source             = signal.pin ? "pin " + layout_.pin_name(signal.pin)
                                                : "mcell " + block_name(unsigned(signal.cell) / cells) + "-" +
                                          two_digits(unsigned(signal.cell) % cells);
            }
            return "mx" + block_name(b) + two_digits(i) + right(source, 12) + right(name, 17);
        };
        for (unsigned b = 0; b < layout_.blocks(); ++b) {
            out_ += heading("BLOCK_" + block_name(b) + "_LOGIC_ARRAY_FANIN");
            line("CSM    Source             Signal        CSM    Source             Signal");
            line(std::string(36, '-') + "    " + std::string(36, '-'));
            for (unsigned i = 0; i < array_inputs / 2; ++i)
                line(input(b, i) + "     " + input(b, i + array_inputs / 2));
            line(std::string(76, '-'));
            line();
            line();
        }
        line("<Note> CSM indicates the mux inputs from the Central Switch Matrix.");
        line("<Note> Source indicates where the signal comes from (pin or macrocell).");
    }

    const Mach5ReportData& data_;
    const Mach5DeviceLayout& layout_;
    const Known known_;
    std::vector<int> inputs_, outputs_, bidirs_, buried_;
    std::vector<int> logic_;                  // the signals with logic as the fan-out list orders them
    std::vector<std::vector<int>> readers_;   // by signal: the signals with logic that read it
    std::vector<unsigned> fan_in_;            // array inputs in use, by block
    std::vector<unsigned> clusters_;          // clusters in use, by block
    std::vector<std::vector<bool>> reading_;  // [signal][block]: an array input of the block reads it
    std::string out_;
};
}  // namespace

std::string render_mach5_report(const Mach5ReportData& data)
{
    return Report(data).text();
}

std::string render_mach5_failure_report(const std::string& name, const std::string& timestamp,
                                        const std::string& part_number, const std::string& refusal,
                                        const Mach5ReportData* known, bool placed, const std::vector<unsigned>& blocks)
{
    if (known && known->part && known->layout)
        return Report(*known, placed ? Known::Places : Known::Design).refused(refusal, blocks);
    std::string out = program_banner("MACHFITR", "\n") + "\n\n\n" + heading("Project_Summary") + "\n";
    out += "Project Name :          " + name + "\n";
    if (!timestamp.empty())
        out += "Project Fitted on :     " + timestamp + "\n";
    out += "\nPartnumber :            " + part_number + "\n\n\n";
    out += "// Project '" + name + "' was NOT Fitted! //\n\n" + refusal + "\n";
    return out;
}
}  // namespace machxl
